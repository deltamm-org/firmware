// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Tommi Tauriainen

#pragma once

#include "dmm/drivers/baseband/sct3258.h"
#include "dmm/services/baseband.h"
#include "dmm/services/microphone_gain.h"
#include "dmm/services/volume_range.h"

#include <array>
#include <optional>
#include <span>

namespace dmm::services {

/// The SCT3258 with an audio codec behind it, reached through the chip; a
/// Baseband.
/// The chip sets the codec up once told which one it has; the board says
/// which, and which codec registers carry the speaker volume, the
/// microphone and the calibrated trims.
class Sct3258Baseband
{
public:
    /// One codec register: page and register.
    struct CodecRegister
    {
        std::uint8_t page;
        std::uint8_t reg;
    };
    /// One codec register write: page, register, value.
    struct CodecWrite
    {
        std::uint8_t page;
        std::uint8_t reg;
        std::uint8_t value;
    };
    /// The codec writes for one microphone gain.
    using MicrophoneGainWrites = std::array<CodecWrite, 2>;

    /// The codec as the board wires it.
    struct Audio
    {
        /// The chip's code for the codec (Sct3258::Codec...).
        std::uint8_t codec;
        /// Turns the microphone off: at start and after transmit.
        std::span<const CodecWrite> receive;
        /// Connects the microphone for transmit, in order, after the
        /// microphone gain's writes. It also sets the converter's level to
        /// the transmitter, which the speaker volume shares in receive.
        std::span<const CodecWrite> transmit;
        /// The speaker volume: the driver gain, with its muted value, and
        /// the converter's digital level before it.
        CodecRegister speakerDriver;
        std::uint8_t speakerMuted;
        CodecRegister speakerConverter;
        /// Their values for one volume step.
        struct SpeakerLevel
        {
            std::uint8_t driver;
            std::uint8_t converter;
        };
        using SpeakerSteps = std::array<SpeakerLevel, SpeakerVolumeSteps>;
        /// The steps 1..SpeakerVolumeSteps of each VolumeRange.
        std::array<SpeakerSteps, VolumeRanges> speakerRanges;
        /// The registers the calibrated codec trims go to.
        std::array<CodecRegister, 3> trims;
        /// SQ_LEVEL for the chip's own carrier squelch, on digital and on
        /// analog channels: gain adjust, LNA, forced RF gain, check
        /// interval, then the digital and analog noise thresholds (high,
        /// low; big-endian words). Empty: the chip's defaults.
        std::span<const std::uint8_t> digitalSquelch;
        std::span<const std::uint8_t> analogSquelch;
        /// The board's FM demodulator output reaches the chip with its
        /// polarity reversed; digital receive tells the chip so.
        bool demodulatorInverted;
        /// Voice enhancement: up to three peaking bands on the transmitted
        /// voice, each with a broadband level. A band at 0 Hz is unused.
        struct EqualizerBand
        {
            float hz;
            float gainDb;
            float q;
            float levelDb;
        };
        std::array<EqualizerBand, 3> transmitEqualizer{};
        /// The codec writes for a microphone gain in dB (microphone_gain);
        /// nullptr: the transmit writes alone set the gain.
        MicrophoneGainWrites (*microphoneGain)(int db) = nullptr;
    };

    /// The radio's calibrated values for the chip and codec.
    struct Trims
    {
        /// The analog-mode gain words for ANALOG_CONFIG.
        std::array<std::uint8_t, 10> analogGains;
        /// Values for Audio::trims.
        std::array<std::uint8_t, 3> codec;
    };
    /// The calibrated values, or nothing until a calibration has been read.
    using TrimsSource = std::optional<Trims> (*)();

    /// The radio's calibrated values for digital receive at one frequency.
    struct DigitalTrims
    {
        /// DC_OFFSET: converter offsets and output gains.
        std::array<std::uint8_t, 12> dcOffset;
        /// DEMOD_GAIN.
        std::array<std::uint8_t, 2> demodGain;
        /// MOD_GAIN, for transmit.
        std::array<std::uint8_t, 2> modGain;
        /// DIGI_SPEAKER_GAIN and DIGI_MIC_GAIN; nothing keeps the chip's
        /// own.
        std::optional<std::array<std::uint8_t, 2>> speakerGain;
        std::optional<std::array<std::uint8_t, 2>> micGain;
        /// DMR_OFFSET: transmit slot timing.
        std::optional<std::array<std::uint8_t, 8>> slotTiming;

        bool operator==(const DigitalTrims &) const = default;
    };
    using DigitalTrimsSource = std::optional<DigitalTrims> (*)(std::uint32_t hz);

    Sct3258Baseband(drivers::baseband::Sct3258 &chip, BasebandBoard &board, std::span<const std::uint8_t> bootBlob,
        const Audio &audio, TrimsSource trims, DigitalTrimsSource digitalTrims = nullptr);

    /// Also writes the codec trims if the calibration has been read.
    bool start();
    BasebandInfo info();
    bool running() const { return m_info.running; }
    /// Takes effect at once; while the microphone is connected, the
    /// converter's part of it only after that.
    bool setSpeakerVolume(int step, VolumeRange range);
    bool muteSpeaker(bool muted);
    bool playTone(std::uint16_t hz, std::uint16_t ms, int percent);
    /// Also writes the codec trims if start() could not.
    bool setAnalog(bool wide);
    bool setWorkMode(BasebandWorkMode mode);
    bool setVoiceEnhancement(bool on);
    bool setCarrier(bool present);
    bool stopReceiving();
    bool setMicrophone(bool on);
    void setMicrophoneGain(int digitalDb, int analogDb);
    /// Also switches the vocoder over (a few seconds the first time) and
    /// sets the DMR call options once after start().
    bool setDigital(const dmr::ChannelSettings &settings, std::uint32_t receiveHz, std::uint32_t transmitHz, bool repeater);
    bool nextEvent(dmr::Event &event);
    /// False unless the digital reception is set up and the chip took it.
    bool searchSlot(int slot);
    /// False unless the digital reception is set up and the chip took it.
    bool stopListening();
    /// False unless the digital reception is set up and the chip took it.
    bool listenAgain();
    /// False unless the chip runs.
    bool rest(bool audioOn);
    /// False unless the chip runs and took the wake.
    bool wake();
    bool startDigitalCall(const dmr::ChannelSettings &settings, const dmr::FullLc &lc, std::uint32_t transmitHz, bool timed,
        PowerLevel level);
    bool endDigitalCall(const dmr::ChannelSettings &settings, const dmr::FullLc &lc);
    bool wakeRepeater(const dmr::ChannelSettings &settings, std::uint32_t source);
    /// Idles the chip, then puts it into its idle power mode with the
    /// codec powered down.
    bool switchOff();
    /// "codec <page> <reg> <value>", "packet <type> <bytes>" (hex).
    bool debugCommand(std::string_view command);
    const char *debugHelp() const;

    /// Writes one codec register; false unless running and accepted.
    bool codecWrite(std::uint8_t page, std::uint8_t reg, std::uint8_t value);
    /// Sends one raw packet, then logs every packet the chip sends within
    /// @p waitMs (at most four); returns how many.
    int exchange(std::uint8_t type, std::span<const std::uint8_t> fields, unsigned waitMs);

private:
    bool fail(const char *problem);
    bool write(std::span<const CodecWrite> writes);
    /// Hands over the first frame after the switch to transmit, again if
    /// the chip does not take it.
    bool sendFirstFrame(std::uint8_t colourCode, std::uint8_t property, std::span<const std::uint8_t> data);
    /// MOD_GAIN, DIGI_MIC_GAIN and DMR_OFFSET for transmitting at
    /// @p transmitHz and power @p level.
    void sendTransmitTrims(std::uint32_t transmitHz, PowerLevel level);
    /// Tells the chip the carrier is gone, then puts it in transmit mode.
    bool leaveReceive();
    /// The carrier ready value for this board's demodulator.
    std::uint8_t carrierReady() const;
    bool enterTransmit();
    /// The codec's values for the volume step; the lowest one's when muted.
    const Audio::SpeakerLevel &speakerLevel() const;
    /// The codec's receive levels, at start and after transmit.
    bool writeReceive();
    /// The microphone gain for the current mode, then the transmit writes.
    bool writeTransmit();
    /// The converter's level for the volume, if it changes.
    bool writeSpeakerDriver();
    bool writeSpeakerConverter();
    void writeTrims(const Trims &trims);
    bool selectVocoder(std::uint8_t vocoder);
    bool toEvent(const drivers::baseband::Packet &report, dmr::Event &event) const;

    drivers::baseband::Sct3258 &m_chip;
    BasebandBoard &m_board;
    std::span<const std::uint8_t> m_blob;
    const Audio &m_audio;
    TrimsSource m_trims;
    DigitalTrimsSource m_digitalTrims;
    BasebandInfo m_info;
    bool m_trimsWritten = false;
    std::uint8_t m_vocoder = 0;
    bool m_voiceEnhancement = false;
    int m_volumeStep = 0;
    bool m_speakerMuted = false;
    VolumeRange m_volumeRange = VolumeRange::AllRound;
    // The codec has the transmit levels.
    bool m_transmitLevels = false;
    // The converter's receive level the codec has, if known.
    std::optional<std::uint8_t> m_converterSent;
    bool m_callOptionsSet = false;
    // The digital receive settings the chip has, so that a retune sends only
    // what changed; m_digitalSet false: send them all.
    bool m_digitalSet = false;
    // A digital reception rested since it last listened: it is set to
    // receive again before it listens.
    bool m_rested = false;
    std::optional<DigitalTrims> m_digitalTrimsSent;
    // The digital speaker gain last logged: each new one is logged once.
    std::optional<std::array<std::uint8_t, 2>> m_speakerGainLogged;
    std::uint8_t m_colourCodeSent = 0;
    int m_digitalMicGainDb = microphone_gain::StandardDb;
    int m_analogMicGainDb = microphone_gain::StandardDb;
};

} // namespace dmm::services
