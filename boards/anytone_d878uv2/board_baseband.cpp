// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Tommi Tauriainen

#include "board_baseband.h"

#include "dmm/hal/cortex_m/core.h"
#include "dmm/hal/gd32f30x/clock.h"
#include "dmm/os/os.h"

#include <initializer_list>

namespace board {

namespace hal = dmm::hal::gd32f30x;
using hal::PinMode;

namespace {

using CodecWrite = dmm::services::Sct3258Baseband::CodecWrite;

// TLV320AIC3204 registers (page, register).
constexpr std::uint8_t Page0 = 0;
constexpr std::uint8_t Page1 = 1;
constexpr std::uint8_t HplGain = 16; // page 1: headphone-left driver gain, 6-bit dB
constexpr std::uint8_t HplMuted = 0x40;
constexpr std::uint8_t LeftOutGain = 18;       // page 1
constexpr std::uint8_t RightOutGain = 19;      // page 1
constexpr std::uint8_t LeftMicPositive = 52;   // page 1: 0 = nothing connected
constexpr std::uint8_t LeftMicPgaVolume = 59;  // page 1
constexpr std::uint8_t RightMicPgaVolume = 60; // page 1
constexpr std::uint8_t LeftDacVolume = 65;     // page 0: signed, 0.5 dB steps
constexpr std::uint8_t LeftAgcControl = 86;    // page 0
constexpr std::uint8_t LeftAgcMaxGain = 88;    // page 0

constexpr std::uint8_t MicIn1Left20k = 0x80;
constexpr std::uint8_t MicGain16Db = 32;
constexpr std::uint8_t AgcOn = 0x80;

constexpr CodecWrite Receive[] = {
    {Page1, LeftMicPositive, 0x00},
};

// Transmit: DAC back to 0 dB, the microphone on the left input through
// 20 kOhm, input amplifier +16 dB, left AGC on with the same target; the
// microphone is connected last.
constexpr CodecWrite Transmit[] = {
    {Page0, LeftDacVolume, 0},
    {Page1, LeftMicPgaVolume, MicGain16Db},
    {Page0, LeftAgcControl, AgcOn | MicGain16Db},
    {Page0, LeftAgcMaxGain, MicGain16Db},
    {Page1, LeftMicPositive, MicIn1Left20k},
};

// The demodulated FM signal reaches the baseband with its polarity
// reversed: digital receive decodes nothing otherwise.

// The baseband's own carrier squelch: no gain adjust, no forced RF gain,
// a check every 80 ms (60 units), noise thresholds 0x0F3C high and 0x0A8C
// low. On analog channels the analog thresholds are off.
constexpr std::uint8_t DigitalSquelch[] = {0x00, 0x00, 0x00, 0x3C, 0x0F, 0x3C, 0x0A, 0x8C, 0x0F, 0x3C, 0x0A, 0x8C};
constexpr std::uint8_t AnalogSquelch[] = {0x00, 0x00, 0x00, 0x3C, 0x0F, 0x3C, 0x0A, 0x8C, 0xFF, 0xFF, 0xFF, 0xFF};

using dmm::services::SpeakerVolumeSteps;
using dmm::services::VolumeRanges;
using SpeakerSteps = dmm::services::Sct3258Baseband::Audio::SpeakerSteps;

// A volume range from its steps in dB. The driver gain goes no lower than
// -6 dB; the DAC takes the rest.
constexpr SpeakerSteps speakerSteps(const std::array<int, SpeakerVolumeSteps> &db)
{
    constexpr int LowestDriverDb = -6;
    constexpr int DacStepsPerDb = 2;
    SpeakerSteps steps{};
    for (std::size_t i = 0; i < steps.size(); ++i) {
        const int driver = db[i] < LowestDriverDb ? LowestDriverDb : db[i];
        const int dac = db[i] - driver;
        steps[i] = {static_cast<std::uint8_t>(driver & 0x3F), static_cast<std::uint8_t>(dac * DacStepsPerDb)};
    }
    return steps;
}

// Indoor is level 1 made 12 dB quieter. The all-round range has its shape,
// stretched to end at the loudest step of level 5.
constexpr std::array<SpeakerSteps, VolumeRanges> SpeakerRanges{
    speakerSteps({-18, -14, -10, -6, 0, 5, 7, 9, 11, 13, 15, 17, 19, 21, 23}),   // all-round
    speakerSteps({-18, -16, -14, -12, -9, -7, -6, -5, -4, -3, -2, -1, 0, 1, 2}), // indoor
    speakerSteps({-6, -4, -2, 0, 3, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14}),         // level 1
    speakerSteps({-6, -4, -2, 0, 3, 6, 8, 10, 11, 12, 13, 14, 15, 16, 17}),
    speakerSteps({-6, -2, 0, 3, 6, 8, 10, 12, 13, 14, 15, 16, 17, 18, 19}),
    speakerSteps({-6, 3, 6, 8, 10, 12, 13, 14, 15, 16, 17, 18, 19, 20, 21}),
    speakerSteps({-6, 3, 6, 8, 10, 12, 14, 16, 17, 18, 19, 20, 21, 22, 23}),
    speakerSteps({-6, 3, 8, 12, 14, 16, 17, 18, 19, 20, 21, 22, 23, 24, 25}),
    speakerSteps({-6, 3, 8, 12, 16, 18, 19, 20, 21, 22, 23, 24, 25, 26, 27}),
    speakerSteps({-6, 3, 8, 12, 16, 18, 20, 22, 23, 24, 25, 26, 27, 28, 29}), // level 8
};

constexpr dmm::services::Sct3258Baseband::Audio Audio{
    .codec = dmm::drivers::baseband::Sct3258::CodecTlv320aic3204,
    .receive = Receive,
    .transmit = Transmit,
    .speakerDriver = {Page1, HplGain},
    .speakerMuted = HplMuted,
    .speakerConverter = {Page0, LeftDacVolume},
    .speakerRanges = SpeakerRanges,
    .trims = {{{Page1, LeftOutGain}, {Page1, RightOutGain}, {Page1, RightMicPgaVolume}}},
    .digitalSquelch = DigitalSquelch,
    .analogSquelch = AnalogSquelch,
    .demodulatorInverted = true,
    // Voice enhancement: a little less around 180 Hz, a lift around 2.4 kHz
    // with the rest 1.7 dB down, and a narrow dip at 2 kHz.
    .transmitEqualizer = {{{184.0F, -3.3F, 0.95F, 0.0F}, {2450.0F, 4.1F, 1.25F, -1.7F}, {1990.0F, -3.1F, 4.5F, 0.0F}}},
};

void outputLow(Pin pin)
{
    hal::write(pin, false);
    hal::configure(pin, PinMode::Output);
}

} // namespace

void BoardBaseband::configurePins()
{
    m_port.release();
    for (Pin pin : {BasebandEnableFirst, BasebandEnableSecond, BasebandReset, BasebandWake, BasebandRestart, BasebandSleep,
             BasebandModeStrap, BasebandPort.chipSelect, BasebandPort.write, BasebandPort.read}) {
        outputLow(pin);
    }
}

void BoardBaseband::powerUpAndReset()
{
    // From any state, also a running chip: reset, power off and let it
    // drain, with every line low. The mode strap must be driven low again:
    // after start-up the chip uses that line itself.
    configurePins();
    dmm::os::sleepMs(BasebandOffMs);

    hal::write(BasebandEnableFirst, true);
    m_port.configurePins(); // strobes and select idle high, data lines in
    hal::write(BasebandEnableSecond, true);
    dmm::os::sleepMs(BasebandSettleMs);
    hal::write(BasebandReset, true);
    dmm::os::sleepMs(BasebandResetHighMs);
    hal::write(BasebandReset, false);
    dmm::os::sleepMs(BasebandResetLowMs);
    hal::write(BasebandReset, true); // the chip now waits for its boot program
    hal::configure(BasebandModeStrap, PinMode::InputPullDown);
}

void BoardBaseband::pollDelayUs(unsigned us)
{
    static unsigned busyUs = 0;
    busyUs += us;
    if (busyUs >= 1000) {
        busyUs = 0;
        dmm::os::sleepMs(1);
        return;
    }
    dmm::hal::cortex_m::busyWaitCycles(us * (hal::SystemClockHz / 1'000'000));
}

const dmm::services::Sct3258Baseband::Audio &basebandAudio()
{
    return Audio;
}

} // namespace board
