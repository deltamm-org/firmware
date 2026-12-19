// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Tommi Tauriainen

#include "dmm/services/sct3258_baseband.h"

#include "dmm/lib/format.h"
#include "dmm/lib/strings.h"
#include "dmm/os/os.h"
#include "dmm/services/log.h"

#include <algorithm>
#include <cmath>

namespace dmm::services {

namespace {

using drivers::baseband::Sct3258;
namespace log = services::log;

constexpr std::uint8_t VocoderAmbePlus2 = Sct3258::VocoderAmbePlus2;
constexpr std::uint8_t VocoderAnalog = Sct3258::VocoderAnalog;
constexpr std::uint8_t ProcessAnalog = Sct3258::ProcessAnalog;

// DMR call options: the chip does squelch detection, direct mode without a
// reverse channel (repeaters work with it too), no voice delay; four good
// access channel bursts before the slot counts as verified, so one burst
// misread from noise cannot lock a wrong slot timing; three repeated LC
// headers; every CSBK and idle burst reported (beacons are idle bursts),
// and every LC header, also one the same as the last: otherwise an over
// with the caller and target of the one before loses its header. That is
// bit 0 of the fourth byte, measured: bit 1 repeats instead each
// terminator through a repeater's hang time. Bit 6 of the second and
// fourth bytes and bit 3 of the last byte are set too.
constexpr std::uint8_t CallOptions[] = {Sct3258::DmrCallOption, 0x41, 0x40, 0x43, 0x4D, 0x08};
// How long the chip may take to switch between receive and transmit.
constexpr unsigned SwitchMs = 500;
// The first wait for a carrier off: the chip's 40 ms answer time and a margin.
constexpr unsigned CarrierOffMs = 50;
// The first frame after the switch to transmit: how often it is handed
// over and how long each wait for the chip to take it.
constexpr int FirstFrameTries = 4;
constexpr unsigned FirstFrameMs = 250;
// DMR_OFFSET at the lower power levels: added to the offset's low byte.
constexpr std::uint8_t LowPowerSlotShift = 0x14;
// Repeater wake-up bursts per try: one, as ETSI TS 102 361-1 has it.
constexpr int WakeBursts = 1;
// DMR_CALL_SLOT: receive on both slots (direct channels); 1 or 2 is that
// slot alone.
constexpr std::uint8_t BothSlots = 3;
// CARRIER_READY: a carrier is there, with the demodulated signal as is or
// reversed; with the chip's own squelch detection this starts it. Bit 4
// restarts the sync search of slot 1 only, with bit 3 that of slot 2.
constexpr std::uint8_t CarrierReady = 1;
constexpr std::uint8_t CarrierReadyReversed = 2;
constexpr std::uint8_t CarrierSearchSlot1 = 0x10;
constexpr std::uint8_t CarrierSearchSlot2 = 0x18;
// NEW_EVENT codes.
constexpr std::uint8_t EventSyncLost = 8;
constexpr std::uint8_t EventSyncLostSlot2 = 17;
constexpr std::uint8_t EventCarrierFound = 12;
constexpr std::uint8_t EventCarrierLost = 13;
// DMR_SLOT_FOUND bits.
constexpr std::uint8_t SlotFoundBaseStation = 0x80;
// The packet interface's example reports "verified, no inversion" as 0xA9,
// which puts the verified flag in bit 5 and the inversion flag in bit 6.
constexpr std::uint8_t SlotFoundVerified = 0x20;
constexpr std::uint8_t SlotFoundInverted = 0x40;
constexpr std::uint8_t SlotFoundInboundBusy = 0x08;
constexpr std::uint8_t SlotFoundChannel2 = 0x04;
// DIGC_DATA_FRAME property: voice burst, else data of the low four bits'
// type.
constexpr std::uint8_t FrameVoice = 0x10;
constexpr std::uint8_t FrameData = 0x00;
constexpr std::uint8_t FrameTypeMask = 0x0F;
// A received burst's property, bit 7: it came in slot 2 by the receiver's
// numbering of a repeater's slots, which reports both slots' bursts.
constexpr std::uint8_t FrameSlot2 = 0x80;

// Analog mode byte: DCS high-pass on and 1.5 dB less at 3 kHz; the chip's
// own tone generator, the compander and the emphasis skip stay off. Wide
// channels add the 3 kHz audio low-pass (else 2.55 kHz).
constexpr std::uint8_t AnalogNarrow = 0xC0;
constexpr std::uint8_t AnalogWide = AnalogNarrow | 0x02;

// Reply times from the packet interface document, with margin.
constexpr unsigned CodecSelectMs = 1500;
constexpr unsigned VocoderSelectMs = 3500;

// Log lines are built in their own frames, kept out of the callers that go
// on to talk to the chip.
[[gnu::noinline, gnu::cold]] void warn(const char *what)
{
    log::warning("baseband") << what;
}

[[gnu::noinline, gnu::cold]] void bootFailed(const char *problem, int code)
{
    log::error("baseband") << problem << " (code " << code << ")";
}

[[gnu::noinline, gnu::cold]] void warn(const char *what, int code)
{
    log::warning("baseband") << what << " answered " << code;
}

// What a request's wait took in, as "type/length first bytes..last two"
// per packet; a line holds five.
[[gnu::noinline, gnu::cold]] void logWait(const char *what, const Sct3258::WaitTrace &w)
{
    constexpr std::size_t Shown = 5;
    auto line = log::info("baseband");
    line << what << "; " << static_cast<int>(w.count) << " packets";
    for (std::size_t i = 0; i < w.count && i < Shown; ++i) {
        const auto &e = w.entries[i];
        line << " |" << lib::hex(e.type, 2) << '/' << e.length;
        for (std::size_t k = 0; k < 2 && k < e.length; ++k) {
            line << ' ' << lib::hex(e.first[k], 2);
        }
        if (e.length > 2) {
            line << ".." << lib::hex(e.last[0], 2) << ' ' << lib::hex(e.last[1], 2);
        }
    }
    if (w.count > Shown) {
        line << " +" << static_cast<int>(w.count - Shown);
    }
}

// A carrier off the chip did not take at once: each try's answer (-1 for
// none), whether the chip then had data waiting for us, and how many
// requests in a row it has left unanswered or refused.
[[gnu::noinline, gnu::cold]] void logCarrierOff(int first, int second, bool waiting, int inRow)
{
    auto line = second == 0 ? log::info("baseband") : log::warning("baseband");
    line << (second == 0 ? "carrier off taken on the second try" : "carrier off not taken") << "; answers " << first
         << ", " << second << ", data waiting " << (waiting ? "yes" : "no") << ", refused in a row " << inRow;
}

[[gnu::noinline, gnu::cold]] void logSpeakerGain(const std::array<std::uint8_t, 2> &gain)
{
    log::info("baseband") << "digital speaker gain " << lib::hex(gain[0], 2) << lib::hex(gain[1], 2);
}

// One received packet as hex, 24 bytes per line.
[[gnu::noinline]] void logReply(const drivers::baseband::Packet &p)
{
    log::info("baseband") << "reply type " << lib::hex(p.type, 2) << ", " << p.length << " bytes";
    for (std::size_t at = 0; at < p.length; at += 24) {
        lib::StaticString<24 * 3 + 2> line("  ");
        for (std::size_t i = at; i < p.length && i < at + 24; ++i) {
            line << lib::hex(p.fields[i], 2) << ' ';
        }
        log::info("baseband") << line.view();
    }
}

const char *bootProblem(Sct3258::BootResult r)
{
    switch (r) {
    case Sct3258::BootResult::Ready:
        return nullptr;
    case Sct3258::BootResult::NoFirmware:
        return "booted, but reports no firmware";
    case Sct3258::BootResult::NoAnswer:
        return "no answer after the boot program";
    case Sct3258::BootResult::WrongAnswer:
        return "unexpected answer after the boot program";
    case Sct3258::BootResult::BadBlob:
        return "boot program has the wrong size";
    }
    return "?";
}

// Sends the board's SQ_LEVEL, if it gives one.
bool sendSquelch(Sct3258 &chip, std::span<const std::uint8_t> level)
{
    if (level.empty() || level.size() > 12) {
        return level.empty();
    }
    std::uint8_t field[1 + 12] = {Sct3258::SquelchLevel};
    for (std::size_t i = 0; i < level.size(); ++i) {
        field[1 + i] = level[i];
    }
    return chip.control(std::span(field, 1 + level.size())) == 0;
}

} // namespace

Sct3258Baseband::Sct3258Baseband(Sct3258 &chip, BasebandBoard &board, std::span<const std::uint8_t> bootBlob,
    const Audio &audio, TrimsSource trims, DigitalTrimsSource digitalTrims)
    : m_chip(chip), m_board(board), m_blob(bootBlob), m_audio(audio), m_trims(trims), m_digitalTrims(digitalTrims)
{
}

bool Sct3258Baseband::fail(const char *problem)
{
    m_info.running = false;
    m_info.problem = problem;
    return false;
}

bool Sct3258Baseband::start()
{
    // Anything else the chip is told may change its receive set-up.
    m_digitalSet = false;
    m_rested = false;
    m_info = {};
    if (m_blob.empty()) {
        return fail("this build has no boot program (configure with DMM_STOCK_FIRMWARE)");
    }
    m_board.powerUpAndReset();
    std::uint8_t ack = 0xFF;
    const Sct3258::BootResult boot = m_chip.boot(m_blob, ack);
    if (boot != Sct3258::BootResult::Ready) {
        bootFailed(bootProblem(boot), ack);
        return fail(bootProblem(boot));
    }
    m_chip.queryText(Sct3258::QueryProduct, m_info.product, sizeof m_info.product);
    m_chip.queryText(Sct3258::QueryHardware, m_info.hardware, sizeof m_info.hardware);
    m_chip.queryText(Sct3258::QuerySoftware, m_info.software, sizeof m_info.software);

    const std::uint8_t codec[] = {Sct3258::CodecSelect, m_audio.codec};
    const int codecStatus = m_chip.control(codec, CodecSelectMs);
    if (codecStatus != 0) {
        warn("codec selection", codecStatus);
    }
    // The vocoder is loaded once, then the chip is put in analog mode.
    for (std::uint8_t vocoder : {VocoderAmbePlus2, VocoderAnalog}) {
        const std::uint8_t select[] = {Sct3258::VocoderSelect, vocoder};
        const int status = m_chip.control(select, VocoderSelectMs);
        if (status != 0) {
            warn(vocoder == VocoderAnalog ? "analog vocoder selection" : "vocoder selection", status);
        }
    }
    m_vocoder = VocoderAnalog;
    m_callOptionsSet = false;
    m_info.running = true;
    m_trimsWritten = false;
    m_converterSent.reset();
    if (!writeReceive()) {
        warn("codec did not take the audio set-up");
    }
    if (const std::optional<Trims> trims = m_trims != nullptr ? m_trims() : std::nullopt) {
        writeTrims(*trims);
    }
    if (m_voiceEnhancement) {
        setVoiceEnhancement(true);
    }
    return true;
}

BasebandInfo Sct3258Baseband::info()
{
    BasebandInfo i = m_info;
    i.dataWaiting = m_chip.dataWaiting();
    i.refusedInRow = m_chip.refusedInRow();
    return i;
}

const Sct3258Baseband::Audio::SpeakerLevel &Sct3258Baseband::speakerLevel() const
{
    const int step = std::clamp(m_volumeStep, 1, SpeakerVolumeSteps);
    return m_audio.speakerRanges[static_cast<std::size_t>(m_volumeRange)][static_cast<std::size_t>(step - 1)];
}

bool Sct3258Baseband::setSpeakerVolume(int step, VolumeRange range)
{
    m_volumeStep = step;
    m_volumeRange = range < VolumeRange::Count ? range : VolumeRange::AllRound;
    if (!m_info.running) {
        return false;
    }
    // The transmitted voice passes the converter too: its level stays.
    const bool converter = m_transmitLevels || writeSpeakerConverter();
    return writeSpeakerDriver() && converter;
}

bool Sct3258Baseband::muteSpeaker(bool muted)
{
    if (m_speakerMuted == muted) {
        return m_info.running;
    }
    m_speakerMuted = muted;
    // Not taken once, it is sent again: a speaker left muted loses a call.
    return m_info.running && (writeSpeakerDriver() || writeSpeakerDriver());
}

bool Sct3258Baseband::writeSpeakerDriver()
{
    const bool muted = m_speakerMuted || m_volumeStep <= 0;
    const std::uint8_t driver = muted ? m_audio.speakerMuted : speakerLevel().driver;
    return m_chip.codecWrite(m_audio.speakerDriver.page, m_audio.speakerDriver.reg, driver);
}

bool Sct3258Baseband::writeSpeakerConverter()
{
    const std::uint8_t value = speakerLevel().converter;
    if (m_converterSent == value) {
        return true;
    }
    m_converterSent.reset();
    if (!m_chip.codecWrite(m_audio.speakerConverter.page, m_audio.speakerConverter.reg, value)) {
        return false;
    }
    m_converterSent = value;
    return true;
}

bool Sct3258Baseband::writeReceive()
{
    m_transmitLevels = false;
    return write(m_audio.receive) && writeSpeakerConverter();
}

bool Sct3258Baseband::writeTransmit()
{
    m_transmitLevels = true;
    m_converterSent.reset();
    if (m_audio.microphoneGain != nullptr) {
        const int db = m_vocoder == Sct3258::VocoderDigital ? m_digitalMicGainDb : m_analogMicGainDb;
        const MicrophoneGainWrites gain = m_audio.microphoneGain(db);
        const bool taken = write(gain);
        {
            auto line = log::debug("baseband");
            line << "microphone gain +" << db << " dB, codec";
            for (const CodecWrite &w : gain) {
                line << ' ' << lib::hex(w.value, 2);
            }
            line << (taken ? "" : ": refused");
        }
        if (!taken) {
            return false;
        }
    }
    return write(m_audio.transmit);
}

bool Sct3258Baseband::playTone(std::uint16_t hz, std::uint16_t ms, int percent)
{
    // The tone amplitude: 0..64 for 0..1 of full scale.
    const auto amplitude = static_cast<std::uint8_t>((percent < 0 ? 0 : percent > 100 ? 100
                                                                                      : percent) *
        64 / 100);
    if (!m_info.running) {
        return false;
    }
    // One repetition of tone 1 to the local line out, tone 2 silent.
    const std::uint8_t tone[] = {Sct3258::AnalogTone, 0x01, static_cast<std::uint8_t>(hz >> 8), static_cast<std::uint8_t>(hz), 0,
        0, 0, 0, 0, 0, amplitude, 0, 0, 0, static_cast<std::uint8_t>(ms >> 8), static_cast<std::uint8_t>(ms), 0, 1};
    return m_chip.control(tone) == 0;
}

bool Sct3258Baseband::setAnalog(bool wide)
{
    m_digitalSet = false;
    if (!m_info.running) {
        return false;
    }
    const std::optional<Trims> trims = m_trims != nullptr ? m_trims() : std::nullopt;
    if (!trims) {
        return false;
    }
    if (!m_trimsWritten) {
        writeTrims(*trims);
    }
    if (!selectVocoder(VocoderAnalog)) {
        return false;
    }
    if (!sendSquelch(m_chip, m_audio.analogSquelch)) {
        warn("analog squelch levels not taken");
    }
    const std::uint8_t process[] = {Sct3258::ProcessMode, ProcessAnalog};
    std::uint8_t config[2 + 10] = {Sct3258::AnalogConfig, wide ? AnalogWide : AnalogNarrow};
    for (std::size_t i = 0; i < trims->analogGains.size(); ++i) {
        config[2 + i] = trims->analogGains[i];
    }
    return m_chip.control(process) == 0 && m_chip.control(config) == 0;
}

bool Sct3258Baseband::selectVocoder(std::uint8_t vocoder)
{
    if (m_vocoder == vocoder) {
        return true;
    }
    const std::uint8_t select[] = {Sct3258::VocoderSelect, vocoder};
    const int status = m_chip.control(select, VocoderSelectMs);
    if (status != 0) {
        warn("vocoder selection", status);
        return false;
    }
    m_vocoder = vocoder;
    return true;
}

bool Sct3258Baseband::setDigital(
    const dmr::ChannelSettings &settings, std::uint32_t receiveHz, std::uint32_t transmitHz, bool repeater)
{
    const bool fromAnalog = m_vocoder != Sct3258::VocoderDigital;
    // The packet manual's receive flow: the set-up first, then receive mode,
    // the slot and carrier ready; a reception ends with the carrier dropped.
    // So the reception on the old frequency ends and the chip idles before
    // anything is set up.
    const std::uint8_t idle[] = {Sct3258::WorkMode, Sct3258::WorkIdle, 0, 0};
    if (!m_info.running || !leaveReceive() || m_chip.control(idle) != 0 || !selectVocoder(Sct3258::VocoderDigital)) {
        return false;
    }
    // A retune within digital receive sends only the settings that change:
    // the chip takes a burst of set-ups badly.
    const bool full = fromAnalog || !m_digitalSet;
    m_digitalSet = false;
    // The calibrated values are taken at the transmit frequency, where the
    // radio's calibration points lie.
    (void)receiveHz;
    const auto trims = m_digitalTrims != nullptr ? m_digitalTrims(transmitHz) : std::nullopt;
    // Each setting goes only when it changed: within a band only the DC
    // offset follows the frequency.
    const std::optional<DigitalTrims> &sent = m_digitalTrimsSent;
    if (trims && (full || !sent || trims->dcOffset != sent->dcOffset)) {
        std::uint8_t offset[1 + 12] = {Sct3258::DcOffset};
        for (std::size_t i = 0; i < trims->dcOffset.size(); ++i) {
            offset[1 + i] = trims->dcOffset[i];
        }
        if (m_chip.control(offset) != 0) {
            warn("digital calibration not taken");
        }
    }
    if (trims && (full || !sent || trims->demodGain != sent->demodGain)) {
        const std::uint8_t gain[] = {Sct3258::DemodGain, trims->demodGain[0], trims->demodGain[1]};
        if (m_chip.control(gain) != 0) {
            warn("digital calibration not taken");
        }
    }
    if (trims && (full || !sent || trims->speakerGain != sent->speakerGain)) {
        if (trims->speakerGain) {
            const std::uint8_t speaker[] = {Sct3258::DigitalSpeakerGain, (*trims->speakerGain)[0], (*trims->speakerGain)[1]};
            if (m_chip.control(speaker) != 0) {
                warn("digital speaker gain not taken");
            } else if (trims->speakerGain != m_speakerGainLogged) {
                m_speakerGainLogged = trims->speakerGain;
                logSpeakerGain(*trims->speakerGain);
            }
        }
    }
    // The transmitter's settings too: a repeater wake-up goes out before any
    // call sets them.
    if (trims && (full || !sent || trims->modGain != sent->modGain || trims->micGain != sent->micGain || trims->slotTiming != sent->slotTiming)) {
        sendTransmitTrims(transmitHz, PowerLevel::High);
    }
    if (full) {
        if (!trims) {
            sendTransmitTrims(transmitHz, PowerLevel::High);
        }
        if (!sendSquelch(m_chip, m_audio.digitalSquelch)) {
            warn("digital squelch levels not taken");
        }
        const std::uint8_t process[] = {Sct3258::ProcessMode, Sct3258::ProcessLayer2};
        if (m_chip.control(process) != 0) {
            return false;
        }
    }
    if (!m_callOptionsSet) {
        // Every report the chip can give, also the burst sync events, and a
        // sync miss count of 1.
        const std::uint8_t report[] = {Sct3258::ReportField, 0xFF};
        const std::uint8_t syncMiss[] = {Sct3258::SyncMissCount, 1};
        if (m_chip.control(report) != 0 || m_chip.control(syncMiss) != 0) {
            warn("DMR report settings not taken");
        }
        const int status = m_chip.control(Sct3258::TypeDmr, CallOptions, CodecSelectMs);
        if (status != 0) {
            warn("DMR call options", status);
            return false;
        }
        m_callOptionsSet = true;
    }
    const std::uint8_t cc[] = {Sct3258::DmrColourCode, static_cast<std::uint8_t>(settings.colourCode & 0x0F)};
    // Through a repeater only the channel's slot is received; the other
    // slot's calls would reach the vocoder too. Direct: both slots.
    const std::uint8_t slot[] = {Sct3258::DmrCallSlot, repeater ? static_cast<std::uint8_t>(settings.slot == 2 ? 2 : 1) : BothSlots};
    const std::uint8_t work[] = {Sct3258::WorkMode, Sct3258::WorkReceive, 0, 0};
    const std::uint8_t carrier[] = {Sct3258::CarrierReady, carrierReady()};
    if ((full || cc[1] != m_colourCodeSent) && m_chip.control(Sct3258::TypeDmr, cc) != 0) {
        return false;
    }
    if (m_chip.control(work) != 0 || m_chip.control(Sct3258::TypeDmr, slot) != 0 || m_chip.control(carrier) != 0) {
        return false;
    }
    // The carrier ready command restarts the chip's carrier detection, so a
    // carrier on the new frequency is reported afresh. The reports set aside
    // during the set-up came before it, from the reception left.
    m_chip.dropReports();
    m_digitalSet = true;
    m_rested = false;
    m_digitalTrimsSent = trims;
    m_colourCodeSent = cc[1];
    return true;
}

bool Sct3258Baseband::toEvent(const drivers::baseband::Packet &p, dmr::Event &e) const
{
    using Kind = dmr::Event::Kind;
    // Anything not decoded below goes out raw, for diagnostics.
    const auto other = [&p, &e] {
        e.kind = Kind::Other;
        e.raw = p.type;
        e.length = static_cast<std::uint8_t>(p.length < dmr::Event::MaxData ? p.length : dmr::Event::MaxData);
        for (std::size_t i = 0; i < e.length; ++i) {
            e.data[i] = p.fields[i];
        }
        return true;
    };
    if (p.length >= 2 && p.fields[0] == Sct3258::NewEvent) {
        switch (p.fields[1]) {
        case EventSyncLost:
        case EventSyncLostSlot2:
            e.kind = Kind::SyncLost;
            e.slot = p.fields[1] == EventSyncLostSlot2 ? 2 : 1;
            return true;
        case EventCarrierFound:
            e.kind = Kind::CarrierFound;
            return true;
        case EventCarrierLost:
            e.kind = Kind::CarrierLost;
            return true;
        default:
            return other();
        }
    }
    if (p.length >= 2 && p.fields[0] == Sct3258::AckMessage) {
        e.kind = Kind::AllSent;
        return p.fields[1] == Sct3258::AckAllSent;
    }
    if (p.length >= 2 && p.fields[0] == Sct3258::DmrSlotFound) {
        const std::uint8_t b = p.fields[1];
        e.kind = Kind::SlotFound;
        e.baseStation = (b & SlotFoundBaseStation) != 0;
        e.verified = (b & SlotFoundVerified) != 0;
        e.inverted = (b & SlotFoundInverted) != 0;
        e.inboundBusy = (b & SlotFoundInboundBusy) != 0;
        e.nextSlot = (b & SlotFoundChannel2) != 0 ? 2 : 1;
        return true;
    }
    // A received burst: the colour code, then the frame.
    std::size_t at = 0;
    e.colourCode = 0;
    if (p.length >= 2 && p.fields[0] == Sct3258::DmrColourCode) {
        e.colourCode = p.fields[1] & 0x0F;
        at = 2;
    }
    if (at + 3 > p.length || p.fields[at] != Sct3258::DataFrame) {
        return other();
    }
    const std::uint8_t property = p.fields[at + 1];
    const std::size_t length = p.fields[at + 2];
    const std::size_t have = p.length - (at + 3) < length ? p.length - (at + 3) : length;
    e.kind = Kind::Burst;
    e.raw = property;
    e.voice = (property & FrameVoice) != 0;
    e.type = static_cast<dmr::DataType>(property & FrameTypeMask);
    e.slot = (property & FrameSlot2) != 0 ? 2 : 1;
    e.length = static_cast<std::uint8_t>(have < dmr::Event::MaxData ? have : dmr::Event::MaxData);
    for (std::size_t i = 0; i < e.length; ++i) {
        e.data[i] = p.fields[at + 3 + i];
    }
    return true;
}

void Sct3258Baseband::sendTransmitTrims(std::uint32_t transmitHz, PowerLevel level)
{
    if (const auto trims = m_digitalTrims != nullptr ? m_digitalTrims(transmitHz) : std::nullopt) {
        const std::uint8_t gain[] = {Sct3258::ModGain, trims->modGain[0], trims->modGain[1]};
        if (m_chip.control(gain) != 0) {
            warn("modulator gain not taken");
        }
        if (trims->micGain) {
            const std::uint8_t mic[] = {Sct3258::DigitalMicGain, (*trims->micGain)[0], (*trims->micGain)[1]};
            if (m_chip.control(mic) != 0) {
                warn("digital microphone gain not taken");
            }
        }
        if (trims->slotTiming) {
            std::uint8_t timing[1 + 8] = {Sct3258::DmrOffset};
            for (std::size_t i = 0; i < 8; ++i) {
                timing[1 + i] = (*trims->slotTiming)[i];
            }
            // The calibrated lead is for an output that ramps (High and
            // Turbo); at the lower levels the output switches, and the slot
            // line moves by 20 steps.
            if (level != PowerLevel::High && level != PowerLevel::Turbo) {
                timing[2] = static_cast<std::uint8_t>(timing[2] + LowPowerSlotShift);
            }
            if (m_chip.control(Sct3258::TypeDmr, timing) != 0) {
                warn("slot timing not taken");
            }
        }
    }
}

bool Sct3258Baseband::startDigitalCall(const dmr::ChannelSettings &settings, const dmr::FullLc &lc,
    std::uint32_t transmitHz, bool timed, PowerLevel level)
{
    m_digitalSet = false;
    if (!m_info.running) {
        return false;
    }
    sendTransmitTrims(transmitHz, level);
    // On fresh timing the call takes the channel's slot on it; without,
    // the chip sends only on its own timing, as the packet manual's
    // direct-call example does.
    const std::uint8_t slot[] = {Sct3258::DmrCallSlot,
        static_cast<std::uint8_t>(
            Sct3258::SlotTransmit | (timed ? Sct3258::SlotFollowReceive | settings.slot : Sct3258::SlotAny))};
    if (!leaveReceive() || m_chip.control(Sct3258::TypeDmr, slot, SwitchMs) != 0 || !writeTransmit() ||
        !enterTransmit()) {
        warn("digital transmit set-up not taken");
        return false;
    }
    std::array<std::uint8_t, dmr::FullLc::Bytes> b{};
    lc.encode(b);
    // The header, then the first voice superframe with the same link
    // control; the chip sends voice from then on.
    return sendFirstFrame(settings.colourCode, FrameData | static_cast<std::uint8_t>(dmr::DataType::VoiceLcHeader), b) &&
        m_chip.sendFrame(settings.colourCode, FrameVoice | static_cast<std::uint8_t>(dmr::DataType::VoiceLcHeader), b);
}

bool Sct3258Baseband::endDigitalCall(const dmr::ChannelSettings &settings, const dmr::FullLc &lc)
{
    m_digitalSet = false;
    std::array<std::uint8_t, dmr::FullLc::Bytes> b{};
    lc.encode(b);
    if (!m_info.running) {
        return false;
    }
    const bool sent = m_chip.sendFrame(settings.colourCode, static_cast<std::uint8_t>(dmr::DataType::TerminatorWithLc), b);
    writeReceive();
    return sent;
}

bool Sct3258Baseband::wakeRepeater(const dmr::ChannelSettings &settings, std::uint32_t source)
{
    m_digitalSet = false;
    if (!m_info.running) {
        return false;
    }
    // No timing yet, which is why the repeater is being woken: the chip
    // sends only on its own timing then.
    const std::uint8_t slot[] = {Sct3258::DmrCallSlot, static_cast<std::uint8_t>(Sct3258::SlotTransmit | Sct3258::SlotAny)};
    const auto wake = dmr::repeaterWake(source);
    if (!leaveReceive() || m_chip.control(Sct3258::TypeDmr, slot, SwitchMs) != 0 || !enterTransmit()) {
        return false;
    }
    // Several in a row when asked for: a repeater that is just starting
    // its receiver may miss the first. Each waits
    // until the one before has gone out; the caller awaits the last.
    for (int i = 0; i < WakeBursts; ++i) {
        if (!(i == 0 ? sendFirstFrame(settings.colourCode, static_cast<std::uint8_t>(dmr::DataType::Csbk), wake)
                     : m_chip.sendFrame(settings.colourCode, static_cast<std::uint8_t>(dmr::DataType::Csbk), wake))) {
            warn("wake-up block not taken, reply", m_chip.lastFrameReply());
            return i > 0;
        }
        if (i + 1 < WakeBursts && !m_chip.awaitSent()) {
            warn("wake-up block did not go out");
            return true;
        }
    }
    return true;
}

bool Sct3258Baseband::sendFirstFrame(std::uint8_t colourCode, std::uint8_t property, std::span<const std::uint8_t> data)
{
    // Just after the switch to transmit the chip may let a frame pass
    // without a word, the first time after start-up for one; it is handed
    // over again until taken.
    // A chip that let it pass is put back to receive and into transmit
    // again first: it takes no frame until then.
    for (int i = 0; i < FirstFrameTries; ++i) {
        if (i > 0 && (!setWorkMode(BasebandWorkMode::Receive) || !enterTransmit())) {
            return false;
        }
        if (m_chip.sendFrame(colourCode, property, data, FirstFrameMs)) {
            if (i > 0) {
                log::info("baseband") << "frame taken on try " << i + 1;
            }
            return true;
        }
    }
    return false;
}

std::uint8_t Sct3258Baseband::carrierReady() const
{
    return m_audio.demodulatorInverted ? CarrierReadyReversed : CarrierReady;
}

bool Sct3258Baseband::leaveReceive()
{
    // No carrier any more: the chip is told before it transmits, retunes or
    // idles. The chip answers within 40 ms, else the packet counts as lost
    // and is sent again (Packet Interface 1.1.6).
    const std::uint8_t carrier[] = {Sct3258::CarrierReady, 0};
    const int first = m_chip.control(carrier, CarrierOffMs);
    if (first == 0) {
        if (m_chip.lastWait().answerMarkedFarEnd) {
            logWait("carrier off answered as a far-end report", m_chip.lastWait());
        }
        return true;
    }
    logWait("carrier off unanswered", m_chip.lastWait());
    const int second = m_chip.control(carrier, SwitchMs);
    logCarrierOff(first, second, m_chip.dataWaiting(), m_chip.refusedInRow());
    return second == 0;
}

bool Sct3258Baseband::enterTransmit()
{
    const std::uint8_t work[] = {Sct3258::WorkMode, Sct3258::WorkTransmit, 0, 0};
    const int status = m_chip.control(work, SwitchMs);
    if (status != 0) {
        warn("transmit mode", status);
        return false;
    }
    return true;
}

bool Sct3258Baseband::nextEvent(dmr::Event &event)
{
    drivers::baseband::Packet report;
    while (m_chip.nextReport(report)) {
        if (toEvent(report, event)) {
            return true;
        }
    }
    return false;
}

bool Sct3258Baseband::searchSlot(int slot)
{
    if (!m_info.running || !m_digitalSet) {
        return false;
    }
    const std::uint8_t carrier[] = {
        Sct3258::CarrierReady, static_cast<std::uint8_t>(carrierReady() | (slot == 2 ? CarrierSearchSlot2 : CarrierSearchSlot1))};
    return m_chip.control(carrier) == 0;
}

bool Sct3258Baseband::stopListening()
{
    // Carrier not ready: the chip takes the output of a receiver switched
    // off for a carrier, and then reports none when a real one comes.
    if (!m_info.running || !m_digitalSet) {
        return false;
    }
    const std::uint8_t carrier[] = {Sct3258::CarrierReady, 0};
    return m_chip.control(carrier) == 0;
}

bool Sct3258Baseband::rest(bool audioOn)
{
    if (!m_info.running) {
        return false;
    }
    m_chip.rest(audioOn);
    m_rested = m_digitalSet;
    return true;
}

bool Sct3258Baseband::wake()
{
    if (!m_info.running) {
        return false;
    }
    const bool rested = m_chip.resting();
    const bool woke = m_chip.wake();
    if (rested && woke && m_chip.wokenAgain()) {
        log::debug("baseband") << "woke on the second try";
    }
    return woke;
}

bool Sct3258Baseband::listenAgain()
{
    if (!m_info.running || !m_digitalSet) {
        return false;
    }
    // Woken from its idle, the chip receives again only once told to.
    if (m_rested) {
        const std::uint8_t work[] = {Sct3258::WorkMode, Sct3258::WorkReceive, 0, 0};
        if (m_chip.control(work) != 0) {
            return false;
        }
        m_rested = false;
    }
    // Carrier ready, as at the end of the set-up: the chip looks for a
    // carrier and the slots' timing again.
    const std::uint8_t carrier[] = {Sct3258::CarrierReady, carrierReady()};
    if (m_chip.control(carrier) != 0) {
        return false;
    }
    // Reports set aside during the request came from before it.
    m_chip.dropReports();
    return true;
}

bool Sct3258Baseband::setVoiceEnhancement(bool on)
{
    m_digitalSet = false;
    m_voiceEnhancement = on;
    if (!m_info.running) {
        return true; // sent when the chip has started
    }
    // Each band as a peaking biquad (the audio EQ cookbook's form) scaled
    // by its level, at the chip's equalizer sample rate; off sends the
    // same bands disabled.
    bool ok = true;
    for (int i = 0; i < Sct3258::EqualizerFilters; ++i) {
        const Audio::EqualizerBand &band = m_audio.transmitEqualizer[static_cast<std::size_t>(i)];
        const bool used = band.hz > 0.0F;
        float c[5] = {0.0F, 0.0F, 1.0F, 0.0F, 0.0F}; // a1, a2, b0, b1, b2
        if (used) {
            const float a = std::pow(10.0F, band.gainDb / 40.0F);
            const float level = std::pow(10.0F, band.levelDb / 20.0F);
            const float w = 2.0F * 3.14159265F * band.hz / static_cast<float>(Sct3258::EqualizerSampleHz);
            const float alpha = std::sin(w) / (2.0F * band.q);
            const float a0 = 1.0F + alpha / a;
            c[0] = -2.0F * std::cos(w) / a0;
            c[1] = (1.0F - alpha / a) / a0;
            c[2] = level * (1.0F + alpha * a) / a0;
            c[3] = level * -2.0F * std::cos(w) / a0;
            c[4] = level * (1.0F - alpha * a) / a0;
        }
        std::uint8_t field[2 + 10] = {Sct3258::EqualizerFilter,
            static_cast<std::uint8_t>(Sct3258::EqualizerTransmit | (on && used ? Sct3258::EqualizerOn : 0) | (i + 1))};
        for (int k = 0; k < 5; ++k) {
            const long q14 = std::lround(c[k] * 16384.0F);
            const auto v = static_cast<std::int16_t>(q14 > 32767 ? 32767 : q14 < -32768 ? -32768
                                                                                        : q14);
            field[2 + 2 * k] = static_cast<std::uint8_t>(static_cast<std::uint16_t>(v) >> 8);
            field[3 + 2 * k] = static_cast<std::uint8_t>(v);
        }
        ok = m_chip.control(field) == 0 && ok;
    }
    if (!ok) {
        warn("voice enhancement not taken");
    }
    return ok;
}

bool Sct3258Baseband::setWorkMode(BasebandWorkMode mode)
{
    m_digitalSet = false;
    const std::uint8_t code = mode == BasebandWorkMode::Receive ? Sct3258::WorkReceive : mode == BasebandWorkMode::Transmit ? Sct3258::WorkTransmit
                                                                                                                            : Sct3258::WorkIdle;
    const std::uint8_t work[] = {Sct3258::WorkMode, code, 0, 0};
    return m_info.running && m_chip.control(work) == 0;
}

bool Sct3258Baseband::switchOff()
{
    m_digitalSet = false;
    if (!m_info.running) {
        return false;
    }
    // The reception ends with the carrier dropped and the chip idle, as
    // before a retune; then the low-power mode, sent without waiting for
    // an answer, which may not come once the chip idles.
    const std::uint8_t idle[] = {Sct3258::WorkMode, Sct3258::WorkIdle, 0, 0};
    const bool idled = leaveReceive() && m_chip.control(idle) == 0;
    const std::uint8_t lowPower[] = {Sct3258::ChipLowPower, Sct3258::LowPowerIdle | Sct3258::LowPowerCodecOff};
    m_chip.send(Sct3258::TypeControl, lowPower);
    fail("switched off");
    return idled;
}

bool Sct3258Baseband::setCarrier(bool present)
{
    m_digitalSet = false;
    const std::uint8_t carrier[] = {Sct3258::CarrierReady, static_cast<std::uint8_t>(present ? 1 : 0)};
    return m_info.running && m_chip.control(carrier) == 0;
}

bool Sct3258Baseband::stopReceiving()
{
    // Idle only once the chip has taken the carrier's end, with as long for
    // that answer as before a retune or a transmission.
    m_digitalSet = false;
    if (!m_info.running || !leaveReceive()) {
        return false;
    }
    const std::uint8_t idle[] = {Sct3258::WorkMode, Sct3258::WorkIdle, 0, 0};
    const int status = m_chip.control(idle);
    if (status != 0) {
        warn("idle mode", status);
        return false;
    }
    return true;
}

bool Sct3258Baseband::setMicrophone(bool on)
{
    if (!m_info.running) {
        return false;
    }
    return on ? writeTransmit() : writeReceive();
}

void Sct3258Baseband::setMicrophoneGain(int digitalDb, int analogDb)
{
    m_digitalMicGainDb = microphone_gain::clampDigital(digitalDb);
    m_analogMicGainDb = microphone_gain::clampFm(analogDb);
}

bool Sct3258Baseband::write(std::span<const CodecWrite> writes)
{
    for (const CodecWrite &w : writes) {
        if (!m_chip.codecWrite(w.page, w.reg, w.value)) {
            return false;
        }
    }
    return true;
}

void Sct3258Baseband::writeTrims(const Trims &trims)
{
    for (std::size_t i = 0; i < trims.codec.size(); ++i) {
        const CodecRegister &at = m_audio.trims[i];
        if (!m_chip.codecWrite(at.page, at.reg, trims.codec[i])) {
            warn("codec trims not applied");
            break;
        }
    }
    m_trimsWritten = true;
}

bool Sct3258Baseband::codecWrite(std::uint8_t page, std::uint8_t reg, std::uint8_t value)
{
    return m_info.running && m_chip.codecWrite(page, reg, value);
}

int Sct3258Baseband::exchange(std::uint8_t type, std::span<const std::uint8_t> fields, unsigned waitMs)
{
    m_chip.send(type, fields);
    drivers::baseband::Packet p;
    int replies = 0;
    for (unsigned waited = 0; waited < waitMs && replies < 4; ++waited) {
        if (m_chip.receive(p, 1)) {
            ++replies;
            logReply(p);
        }
    }
    return replies;
}

bool Sct3258Baseband::debugCommand(std::string_view command)
{
    m_digitalSet = false;
    std::string_view rest = command;
    const std::string_view verb = lib::takeWord(rest);
    if (verb == "codec") {
        std::int32_t n[3] = {};
        for (std::int32_t &v : n) {
            const auto value = lib::parseNumber(lib::takeWord(rest), 16);
            if (!value || *value > 0xFF) {
                return false;
            }
            v = *value;
        }
        if (!rest.empty() || n[1] > 0x7F) {
            return false;
        }
        const bool ok = codecWrite(static_cast<std::uint8_t>(n[0]), static_cast<std::uint8_t>(n[1]), static_cast<std::uint8_t>(n[2]));
        log::info("baseband") << "codec page " << n[0] << " register " << lib::hex(static_cast<std::uint32_t>(n[1]), 2) << " = "
                              << lib::hex(static_cast<std::uint32_t>(n[2]), 2) << ": " << (ok ? "accepted" : "refused");
        return true;
    }
    if (verb == "txtest") {
        // The switch to transmit and one wake-up block after @p ms, with
        // the RF path left off: nothing goes on the air.
        const auto ms = lib::parseNumber(lib::takeWord(rest), 10);
        if (!ms || *ms < 0 || *ms > 5000 || !rest.empty()) {
            return false;
        }
        const std::uint8_t slot[] = {Sct3258::DmrCallSlot, static_cast<std::uint8_t>(Sct3258::SlotTransmit | 1)};
        const bool ready = leaveReceive() && m_chip.control(Sct3258::TypeDmr, slot, SwitchMs) == 0 && enterTransmit();
        os::sleepMs(static_cast<os::Ticks>(*ms));
        const os::Ticks start = os::nowMs();
        const bool taken = ready && m_chip.sendFrame(1, static_cast<std::uint8_t>(dmr::DataType::Csbk), dmr::repeaterWake(1), 1000);
        const os::Ticks took = os::nowMs() - start;
        const bool sent = taken && m_chip.awaitSent(500);
        setWorkMode(BasebandWorkMode::Receive);
        log::info("baseband") << "txtest after " << *ms << " ms: " << (!ready ? "switch refused" : !taken ? "block not taken"
                                                                                                          : "taken")
                              << " in " << took << " ms" << (taken ? (sent ? ", sent" : ", not sent") : "");
        return true;
    }
    if (verb == "packet") {
        const auto type = lib::parseNumber(lib::takeWord(rest), 16);
        if (!type || *type > 0xFF) {
            return false;
        }
        std::uint8_t fields[16];
        std::size_t count = 0;
        while (!rest.empty()) {
            const auto value = lib::parseNumber(lib::takeWord(rest), 16);
            if (!value || *value > 0xFF || count == sizeof fields) {
                return false;
            }
            fields[count++] = static_cast<std::uint8_t>(*value);
        }
        log::info("baseband") << "sending type " << lib::hex(static_cast<std::uint32_t>(*type), 2) << ", " << count
                              << " field bytes";
        if (exchange(static_cast<std::uint8_t>(*type), {fields, count}, 1000) == 0) {
            log::info("baseband") << "no reply within 1 s";
        }
        return true;
    }
    return false;
}

const char *Sct3258Baseband::debugHelp() const
{
    return "bb codec <page> <reg> <value>, bb packet <type> <bytes> (hex), bb txtest <ms> (no RF)";
}

static_assert(Baseband<Sct3258Baseband>);

} // namespace dmm::services
