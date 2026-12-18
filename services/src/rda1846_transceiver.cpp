// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Tommi Tauriainen

#include "dmm/services/rda1846_transceiver.h"

#include "dmm/lib/format.h"
#include "dmm/lib/strings.h"
#include "dmm/os/os.h"
#include "dmm/services/log.h"
#include "dmm/services/microphone_gain.h"

namespace dmm::services {

namespace {

using Chip = drivers::radio::Rda1846;
namespace log = services::log;
using Mode = Chip::GpioMode;

// The squelch closes this much below where it opens.
constexpr int SquelchHysteresisDb = 3;

// A signal this clean counts as present whatever the squelch flag says.
constexpr int StrongQualityNarrow = 6;
constexpr int StrongQualityWide = 10;

// Transmit start: the transceiver settles before the power amplifier is
// enabled, and the amplifier settles before its output rises, in three
// steps.
constexpr unsigned TransmitSettleMs = 100;
constexpr unsigned AmplifierSettleMs = 10;
constexpr unsigned PowerStepMs = 1;

// The synthesizer's lock is checked this often while receiving, the first
// time this long after tuning. A lock lost for good is logged only a few
// times.
constexpr std::uint32_t LockCheckMs = 100;
// After a wake from battery save the first check comes sooner, within the
// shortest look.
constexpr std::uint32_t WakeLockCheckMs = 50;
constexpr unsigned UnlockLogs = 3;

// Log lines are built in their own frames, kept out of the callers that go
// on to talk to the chip.
[[gnu::noinline, gnu::cold]] void logNoAnswer(std::uint16_t id)
{
    log::error("fm") << "RDA1846 does not answer (id register " << lib::hex(id, 4) << ")";
}

[[gnu::noinline]] void logPins(const char *what, std::uint16_t before, std::uint16_t after)
{
    log::debug("fm") << what << ", pin register " << lib::hex(before, 4) << " -> " << lib::hex(after, 4);
}

[[gnu::noinline]] void logSquelch(int openDbm, int noiseOpenDb)
{
    log::info("fm") << "squelch opens at " << openDbm << " dBm and noise below " << noiseOpenDb << " dB";
}

[[gnu::noinline, gnu::cold]] void logUnlocked(std::uint32_t hz, bool relocked)
{
    log::warning("fm") << "synthesizer unlocked at " << hz / 1000 << " kHz: "
                       << (relocked ? "locked again" : "receive set up again");
}

[[gnu::noinline]] void logNumber(const char *what, int value, const char *unit)
{
    log::info("fm") << what << ' ' << value << unit;
}

// The chip takes CTCSS in 0.01 Hz units.
Chip::SubTone chipTone(const Tone &tone)
{
    switch (tone.kind) {
    case Tone::Kind::Ctcss:
        return {Chip::SubTone::Kind::Ctcss, static_cast<std::uint16_t>(tone.value * 10), false};
    case Tone::Kind::Dcs:
        return {Chip::SubTone::Kind::Dcs, tone.value, tone.inverted};
    case Tone::Kind::None:
        break;
    }
    return {};
}

Chip::Bandwidth bandwidth(const FmChannel &channel)
{
    return channel.digital ? Chip::Bandwidth::Digital : channel.wide ? Chip::Bandwidth::Wide
                                                                     : Chip::Bandwidth::Narrow;
}

} // namespace

Rda1846Transceiver::Rda1846Transceiver(Chip &chip, RfHardware &rf, const Pins &pins, void (*sleepMs)(unsigned),
    TrimsSource trims, TuningSource tuning)
    : m_chip(chip), m_rf(rf), m_pins(pins), m_sleepMs(sleepMs), m_trims(trims), m_tuning(tuning)
{
}

std::uint16_t Rda1846Transceiver::startGpio() const
{
    auto field = [](unsigned pin, Mode mode) { return static_cast<std::uint16_t>(static_cast<unsigned>(mode) << (2 * pin)); };
    std::uint16_t v = field(m_pins.microphoneMute, Mode::High);
    for (unsigned pin : {m_pins.receiveHighBand, m_pins.receiveLowBand, m_pins.transmitHighBand, m_pins.transmitMidBand}) {
        v = static_cast<std::uint16_t>(v | field(pin, Mode::Low));
    }
    v = static_cast<std::uint16_t>(v | field(m_pins.squelchOutput, Mode::Function));
    return static_cast<std::uint16_t>(v | field(m_pins.gpsPower, m_gpsOn ? Mode::High : Mode::Low));
}

void Rda1846Transceiver::setPin(unsigned pin, bool high)
{
    m_chip.setGpio(pin, high ? Mode::High : Mode::Low);
}

bool Rda1846Transceiver::start()
{
    m_rf.setPowerControl(0);
    m_rf.setPowerAmplifier(false);
    m_rf.setTransmitPath(false);
    if (m_tuning != nullptr) {
        m_chip.setTuning(m_tuning());
    }
    const std::uint16_t before = m_chip.readRegister(Chip::GpioRegister);
    if (!m_chip.start(m_sleepMs, startGpio())) {
        logNoAnswer(m_chip.readRegister(0));
        return false;
    }
    logPins("started", before, m_chip.readRegister(Chip::GpioRegister));
    return true;
}

const char *Rda1846Transceiver::receive(const FmChannel &channel, int squelchLevel, bool logged)
{
    const std::uint32_t hz = channel.receiveHz;
    const auto found = m_trims.receive != nullptr ? m_trims.receive(hz, squelchLevel) : std::nullopt;
    idle();
    // Front ends off while tuning, as on every band change. A refused
    // frequency leaves them off and the chip idle: nothing of the channel
    // before is received any more.
    setPin(m_pins.receiveHighBand, false);
    setPin(m_pins.receiveLowBand, false);
    setPin(m_pins.transmitMidBand, false);
    if (!found) {
        return "no calibrated values for this frequency";
    }
    const ReceiveTrims trims = *found;
    m_rf.setReferenceTrim(trims.referenceTrim);
    m_rf.setReceiveTune(trims.frontEndTune);
    m_tune = trims.frontEndTune;
    m_chip.setFrequency(hz);
    m_chip.setBandwidth(bandwidth(channel));
    m_wide = channel.wide;
    m_chip.setSquelch(trims.squelchOpenDbm, trims.squelchOpenDbm - SquelchHysteresisDb);
    const int noiseOpen = squelchOpenNoiseDb(channel.wide, squelchLevel);
    m_chip.setNoiseSquelch(noiseOpen, noiseOpen - SquelchHysteresisDb);
    if (logged) {
        logSquelch(trims.squelchOpenDbm, noiseOpen);
    }
    m_chip.setReceiveTone(chipTone(channel.digital ? Tone{} : channel.receiveTone));
    m_chip.setMode(Chip::Mode::Receive);
    m_receiveHz = hz;
    m_channel = channel;
    m_squelchLevel = squelchLevel;
    m_lockCheckedMs = os::nowMs();
    setPin(frontEnd(), true);
    return nullptr;
}

const char *Rda1846Transceiver::transmit(const FmChannel &channel, PowerLevel level)
{
    const std::uint32_t hz = channel.transmitHz;
    const auto trims = m_trims.transmit != nullptr ? m_trims.transmit(hz, level) : std::nullopt;
    if (!trims) {
        return "no calibrated values for this frequency";
    }
    const std::uint16_t power = trims->powerControl;
    idle();
    // Band switches before RF: receive front ends off, the transmit filter
    // for the band.
    setPin(m_pins.receiveHighBand, false);
    setPin(m_pins.receiveLowBand, false);
    setPin(m_pins.transmitMidBand, hz >= m_pins.midLowHz && hz <= m_pins.splitHz);
    m_rf.setReferenceTrim(trims->referenceTrim);
    // FM: the transmit path now, the microphone straight in. Digital: the
    // modulation comes from the baseband, and the path and amplifier
    // follow its transmit slots.
    const bool slotted = channel.digital && !channel.continuous;
    if (!slotted) {
        m_rf.setTransmitPath(true);
    }
    // The microphone input stays open on every transmission; on digital
    // channels the deviation below is zero, so nothing from it reaches the
    // air.
    muteMicrophone(false);
    m_chip.setFrequency(hz);
    m_chip.setBandwidth(bandwidth(channel));
    const Tone &tone = channel.transmitTone;
    const std::uint8_t toneDeviation = tone.kind == Tone::Kind::Ctcss ? trims->ctcssDeviation
        : tone.kind == Tone::Kind::Dcs                                ? trims->dcsDeviation
                                                                      : 0;
    // Digital: no deviation of the transceiver's own at all. The baseband
    // modulates the RF itself; any voice or tone deviation here would put
    // analog FM on top of the DMR signal. FM: the calibrated voice
    // deviation, plus what the frequency's band setting needs.
    if (channel.digital) {
        m_chip.setDeviation(0, 0);
    } else {
        m_chip.setDeviation(static_cast<std::uint16_t>(trims->voiceDeviation + m_chip.voiceDeviationExtra()),
            toneDeviation);
    }
    m_chip.setTransmitTone(channel.digital ? Chip::SubTone{} : chipTone(tone));
    m_chip.setMode(Chip::Mode::Transmit);
    setPin(m_pins.transmitHighBand, hz > m_pins.splitHz);
    // Power last.
    m_sleepMs(TransmitSettleMs);
    if (slotted) {
        // Shaped at the higher levels.
        m_rf.setSlotKeying(power, level == PowerLevel::High || level == PowerLevel::Turbo);
        m_power = power;
        logNumber("power control by slot", m_power, "");
        return nullptr;
    }
    m_rf.setPowerAmplifier(true);
    m_sleepMs(AmplifierSettleMs);
    m_rf.setPowerControl(static_cast<std::uint16_t>(power / 3));
    m_sleepMs(PowerStepMs);
    m_rf.setPowerControl(static_cast<std::uint16_t>(power * 2 / 3));
    m_sleepMs(PowerStepMs);
    m_rf.setPowerControl(power);
    m_power = power;
    logNumber("power control", m_power, "");
    return nullptr;
}

void Rda1846Transceiver::endTransmit()
{
    idle();
    m_chip.setTransmitTone(Chip::SubTone{});
    muteMicrophone(true);
    setPin(m_pins.transmitHighBand, false);
    setPin(m_pins.transmitMidBand, false);
}

void Rda1846Transceiver::idle()
{
    // The power amplifier goes off before the transceiver stops
    // transmitting.
    m_rf.setSlotKeying(0, false);
    m_rf.setPowerAmplifier(false);
    m_rf.setTransmitPath(false);
    m_rf.setPowerControl(0);
    m_power = 0;
    m_chip.powerUp(m_sleepMs);
    m_chip.setMode(Chip::Mode::Idle);
    m_asleep = false;
}

void Rda1846Transceiver::switchOff()
{
    endTransmit();
    setPin(m_pins.receiveHighBand, false);
    setPin(m_pins.receiveLowBand, false);
}

void Rda1846Transceiver::sleepReceiver()
{
    if (!receiving()) {
        return;
    }
    setPin(frontEnd(), false);
    // Deep sleep, unless the GPS receiver's supply, on one of the chip's
    // pins, is on.
    if (m_gpsOn) {
        m_chip.setMode(Chip::Mode::Idle);
    } else {
        m_chip.powerDown();
    }
    m_asleep = true;
}

void Rda1846Transceiver::wakeReceiver()
{
    if (!m_asleep) {
        return;
    }
    m_chip.powerUp(m_sleepMs);
    m_chip.setMode(Chip::Mode::Receive);
    setPin(frontEnd(), true);
    m_asleep = false;
    m_lockCheckedMs = os::nowMs() - (LockCheckMs - WakeLockCheckMs);
}

unsigned Rda1846Transceiver::frontEnd() const
{
    return m_receiveHz > m_pins.splitHz ? m_pins.receiveHighBand : m_pins.receiveLowBand;
}

FmReceiveStatus Rda1846Transceiver::status()
{
    const int quality = m_chip.signalQuality();
    const bool strong = quality < (m_wide ? StrongQualityWide : StrongQualityNarrow);
    const std::uint16_t flags = m_chip.flags();
    const bool flag = (flags & Chip::SquelchOpen) != 0;
    return {flag || strong, m_chip.rssiDbm(), m_chip.receiveToneHeard(flags)};
}

void Rda1846Transceiver::keepLocked()
{
    if (!receiving()) {
        return;
    }
    const std::uint32_t now = os::nowMs();
    if (now - m_lockCheckedMs < LockCheckMs) {
        return;
    }
    m_lockCheckedMs = now;
    if (m_chip.synthesizerLocked()) {
        m_unlockedInRow = 0;
        return;
    }
    const bool relocked = m_chip.relock(m_sleepMs);
    if (!relocked) {
        (void)receive(m_channel, m_squelchLevel);
    }
    if (++m_unlockedInRow <= UnlockLogs) {
        logUnlocked(m_receiveHz, relocked);
    }
}

void Rda1846Transceiver::logStatus(std::string_view what)
{
    log::info("fm") << what << ", RSSI " << m_chip.rssiDbm() << " dBm, noise " << m_chip.noiseDb() << " dB, quality "
                    << m_chip.signalQuality();
}

void Rda1846Transceiver::setMicrophoneMuted(bool muted)
{
    const std::uint16_t before = m_chip.readRegister(Chip::GpioRegister);
    logPins(muted ? "microphone muted" : "microphone on", before, muteMicrophone(muted));
}

void Rda1846Transceiver::setMicrophoneGain(int db)
{
    const int fmDb = microphone_gain::clampFm(db);
    if (m_chip.microphoneLevels() != microphone_gain::Levels) {
        m_chip.setVoiceGain(fmDb - microphone_gain::StandardDb);
        return;
    }
    const int level = microphone_gain::nearestLevel(fmDb);
    m_chip.setMicrophoneLevel(static_cast<unsigned>(level));
    m_chip.setVoiceGain(fmDb - microphone_gain::fromLevel(level));
}

void Rda1846Transceiver::setGpsPower(bool on)
{
    m_gpsOn = on;
    const std::uint16_t before = m_chip.readRegister(Chip::GpioRegister);
    logPins(on ? "GPS power on" : "GPS power off", before, m_chip.setGpio(m_pins.gpsPower, on ? Mode::High : Mode::Low));
}

std::uint16_t Rda1846Transceiver::muteMicrophone(bool muted)
{
    return m_chip.setGpio(m_pins.microphoneMute, muted ? Mode::High : Mode::Low);
}

// Mean signal strength over a few reads, after the receiver has settled.
int Rda1846Transceiver::settledRssi()
{
    constexpr int Reads = 4;
    m_sleepMs(25);
    int sum = 0;
    for (int i = 0; i < Reads; ++i) {
        sum += m_chip.rssiDbm();
        m_sleepMs(5);
    }
    return sum / Reads;
}

// Front-end tuning against signal strength: a coarse pass over the whole
// range, then a fine pass around the strongest point; then the calibrated
// value goes back.
void Rda1846Transceiver::sweep()
{
    const int max = m_pins.receiveTuneMax;
    const int coarse = (max + 1) / 32 > 0 ? (max + 1) / 32 : 1;
    const int fine = coarse / 8 > 0 ? coarse / 8 : 1;
    log::info("fm") << "sweep, calibrated tune " << m_tune;
    int best = 0;
    int bestRssi = -200;
    auto measure = [&](int v) {
        m_rf.setReceiveTune(static_cast<std::uint16_t>(v));
        const int rssi = settledRssi();
        log::info("fm") << "tune " << v << ": " << rssi << " dBm";
        if (rssi > bestRssi) {
            bestRssi = rssi;
            best = v;
        }
    };
    for (int v = 0; v <= max; v += coarse) {
        measure(v);
    }
    measure(max);
    const int from = best - 7 * fine < 0 ? 0 : best - 7 * fine;
    const int to = best + 7 * fine > max ? max : best + 7 * fine;
    for (int v = from; v <= to; v += fine) {
        measure(v);
    }
    m_rf.setReceiveTune(m_tune);
    log::info("fm") << "sweep: strongest " << bestRssi << " dBm at tune " << best << "; calibrated " << m_tune << " gives "
                    << settledRssi() << " dBm (put back)";
}

bool Rda1846Transceiver::debugCommand(std::string_view command)
{
    if (command == "sweep" || lib::startsWith(command, "tune ")) {
        if (!receiving()) {
            log::info("fm") << "not receiving";
            return true;
        }
        if (command == "sweep") {
            sweep();
            return true;
        }
        std::string_view rest = command;
        lib::takeWord(rest);
        const bool calibrated = rest == "auto";
        const auto value = calibrated ? std::optional<std::int32_t>(m_tune) : lib::parseNumber(rest, 10);
        if (!value || *value > m_pins.receiveTuneMax) {
            return false;
        }
        m_rf.setReceiveTune(static_cast<std::uint16_t>(*value));
        log::info("fm") << "tune " << *value << (calibrated ? " (calibrated)" : " (held)") << ": " << settledRssi() << " dBm";
        return true;
    }
    std::string_view rest = command;
    const auto reg = lib::parseNumber(lib::takeWord(rest), 16);
    if (!reg || *reg > 0x7F) {
        return false;
    }
    const auto address = static_cast<std::uint8_t>(*reg);
    if (rest.empty()) {
        log::info("fm") << "register " << lib::hex(address, 2) << " = " << lib::hex(m_chip.readRegister(address), 4);
        return true;
    }
    const auto value = lib::parseNumber(lib::takeWord(rest), 16);
    if (!value || *value > 0xFFFF || !rest.empty()) {
        return false;
    }
    m_chip.writeRegister(address, static_cast<std::uint16_t>(*value));
    log::info("fm") << "register " << lib::hex(address, 2) << " = " << lib::hex(*value, 4) << ", reads back "
                    << lib::hex(m_chip.readRegister(address), 4);
    return true;
}

const char *Rda1846Transceiver::debugHelp() const
{
    return "fm <reg> [value] (hex), fm tune <value>|auto, fm sweep";
}

static_assert(FmTransceiver<Rda1846Transceiver>);

} // namespace dmm::services
