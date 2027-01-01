// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Tommi Tauriainen

#pragma once

#include "dmm/hal/host_port_bus.h"
#include "dmm/lib/fn_ref.h"
#include "dmm/lib/ring_buffer.h"

#include <cstddef>
#include <cstdint>
#include <span>

namespace dmm::drivers::baseband {

/// One packet of the SCT3258 packet interface (Sicomm "Packet Interface of
/// CT3258"): start bytes 84 A9 61, a 16-bit length (MSB first), a type
/// byte and the fields.
struct Packet
{
    static constexpr std::size_t MaxFields = 256;

    std::uint8_t type = 0;
    std::uint16_t length = 0;
    std::uint8_t fields[MaxFields]{};

    std::span<const std::uint8_t> data() const { return {fields, length}; }
    /// The bytes after field @p id's identifier, or empty if absent. Only
    /// the first field is checked: replies carry one field.
    std::span<const std::uint8_t> field(std::uint8_t id) const;
};

/// Splits a byte stream from the chip into packets. Bytes outside a
/// packet (the pad byte after an odd-length packet, noise) are skipped.
class PacketParser
{
public:
    /// Feeds one byte; true when it completed @p out.
    bool feed(std::uint8_t byte, Packet &out);
    void reset() { m_state = 0; }

private:
    int m_state = 0;
    std::uint16_t m_have = 0;
    Packet m_packet;
};

/// The SCT3258 DMR/dPMR baseband processor on its host port.
class Sct3258
{
public:
    // Packet types (TYPE byte).
    static constexpr std::uint8_t TypeControl = 0x00;
    /// Added to a type to read fields back instead of writing them.
    static constexpr std::uint8_t TypeRead = 0x20;
    static constexpr std::uint8_t TypeCodec = 0x40;
    /// The packet type for DMR fields.
    static constexpr std::uint8_t TypeDmr = 0x08;
    /// Set in reports of what was received from the far end.
    static constexpr std::uint8_t TypeFarEnd = 0x10;

    // Field identifiers.
    static constexpr std::uint8_t VocoderSelect = 0x10;
    /// CHIP_LOWPWR: one byte, the power mode in the low bits; bit 4 powers
    /// the external codec down.
    static constexpr std::uint8_t ChipLowPower = 0x15;
    static constexpr std::uint8_t WorkMode = 0x18;
    static constexpr std::uint8_t CarrierReady = 0x19;
    static constexpr std::uint8_t ProcessMode = 0x1A;
    static constexpr std::uint8_t AnalogConfig = 0x3C;
    static constexpr std::uint8_t AckMessage = 0x17;
    static constexpr std::uint8_t AnalogTone = 0x1F;
    static constexpr std::uint8_t CodecSelect = 0x2D;
    static constexpr std::uint8_t QueryProduct = 0x30;
    static constexpr std::uint8_t QueryHardware = 0x31;
    static constexpr std::uint8_t QuerySoftware = 0x32;
    static constexpr std::uint8_t NewEvent = 0x1B;
    static constexpr std::uint8_t DemodGain = 0x1C;
    static constexpr std::uint8_t DcOffset = 0x39;
    static constexpr std::uint8_t SquelchLevel = 0x6C;
    static constexpr std::uint8_t ModGain = 0x2C;
    static constexpr std::uint8_t DigitalMicGain = 0x68;
    static constexpr std::uint8_t DigitalSpeakerGain = 0x69;
    /// EQUALIZER_FILTER: a selection byte (bit 5 transmit side, bit 4 on,
    /// low bits the filter 1..3), then a1, a2, b0, b1, b2 in Q16.14.
    static constexpr std::uint8_t EqualizerFilter = 0x70;
    static constexpr std::uint8_t EqualizerTransmit = 0x20;
    static constexpr std::uint8_t EqualizerOn = 0x10;
    static constexpr int EqualizerFilters = 3;
    static constexpr int EqualizerSampleHz = 24'000;
    static constexpr std::uint8_t DmrOffset = 0x7A;
    /// DMR_CALL_SLOT: transmit on the slot in the low bits.
    static constexpr std::uint8_t SlotTransmit = 0x80;
    /// DMR_CALL_SLOT: no slot, on the chip's own timing; the only way it
    /// transmits before it has received a repeater's timing.
    static constexpr std::uint8_t SlotAny = 0x00;
    /// DMR_CALL_SLOT: take the transmit timing from the received timing.
    static constexpr std::uint8_t SlotFollowReceive = 0x40;
    static constexpr std::uint8_t ReportField = 0x1D;
    static constexpr std::uint8_t SyncMissCount = 0x2F;
    static constexpr std::uint8_t DataFrame = 0x43;
    static constexpr std::uint8_t DmrCallSlot = 0x6F;
    static constexpr std::uint8_t DmrFlc = 0x76;
    static constexpr std::uint8_t DmrColourCode = 0x77;
    static constexpr std::uint8_t DmrCallOption = 0x79;
    static constexpr std::uint8_t DmrSlotType = 0x7B;
    static constexpr std::uint8_t DmrSlotFound = 0x7F;

    // WorkMode codes.
    static constexpr std::uint8_t WorkIdle = 0;
    static constexpr std::uint8_t WorkReceive = 1;
    static constexpr std::uint8_t WorkTransmit = 2;

    // CHIP_LOWPWR values: the idle mode halts the chip's processor clock
    // and keeps its state; any command wakes it. Normal runs it again.
    static constexpr std::uint8_t LowPowerNormal = 0x00;
    static constexpr std::uint8_t LowPowerIdle = 0x04;
    static constexpr std::uint8_t LowPowerCodecOff = 0x10;

    // CodecSelect codes.
    static constexpr std::uint8_t CodecTlv320aic3204 = 1;

    // ACK_MESSAGE codes.
    static constexpr std::uint8_t AckReady = 0x01;
    static constexpr std::uint8_t AckReadyNoFirmware = 0x00;
    /// ACK_MESSAGE code: everything queued for the far end has gone out.
    static constexpr std::uint8_t AckAllSent = 0x0A;

    // PROCESS_MODE values.
    static constexpr std::uint8_t ProcessLayer2 = 0x02;
    static constexpr std::uint8_t ProcessAnalog = 0x80;

    // VOCODER_SEL values: AMBE+2, the one the radio's own firmware selects
    // on digital channels, and analog.
    static constexpr std::uint8_t VocoderAmbePlus2 = 0x04;
    static constexpr std::uint8_t VocoderDigital = 0x0C;
    static constexpr std::uint8_t VocoderAnalog = 0x10;

    enum class BootResult : std::uint8_t
    {
        Ready,
        /// Booted, but reports no application firmware.
        NoFirmware,
        NoAnswer,
        WrongAnswer,
        /// The boot program is not 2048 bytes.
        BadBlob,
    };

    Sct3258(hal::HostPortBus &bus, lib::FnRef<void(unsigned)> delayUs);

    /// Sends the boot program right after reset and waits for the chip to
    /// report ready. @p ackCode receives the code of its first ACK_MESSAGE.
    BootResult boot(std::span<const std::uint8_t> blob, std::uint8_t &ackCode, unsigned timeoutMs = 2000);

    /// The chip's status line says it has data for the host.
    bool dataWaiting();

    /// Sends one packet; an odd total length gets a pad byte.
    void send(std::uint8_t type, std::span<const std::uint8_t> fields);

    /// Waits up to @p timeoutMs for the next packet from the chip.
    bool receive(Packet &out, unsigned timeoutMs);

    /// How long a request waits for the chip's reply by default.
    static constexpr unsigned ReplyMs = 100;

    /// Tells whether @p reply answers the packet of @p fields sent; one that
    /// does not is a late answer to an earlier packet.
    using ReplyCheck = bool (*)(const Packet &reply, std::span<const std::uint8_t> fields);

    /// Sends a packet and waits for the chip's reply to it. Reports that
    /// arrive meanwhile are kept for nextReport(). With @p isAnswer, other
    /// replies are dropped as late ones to earlier packets, and the wait
    /// goes on.
    bool request(std::uint8_t type, std::span<const std::uint8_t> fields, Packet &reply, unsigned timeoutMs = ReplyMs,
        ReplyCheck isAnswer = nullptr);

    /// A query field (QueryProduct...) as text; false if not answered.
    bool queryText(std::uint8_t field, char *text, std::size_t capacity);

    /// Sends a control field and checks the chip's answer: the same field
    /// with status 0. Returns the status, or -1 without an answer.
    int control(std::span<const std::uint8_t> fields, unsigned timeoutMs = ReplyMs);
    /// Puts the chip into its idle, with the codec powered down unless
    /// @p codecOn. The next packet sent to it wakes it first. The chip
    /// answers only once woken, so this cannot tell whether it was taken:
    /// always true.
    bool rest(bool codecOn = false);
    /// Wakes a resting chip now, codec included; one awake is left as it
    /// is. A wake not answered is sent once more. False if the chip did not
    /// take that one either.
    bool wake();
    /// The last wake() of a resting chip had to be sent twice.
    bool wokenAgain() const { return m_wokenAgain; }
    bool resting() const { return m_resting; }
    /// As control(), in a packet of @p type (TypeDmr for DMR fields).
    int control(std::uint8_t type, std::span<const std::uint8_t> fields, unsigned timeoutMs = ReplyMs);

    /// Writes one external codec register through the chip (page, register,
    /// value). The chip passes the fields (a zero, page, register, value, two
    /// zeros) to the codec. True when the chip accepted it.
    bool codecWrite(std::uint8_t page, std::uint8_t reg, std::uint8_t value);

    /// Hands one DMR data frame to the chip for sending, with the channel's
    /// colour code: @p property (voice or data burst and its data type) and
    /// @p data. True when the chip acknowledged it; else lastFrameReply()
    /// tells what came instead. The first frame after the switch to
    /// transmit may take a few hundred milliseconds to be acknowledged.
    bool sendFrame(std::uint8_t colourCode, std::uint8_t property, std::span<const std::uint8_t> data,
        unsigned timeoutMs = 500);
    /// Waits until the chip reports the last frame sent; the next frame
    /// must not be handed over before. Other reports are kept.
    bool awaitSent(unsigned timeoutMs = 200);
    /// After a refused sendFrame(): the reply's type and first field, or
    /// -1 when nothing came.
    int lastFrameReply() const { return m_lastFrameReply; }
    /// Requests in a row the chip did not answer, or answered with an error
    /// instead of taking the command; any taken command clears it.
    int refusedInRow() const { return m_refusedInRow; }

    /// What the last request's wait took in, for a log when it went
    /// unanswered or was answered in an unusual way: each packet's type,
    /// length, first bytes and last two bytes.
    struct WaitTrace
    {
        struct Entry
        {
            std::uint8_t type = 0;
            std::uint16_t length = 0;
            std::uint8_t first[3]{};
            std::uint8_t last[2]{};
        };
        static constexpr std::size_t MaxEntries = 8;
        std::uint8_t count = 0;
        /// The answer came marked as a far-end report, as the chip marks
        /// it after an event the command brought.
        bool answerMarkedFarEnd = false;
        Entry entries[MaxEntries]{};
    };
    const WaitTrace &lastWait() const { return m_wait; }

    /// A packet the chip sent on its own: what it received from the far
    /// end, an event, or the note that everything queued has gone out.
    static bool isReport(const Packet &packet);
    /// The next report: one a request set aside, else one waiting now.
    /// False when there is none. Longer reports are cut to ReportBytes.
    bool nextReport(Packet &out);
    static constexpr std::size_t ReportBytes = 48;
    /// Drops the reports requests set aside, unread.
    void dropReports() { m_reports.clear(); }

private:
    int m_lastFrameReply = -1;
    bool m_resting = false;
    bool m_wokenAgain = false;
    // How long the first wake waits before it is sent again: several times
    // what the chip takes to answer.
    static constexpr unsigned WakeTryMs = 10;
    // The wake's own answer, after the late one to the rest.
    static constexpr unsigned WakeAnswerMs = 20;
    int m_refusedInRow = 0;
    WaitTrace m_wait;
    void trace(const Packet &packet);
    struct Report
    {
        std::uint8_t type;
        std::uint8_t length;
        std::uint8_t fields[ReportBytes];
    };
    void keep(const Packet &packet);

    hal::HostPortBus &m_bus;
    lib::FnRef<void(unsigned)> m_delayUs;
    PacketParser m_parser;
    lib::RingBuffer<Report, 8> m_reports;
};

} // namespace dmm::drivers::baseband
