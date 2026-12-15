// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Tommi Tauriainen

#include "dmm/os/os.h"
#include "dmm/services/d878uv2_calibration.h"
#include "dmm/services/rda1846_transceiver.h"
#include "dmm/services/squelch_gate.h"

#include <doctest/doctest.h>

#include <algorithm>
#include <array>
#include <map>
#include <string>
#include <vector>

using dmm::drivers::radio::Rda1846;
using dmm::services::D878Uv2Calibration;
using dmm::services::FmChannel;
using dmm::services::Rda1846Transceiver;
using dmm::services::SquelchGate;
using dmm::services::Tone;

namespace {

class FakeBus final : public dmm::hal::RegisterBus
{
public:
    std::uint16_t read(std::uint8_t address) override { return registers[address]; }
    void write(std::uint8_t address, std::uint16_t value) override
    {
        registers[address] = value;
        events.push_back("r" + std::to_string(address) + "=" + std::to_string(value));
    }

    std::map<std::uint8_t, std::uint16_t> registers;
    std::vector<std::string> events;
};

class FakeRf final : public dmm::services::RfHardware
{
public:
    void setReferenceTrim(std::uint16_t v) override { trim = v; }
    void setReceiveTune(std::uint16_t v) override { tune = v; }
    void setTransmitPath(bool on) override
    {
        path = on;
        note(on ? "path on" : "path off");
    }
    void setPowerAmplifier(bool on) override
    {
        amplifier = on;
        note(on ? "pa on" : "pa off");
    }
    void setPowerControl(std::uint16_t v) override
    {
        power = v;
        note("power " + std::to_string(v));
    }
    void setSlotKeying(std::uint16_t v, bool s) override
    {
        slotPower = v;
        slotShaped = s;
        note("slots " + std::to_string(v));
    }
    void note(const std::string &s)
    {
        if (events != nullptr) {
            events->push_back(s);
        }
    }

    std::vector<std::string> *events = nullptr;

    int trim = -1;
    int tune = -1;
    bool path = true;
    bool amplifier = true;
    int power = -1;
    int slotPower = -1;
    bool slotShaped = false;
};

void noSleep(unsigned) {}

constexpr Rda1846Transceiver::Pins BoardPins{3, 0, 4, 5, 7, 2, 6, 300'000'000, 165'000'000, 0xFFF};

D878Uv2Calibration calibration()
{
    std::array<std::uint8_t, D878Uv2Calibration::Bytes> d{};
    d[0x14] = 'w';
    d[0x15] = 'w';
    d[0x00] = 0x12; // trim 0x0812
    d[0x01] = 0x08;
    d[0x09] = 120;  // UHF squelch base
    d[0x0A] = 0xE8; // 1000 at 400 MHz
    d[0x0B] = 0x03;
    d[0x0C] = 0xD0; // 2000 at 440 MHz
    d[0x0D] = 0x07;
    d[0x0E] = 0xB8; // 3000 at 480 MHz
    d[0x0F] = 0x0B;
    d[0x29] = 110;  // VHF squelch base
    d[0x02] = 40;   // UHF Low power base
    d[0x05] = 120;  // UHF Turbo power base
    d[0x22] = 30;   // VHF Low power base
    d[0x06] = 0x2A; // deviation: voice, CTCSS, DCS
    d[0x07] = 0x12;
    d[0x08] = 0x0C;
    return D878Uv2Calibration(d);
}

// The calibration the transceiver's trims come from in a test, as the
// board hands them over.
const D878Uv2Calibration *testCalibration = nullptr;

std::optional<Rda1846Transceiver::ReceiveTrims> receiveTrims(std::uint32_t hz, int level)
{
    const auto trim = testCalibration->referenceTrim();
    const auto tune = testCalibration->rxTune(hz);
    const auto threshold = testCalibration->squelchThreshold(hz, level);
    if (!trim || !tune || !threshold) {
        return std::nullopt;
    }
    return Rda1846Transceiver::ReceiveTrims{*trim, *tune, -*threshold};
}

std::optional<Rda1846Transceiver::TransmitTrims> transmitTrims(std::uint32_t hz, dmm::services::PowerLevel level)
{
    const auto trim = testCalibration->referenceTrim();
    const auto power = testCalibration->txPower(hz, level);
    const auto deviation = testCalibration->deviation();
    if (!trim || !power || !deviation) {
        return std::nullopt;
    }
    return Rda1846Transceiver::TransmitTrims{*trim, *power, deviation->voice, deviation->ctcss, deviation->dcs};
}

constexpr Rda1846Transceiver::TrimsSource TestTrims{receiveTrims, transmitTrims};

std::uint16_t gpioField(std::uint16_t gpio, unsigned pin)
{
    return static_cast<std::uint16_t>((gpio >> (2 * pin)) & 3);
}

} // namespace

TEST_CASE("the squelch gate needs three polls either way")
{
    CHECK(Rda1846Transceiver::squelchOpenNoiseDb(true, 3) == 56);
    CHECK(Rda1846Transceiver::squelchOpenNoiseDb(false, 1) == 50);

    SquelchGate g;
    CHECK_FALSE(g.rising());
    CHECK_FALSE(g.update(true));
    CHECK(g.rising());
    CHECK_FALSE(g.update(true));
    CHECK(g.update(true));
    CHECK_FALSE(g.rising()); // open: no longer rising
    CHECK(g.update(false));  // one dropout changes nothing
    CHECK(g.update(true));
    CHECK(g.update(false));
    CHECK(g.update(false));
    CHECK_FALSE(g.update(false));
    g.setForcedOpen(true);
    CHECK(g.update(false));
    CHECK_FALSE(g.heard());
    g.setForcedOpen(false);
    CHECK_FALSE(g.open());
}

TEST_CASE("a tone gate opens and closes after its own counts")
{
    SquelchGate g(5, 15);
    for (int i = 0; i < 4; ++i) {
        CHECK_FALSE(g.update(true));
    }
    CHECK(g.update(true));
    for (int i = 0; i < 14; ++i) {
        CHECK(g.update(false));
    }
    CHECK_FALSE(g.update(false));
    g.setCounts(5, 90);
    for (int i = 0; i < 5; ++i) {
        g.update(true);
    }
    for (int i = 0; i < 89; ++i) {
        CHECK(g.update(false));
    }
    CHECK_FALSE(g.update(false));
}

TEST_CASE("start leaves the microphone muted and every RF switch off")
{
    FakeBus bus;
    bus.registers[0x00] = 0x1846;
    Rda1846 chip(bus);
    FakeRf rf;
    Rda1846Transceiver fm(chip, rf, BoardPins, noSleep, TestTrims);
    REQUIRE(fm.start());
    const std::uint16_t gpio = bus.registers[0x1F];
    CHECK(gpio == 0x9AE2);
    CHECK(gpioField(gpio, 3) == 3); // mic muted
    CHECK(gpioField(gpio, 6) == 1); // squelch signal out
    for (unsigned pin : {0u, 2u, 4u, 5u, 7u}) {
        CHECK(gpioField(gpio, pin) == 2); // low
    }
    CHECK(rf.power == 0);
    CHECK_FALSE(rf.amplifier);
    CHECK_FALSE(rf.path);
    CHECK_FALSE(fm.receiving());
}

TEST_CASE("receive applies trim, tuning and squelch, then opens one front end")
{
    FakeBus bus;
    bus.registers[0x00] = 0x1846;
    Rda1846 chip(bus);
    FakeRf rf;
    Rda1846Transceiver fm(chip, rf, BoardPins, noSleep, TestTrims);
    REQUIRE(fm.start());
    const D878Uv2Calibration cal = calibration();
    testCalibration = &cal;

    CHECK(fm.receive(FmChannel{433'500'000, 0, false, {}, {}, false}, 1) == nullptr);
    CHECK(fm.receiving());
    CHECK(rf.trim == 0x0812);
    CHECK(rf.tune == 1837); // 1000 + 1000 * 33.5 / 40
    CHECK(bus.registers[0x30] == 0x4026);
    CHECK(bus.registers[0x49] == Rda1846::squelchWord(-120, -123));
    CHECK(bus.registers[0x48] == ((50 << 7) | 47)); // narrow, level 1
    CHECK(gpioField(bus.registers[0x1F], 0) == 3);  // UHF front end on
    CHECK(gpioField(bus.registers[0x1F], 4) == 2);  // VHF front end off
    CHECK(gpioField(bus.registers[0x1F], 3) == 3);  // mic still muted
    CHECK(rf.power == 0);
    CHECK_FALSE(rf.amplifier);

    // Changing to VHF swaps the front ends.
    CHECK(fm.receive(FmChannel{145'500'000, 0, true, {}, {}, false}, 1) == nullptr);
    CHECK(gpioField(bus.registers[0x1F], 0) == 2);
    CHECK(gpioField(bus.registers[0x1F], 4) == 3);
    CHECK(bus.registers[0x30] == 0x7026);
    CHECK(bus.registers[0x48] == ((60 << 7) | 57)); // wide, level 1

    const auto calibrated = rf.tune;
    CHECK(fm.debugCommand("tune 4000"));
    CHECK(rf.tune == 4000);
    CHECK_FALSE(fm.debugCommand("tune 4096")); // past the board's range
    CHECK(fm.debugCommand("tune auto"));
    CHECK(rf.tune == calibrated);
    CHECK(fm.debugCommand("tune 4000"));
    CHECK(fm.receive(FmChannel{433'500'000, 0, false, {}, {}, false}, 1) == nullptr);
    CHECK(rf.tune == 1837); // a new receive puts the calibrated value back

    fm.idle();
    CHECK_FALSE(fm.receiving());
    CHECK(bus.registers[0x30] == 0x4006);
}

TEST_CASE("a sleeping receiver keeps its tuning and wakes on the same front end")
{
    FakeBus bus;
    bus.registers[0x00] = 0x1846;
    Rda1846 chip(bus);
    FakeRf rf;
    Rda1846Transceiver fm(chip, rf, BoardPins, noSleep, TestTrims);
    REQUIRE(fm.start());
    const D878Uv2Calibration cal = calibration();
    testCalibration = &cal;

    fm.sleepReceiver(); // not receiving: nothing to do
    CHECK_FALSE(fm.receiverAsleep());

    REQUIRE(fm.receive(FmChannel{145'500'000, 0, true, {}, {}, false}, 1) == nullptr);
    const std::uint16_t frequencyHigh = bus.registers[0x29];
    const std::uint16_t frequencyLow = bus.registers[0x2A];
    fm.sleepReceiver();
    CHECK(fm.receiverAsleep());
    CHECK_FALSE(fm.receiving());
    CHECK(bus.registers[0x30] == 0x7002);          // deep sleep
    CHECK(gpioField(bus.registers[0x1F], 4) == 2); // VHF front end off
    CHECK(gpioField(bus.registers[0x1F], 0) == 2);

    fm.wakeReceiver();
    CHECK_FALSE(fm.receiverAsleep());
    CHECK(fm.receiving());
    CHECK(bus.registers[0x30] == 0x7026);
    CHECK(gpioField(bus.registers[0x1F], 4) == 3);
    CHECK(bus.registers[0x29] == frequencyHigh);
    CHECK(bus.registers[0x2A] == frequencyLow);

    fm.sleepReceiver();
    fm.idle();
    CHECK_FALSE(fm.receiverAsleep());
    CHECK(bus.registers[0x30] == 0x7006); // powered again
    fm.wakeReceiver();                    // idle wins
    CHECK_FALSE(fm.receiving());

    // Tuning anew or transmitting from sleep powers the chip up first.
    fm.sleepReceiver();
    REQUIRE(fm.receive(FmChannel{145'500'000, 0, true, {}, {}, false}, 1) == nullptr);
    CHECK_FALSE(fm.receiverAsleep());
    CHECK(fm.receiving());
    CHECK(bus.registers[0x30] == 0x7026);
    fm.sleepReceiver();
    REQUIRE(fm.transmit(FmChannel{145'500'000, 145'500'000, true, {}, {}, false}, dmm::services::PowerLevel::Low) == nullptr);
    CHECK_FALSE(fm.receiverAsleep());
    CHECK(fm.transmitting());
    CHECK(bus.registers[0x30] == 0x7046);
    fm.endTransmit();

    // With the GPS receiver's supply on a chip pin switched on, the chip
    // only idles, so the pin keeps its level.
    REQUIRE(fm.receive(FmChannel{145'500'000, 0, true, {}, {}, false}, 1) == nullptr);
    fm.setGpsPower(true);
    fm.sleepReceiver();
    CHECK(fm.receiverAsleep());
    CHECK(bus.registers[0x30] == 0x7006);
    fm.wakeReceiver();
    CHECK(bus.registers[0x30] == 0x7026);
    fm.setGpsPower(false);
}

TEST_CASE("a lost synthesizer lock is put right while receiving, at most every 100 ms")
{
    constexpr Rda1846::Setting Relock[] = {{0x27, 0x74A4, 10}, {0x27, 0x7CA4}, {0x27, 0x6CA4}};
    Rda1846::Tuning withRelock = Rda1846::makerTuning();
    withRelock.relock = Relock;
    const D878Uv2Calibration cal = calibration();
    testCalibration = &cal;
    const FmChannel channel{145'500'000, 0, false, {}, {}, true};

    // Steps of its own: written instead of a new set-up.
    {
        FakeBus bus;
        bus.registers[0x00] = 0x1846;
        Rda1846 chip(bus, withRelock);
        FakeRf rf;
        Rda1846Transceiver fm(chip, rf, BoardPins, noSleep, TestTrims);
        REQUIRE(fm.start());
        fm.keepLocked(); // not receiving: nothing read or written
        REQUIRE(fm.receive(channel, 1) == nullptr);
        bus.events.clear();
        bus.registers[0x0D] = 0; // unlocked
        fm.keepLocked();         // just tuned
        CHECK(bus.events.empty());
        dmm::os::sleepMs(110);
        fm.keepLocked();
        CHECK(bus.events == std::vector<std::string>{"r39=29860", "r39=31908", "r39=27812"});
        bus.events.clear();
        fm.keepLocked(); // checked just now
        CHECK(bus.events.empty());
        bus.registers[0x0D] = 0x8000;
        dmm::os::sleepMs(110);
        fm.keepLocked();
        CHECK(bus.events.empty());
    }

    // No steps: the receiver is set up again, on the same channel.
    {
        FakeBus bus;
        bus.registers[0x00] = 0x1846;
        Rda1846 chip(bus);
        FakeRf rf;
        Rda1846Transceiver fm(chip, rf, BoardPins, noSleep, TestTrims);
        REQUIRE(fm.start());
        REQUIRE(fm.receive(channel, 1) == nullptr);
        const std::uint16_t frequencyLow = bus.registers[0x2A];
        bus.registers[0x2A] = 0;
        bus.registers[0x0D] = 0;
        dmm::os::sleepMs(110);
        fm.keepLocked();
        CHECK(bus.registers[0x2A] == frequencyLow);
        CHECK(fm.receiving());

        // Asleep, the receiver is not checked.
        fm.sleepReceiver();
        bus.events.clear();
        dmm::os::sleepMs(110);
        fm.keepLocked();
        CHECK(bus.events.empty());
    }
}

TEST_CASE("FM transmit adds the band setting's extra voice deviation; digital stays at none")
{
    constexpr Rda1846::DeviationStep Steps[] = {{0, 300'000'000, 0x8543, 0x11}};
    Rda1846::Tuning tuning = Rda1846::makerTuning();
    tuning.deviationSteps = Steps;
    FakeBus bus;
    bus.registers[0x00] = 0x1846;
    Rda1846 chip(bus, tuning);
    FakeRf rf;
    Rda1846Transceiver fm(chip, rf, BoardPins, noSleep, TestTrims);
    REQUIRE(fm.start());
    const D878Uv2Calibration cal = calibration();
    testCalibration = &cal;

    // 136.5 MHz takes 0x8543 near the reference's harmonic.
    REQUIRE(fm.transmit(FmChannel{136'500'000, 136'500'000, false, {}, {}, false}, dmm::services::PowerLevel::Low) == nullptr);
    CHECK((bus.registers[0x59] >> 6) == 0x2A + 0x11);
    fm.endTransmit();
    REQUIRE(fm.transmit(FmChannel{145'000'000, 145'000'000, false, {}, {}, false}, dmm::services::PowerLevel::Low) == nullptr);
    CHECK((bus.registers[0x59] >> 6) == 0x2A);
    fm.endTransmit();
    REQUIRE(fm.transmit(FmChannel{136'500'000, 136'500'000, false, {}, {}, true}, dmm::services::PowerLevel::Low) == nullptr);
    CHECK(bus.registers[0x59] == 0);
}

TEST_CASE("the FM microphone gain takes the nearest level and makes up the rest with the voice gain")
{
    constexpr Rda1846::WidthSetting Transmit[] = {{0x41, 0x070F, 0x070F, 0x070F}, {0x44, 0x09FF, 0x09FF, 0x0BFF}};
    constexpr std::uint8_t Gains[] = {7, 8, 9, 10, 12};
    Rda1846::Tuning tuning = Rda1846::makerTuning();
    tuning.transmit = Transmit;
    tuning.microphoneGains = Gains;
    FakeBus bus;
    bus.registers[0x00] = 0x1846;
    Rda1846 chip(bus, tuning);
    FakeRf rf;
    Rda1846Transceiver fm(chip, rf, BoardPins, noSleep, TestTrims);
    REQUIRE(fm.start());
    const D878Uv2Calibration cal = calibration();
    testCalibration = &cal;
    const FmChannel analog{145'000'000, 145'000'000, false, {}, {}, false};
    auto transmit = [&](int db, const FmChannel &channel) {
        fm.setMicrophoneGain(db);
        REQUIRE(fm.transmit(channel, dmm::services::PowerLevel::Low) == nullptr);
        fm.endTransmit();
    };

    transmit(16, analog); // the middle level: the tables' own
    CHECK(bus.registers[0x44] == 0x09FF);
    CHECK(bus.registers[0x41] == 0x070F);
    transmit(21, analog); // the top level
    CHECK(bus.registers[0x44] == 0x0CFF);
    CHECK(bus.registers[0x41] == 0x070F);
    transmit(24, analog); // the top level, 3 dB more
    CHECK(bus.registers[0x44] == 0x0CFF);
    CHECK(bus.registers[0x41] == 0x0715);
    transmit(13, analog); // between 12 and 14 dB: the lower level, 1 dB more
    CHECK(bus.registers[0x44] == 0x07FF);
    CHECK(bus.registers[0x41] == 0x0711);
    transmit(0, analog); // the lowest level, 12 dB less
    CHECK(bus.registers[0x44] == 0x07FF);
    CHECK(bus.registers[0x41] == 0x0704);
    transmit(0, FmChannel{433'450'000, 433'450'000, false, {}, {}, true}); // digital keeps its own
    CHECK(bus.registers[0x44] == 0x0BFF);
    CHECK(bus.registers[0x41] == 0x070F);
}

TEST_CASE("a receive tone has its own detector and flag, apart from the carrier")
{
    FakeBus bus;
    bus.registers[0x00] = 0x1846;
    Rda1846 chip(bus);
    FakeRf rf;
    Rda1846Transceiver fm(chip, rf, BoardPins, noSleep, TestTrims);
    REQUIRE(fm.start());
    const D878Uv2Calibration cal = calibration();
    testCalibration = &cal;

    FmChannel channel{145'500'000, 145'500'000, true, {}, {}, false};
    channel.receiveTone = Tone{Tone::Kind::Ctcss, 885, false};
    REQUIRE(fm.receive(channel, 1) == nullptr);
    CHECK(bus.registers[0x4A] == 8850);
    CHECK((bus.registers[0x3A] & 0x1F) == 0x01);
    bus.registers[0x21] = 0x000F;
    bus.registers[0x1C] = 0x0001; // carrier, no tone yet
    CHECK(fm.status().carrier);
    CHECK_FALSE(fm.status().toneHeard);
    bus.registers[0x1C] = 0x0201; // carrier and the CTCSS tone
    CHECK(fm.status().toneHeard);
    bus.registers[0x1C] = 0x0200; // the tone without the carrier flag
    CHECK_FALSE(fm.status().carrier);
    CHECK(fm.status().toneHeard);

    channel.receiveTone = Tone{Tone::Kind::Dcs, 023, true};
    REQUIRE(fm.receive(channel, 1) == nullptr);
    CHECK((bus.registers[0x3A] & 0x3F) == 0x2C);
    CHECK(bus.registers[0x4E] == 0x2582);
    bus.registers[0x1C] = 0x0081; // normal DCS: not this tone
    CHECK_FALSE(fm.status().toneHeard);
    bus.registers[0x1C] = 0x0041;
    CHECK(fm.status().toneHeard);

    channel.receiveTone = Tone{};
    REQUIRE(fm.receive(channel, 1) == nullptr);
    CHECK((bus.registers[0x3A] & 0x1F) == 0);
    bus.registers[0x1C] = 0x02C5;
    CHECK_FALSE(fm.status().toneHeard);
}

TEST_CASE("DCS transmit uses the DCS deviation")
{
    using dmm::services::PowerLevel;
    FakeBus bus;
    bus.registers[0x00] = 0x1846;
    Rda1846 chip(bus);
    FakeRf rf;
    Rda1846Transceiver fm(chip, rf, BoardPins, noSleep, TestTrims);
    REQUIRE(fm.start());
    const D878Uv2Calibration cal = calibration();
    testCalibration = &cal;
    FmChannel channel{433'500'000, 433'500'000, false, {}, {}, false};
    channel.transmitTone = Tone{Tone::Kind::Dcs, 023, false};
    REQUIRE(fm.transmit(channel, PowerLevel::Low) == nullptr);
    CHECK(bus.registers[0x4E] == 0x2482);
    CHECK(bus.registers[0x4B] == 0x0064);
    CHECK(bus.registers[0x4C] == 0x0E37);
    CHECK(bus.registers[0x59] == ((0x2A << 6) | 0x0C));
    fm.endTransmit();
    CHECK(bus.registers[0x4E] == 0x2002);
}

TEST_CASE("receive refuses frequencies the calibration does not cover")
{
    FakeBus bus;
    bus.registers[0x00] = 0x1846;
    Rda1846 chip(bus);
    FakeRf rf;
    Rda1846Transceiver fm(chip, rf, BoardPins, noSleep, TestTrims);
    REQUIRE(fm.start());
    const D878Uv2Calibration cal = calibration();
    testCalibration = &cal;
    CHECK(fm.receive(FmChannel{250'000'000, 0, false, {}, {}, false}, 1) != nullptr);
    CHECK_FALSE(fm.receiving());
    D878Uv2Calibration none;
    testCalibration = &none;
    CHECK(std::string(fm.receive(FmChannel{433'500'000, 0, false, {}, {}, false}, 1)) == "no calibrated values for this frequency");
}

TEST_CASE("a refused receive leaves the receiver idle, front ends off")
{
    FakeBus bus;
    bus.registers[0x00] = 0x1846;
    Rda1846 chip(bus);
    FakeRf rf;
    Rda1846Transceiver fm(chip, rf, BoardPins, noSleep, TestTrims);
    REQUIRE(fm.start());
    const D878Uv2Calibration cal = calibration();
    testCalibration = &cal;
    REQUIRE(fm.receive(FmChannel{433'500'000, 0, false, {}, {}, false}, 1) == nullptr);
    REQUIRE(gpioField(bus.registers[0x1F], 0) == 3); // UHF front end on

    // Nothing of the channel before goes on being received.
    CHECK(fm.receive(FmChannel{250'000'000, 0, false, {}, {}, false}, 1) != nullptr);
    CHECK_FALSE(fm.receiving());
    CHECK_FALSE(fm.receiverAsleep());
    CHECK(gpioField(bus.registers[0x1F], 0) == 2); // UHF front end off
    CHECK(gpioField(bus.registers[0x1F], 4) == 2); // VHF front end off
    CHECK(rf.power == 0);
    CHECK_FALSE(rf.amplifier);

    // The lock check does not tune back to it either.
    bus.events.clear();
    fm.keepLocked();
    CHECK(bus.events.empty());
    CHECK_FALSE(fm.receiving());
}

TEST_CASE("status reads the carrier flag and RSSI")
{
    FakeBus bus;
    Rda1846 chip(bus);
    FakeRf rf;
    Rda1846Transceiver fm(chip, rf, BoardPins, noSleep, TestTrims);
    bus.registers[0x21] = 0x000F; // poor quality
    bus.registers[0x1C] = 0x0001;
    bus.registers[0x1B] = 0x3042;
    CHECK(fm.status().carrier);
    CHECK(fm.status().rssiDbm == -89);
    bus.registers[0x1C] = 0x0004;
    CHECK_FALSE(fm.status().carrier);
    // A clean strong signal counts without the flag: below 6 on narrow.
    bus.registers[0x21] = 0x0005;
    CHECK(fm.status().carrier);
    bus.registers[0x21] = 0x0006;
    CHECK_FALSE(fm.status().carrier);
}

namespace {

std::size_t indexOf(const std::vector<std::string> &v, const std::string &s)
{
    for (std::size_t i = 0; i < v.size(); ++i) {
        if (v[i] == s) {
            return i;
        }
    }
    return v.size();
}

} // namespace

namespace {

// The chip's own values, plus the transmit drive the board sets.
constexpr Rda1846::WidthSetting TransmitDrive[] = {{0x0A, 0x3BA0, 0x3BA0, 0x3BA0}};
const Rda1846::Tuning &transmitTuning()
{
    static const Rda1846::Tuning tuning = [] {
        Rda1846::Tuning t = Rda1846::makerTuning();
        t.transmit = TransmitDrive;
        return t;
    }();
    return tuning;
}

} // namespace

TEST_CASE("transmit: band switches and transceiver first, power amplifier last")
{
    using dmm::services::PowerLevel;
    FakeBus bus;
    bus.registers[0x00] = 0x1846;
    Rda1846 chip(bus);
    FakeRf rf;
    rf.events = &bus.events;
    Rda1846Transceiver fm(chip, rf, BoardPins, noSleep, TestTrims, transmitTuning);
    REQUIRE(fm.start());
    const D878Uv2Calibration cal = calibration();
    testCalibration = &cal;
    REQUIRE(fm.receive(FmChannel{433'500'000, 433'500'000, false, {}, {}, false}, 1) == nullptr);
    bus.events.clear();

    FmChannel channel{433'500'000, 438'500'000, false, {}, {}, false};
    channel.transmitTone = Tone{Tone::Kind::Ctcss, 1148, false};
    REQUIRE(fm.transmit(channel, PowerLevel::Low) == nullptr);
    CHECK(fm.transmitting());
    CHECK(fm.transmitPower() == 40 * 16);
    CHECK(rf.power == 40 * 16);
    CHECK(rf.amplifier);
    CHECK(rf.path);
    const std::uint16_t gpio = bus.registers[0x1F];
    CHECK(gpioField(gpio, 0) == 2); // receive front ends off
    CHECK(gpioField(gpio, 4) == 2);
    CHECK(gpioField(gpio, 5) == 3); // UHF transmit path
    CHECK(gpioField(gpio, 7) == 2);
    CHECK(gpioField(gpio, 3) == 2); // microphone live
    CHECK(bus.registers[0x29] == (Rda1846::frequencyWord(438'500'000) >> 16));
    CHECK(bus.registers[0x0A] == 0x3BA0);
    CHECK(bus.registers[0x59] == ((0x2A << 6) | 0x12));
    CHECK(bus.registers[0x4A] == 11'480);
    CHECK(bus.registers[0x4E] == 0x2602);
    // The transceiver transmits before the amplifier is enabled, and the
    // amplifier is enabled before any power is applied; the power rises in
    // three steps.
    const auto &e = bus.events;
    const std::size_t txOn = indexOf(e, "r48=" + std::to_string(0x4046));
    const std::size_t paOn = indexOf(e, "pa on");
    const std::size_t third = indexOf(e, "power " + std::to_string(40 * 16 / 3));
    const std::size_t full = indexOf(e, "power " + std::to_string(40 * 16));
    REQUIRE(txOn < e.size());
    CHECK(indexOf(e, "path on") < txOn);
    CHECK(txOn < paOn);
    CHECK(paOn < third);
    CHECK(third < full);
    REQUIRE(full < e.size());

    bus.events.clear();
    fm.endTransmit();
    CHECK_FALSE(fm.transmitting());
    CHECK(fm.transmitPower() == 0);
    CHECK(rf.power == 0);
    CHECK_FALSE(rf.amplifier);
    CHECK_FALSE(rf.path);
    CHECK(gpioField(bus.registers[0x1F], 3) == 3); // microphone muted
    CHECK(gpioField(bus.registers[0x1F], 5) == 2);
    CHECK(bus.registers[0x4E] == 0x2002);
    // The amplifier goes off before the transceiver stops transmitting.
    CHECK(indexOf(bus.events, "pa off") < indexOf(bus.events, "r48=" + std::to_string(0x4006)));
}

TEST_CASE("transmit picks the mid-VHF filter and refuses what the calibration does not cover")
{
    using dmm::services::PowerLevel;
    FakeBus bus;
    bus.registers[0x00] = 0x1846;
    Rda1846 chip(bus);
    FakeRf rf;
    Rda1846Transceiver fm(chip, rf, BoardPins, noSleep, TestTrims);
    REQUIRE(fm.start());
    const D878Uv2Calibration cal = calibration();
    testCalibration = &cal;

    REQUIRE(fm.transmit(FmChannel{170'000'000, 170'000'000, true, {}, {}, false}, PowerLevel::Low) == nullptr);
    CHECK(gpioField(bus.registers[0x1F], 7) == 3);
    CHECK(gpioField(bus.registers[0x1F], 5) == 2);
    CHECK(bus.registers[0x4E] == 0x2002);
    CHECK(bus.registers[0x59] == (0x2A << 6)); // no tone deviation without a tone
    fm.endTransmit();
    CHECK(gpioField(bus.registers[0x1F], 7) == 2);

    CHECK(fm.transmit(FmChannel{145'000'000, 250'000'000, false, {}, {}, false}, PowerLevel::Low) != nullptr);
    CHECK_FALSE(fm.transmitting());
    CHECK_FALSE(rf.amplifier);
    CHECK(rf.power == 0);
    D878Uv2Calibration none;
    testCalibration = &none;
    CHECK(fm.transmit(FmChannel{433'500'000, 433'500'000, false, {}, {}, false}, PowerLevel::Low) != nullptr);
    CHECK_FALSE(rf.amplifier);
}

TEST_CASE("the chip's console commands read and write registers")
{
    FakeBus bus;
    Rda1846 chip(bus);
    FakeRf rf;
    Rda1846Transceiver fm(chip, rf, BoardPins, noSleep, TestTrims);
    bus.registers[0x1F] = 0x1234;
    CHECK(fm.debugCommand("1f"));
    CHECK(fm.debugCommand("30 4006"));
    CHECK(bus.registers[0x30] == 0x4006);
    CHECK_FALSE(fm.debugCommand("80"));       // no such register
    CHECK_FALSE(fm.debugCommand("30 10000")); // too wide
    CHECK_FALSE(fm.debugCommand("30 1 2"));   // one value only
    CHECK_FALSE(fm.debugCommand("hello"));
    const auto before = rf.tune;
    CHECK(fm.debugCommand("sweep")); // refused while idle, but known
    CHECK(rf.tune == before);
}

TEST_CASE("a digital channel receives without listening for a tone")
{
    FakeBus bus;
    bus.registers[0x00] = 0x1846;
    Rda1846 chip(bus);
    FakeRf rf;
    Rda1846Transceiver fm(chip, rf, BoardPins, noSleep, TestTrims);
    REQUIRE(fm.start());
    const D878Uv2Calibration cal = calibration();
    testCalibration = &cal;
    FmChannel channel{433'450'000, 433'450'000, false, Tone{Tone::Kind::Ctcss, 885, false}, {}, true};
    REQUIRE(fm.receive(channel, 1) == nullptr);
    CHECK(fm.receiving());
    CHECK((bus.registers[0x3A] & 0x1F) == 0); // no tone detector
    CHECK(bus.registers[0x30] == 0x4026);     // receiving, 12.5 kHz
}

TEST_CASE("digital transmit leaves the amplifier to the slot keying and stops it")
{
    using dmm::services::PowerLevel;
    FakeBus bus;
    bus.registers[0x00] = 0x1846;
    Rda1846 chip(bus);
    FakeRf rf;
    Rda1846Transceiver fm(chip, rf, BoardPins, noSleep, TestTrims);
    REQUIRE(fm.start());
    const D878Uv2Calibration cal = calibration();
    testCalibration = &cal;
    std::vector<std::string> events;
    rf.events = &events;
    FmChannel channel{433'450'000, 433'450'000, false, {}, {}, true};
    REQUIRE(fm.transmit(channel, PowerLevel::Low) == nullptr);
    CHECK(fm.transmitting());
    CHECK(rf.slotPower == 40 * 16);
    CHECK_FALSE(rf.slotShaped); // Low: switched
    CHECK(std::find(events.begin(), events.end(), "pa on") == events.end());
    CHECK(std::find(events.begin(), events.end(), "path on") == events.end());
    CHECK(gpioField(bus.registers[0x1F], 3) == 2); // microphone input open
    CHECK(bus.registers[0x59] == 0);               // but no deviation of its own: no analog FM on DMR
    fm.endTransmit();
    CHECK(rf.slotPower == 0);
    CHECK_FALSE(rf.amplifier);
}

TEST_CASE("a continuous digital transmission keys the amplifier at once")
{
    using dmm::services::PowerLevel;
    FakeBus bus;
    bus.registers[0x00] = 0x1846;
    Rda1846 chip(bus);
    FakeRf rf;
    Rda1846Transceiver fm(chip, rf, BoardPins, noSleep, TestTrims);
    REQUIRE(fm.start());
    const D878Uv2Calibration cal = calibration();
    testCalibration = &cal;
    std::vector<std::string> events;
    rf.events = &events;
    FmChannel channel{433'450'000, 433'450'000, false, {}, {}, true};
    channel.continuous = true;
    REQUIRE(fm.transmit(channel, PowerLevel::Low) == nullptr);
    CHECK(rf.slotPower == 0);
    CHECK(rf.amplifier);
    CHECK(std::find(events.begin(), events.end(), "path on") != events.end());
    fm.endTransmit();
    CHECK_FALSE(rf.amplifier);
}

TEST_CASE("digital transmit at High shapes the slot keying")
{
    using dmm::services::PowerLevel;
    FakeBus bus;
    bus.registers[0x00] = 0x1846;
    Rda1846 chip(bus);
    FakeRf rf;
    Rda1846Transceiver fm(chip, rf, BoardPins, noSleep, TestTrims);
    REQUIRE(fm.start());
    const D878Uv2Calibration cal = calibration();
    testCalibration = &cal;
    FmChannel channel{433'450'000, 433'450'000, false, {}, {}, true};
    REQUIRE(fm.transmit(channel, PowerLevel::High) == nullptr);
    CHECK(rf.slotShaped);
    fm.endTransmit();
    CHECK(rf.slotPower == 0);
}

TEST_CASE("switching off ends a transmission and leaves the receiver and every front end off")
{
    using dmm::services::PowerLevel;
    FakeBus bus;
    bus.registers[0x00] = 0x1846;
    Rda1846 chip(bus);
    FakeRf rf;
    Rda1846Transceiver fm(chip, rf, BoardPins, noSleep, TestTrims);
    REQUIRE(fm.start());
    const D878Uv2Calibration cal = calibration();
    testCalibration = &cal;
    fm.setGpsPower(true);

    // From receive: the front end in use goes off with the receiver.
    REQUIRE(fm.receive(FmChannel{145'500'000, 0, true, {}, {}, false}, 1) == nullptr);
    REQUIRE(gpioField(bus.registers[0x1F], 4) == 3);
    fm.switchOff();
    CHECK_FALSE(fm.receiving());
    CHECK_FALSE(fm.transmitting());
    CHECK(bus.registers[0x30] == 0x7006);
    CHECK(gpioField(bus.registers[0x1F], 0) == 2);
    CHECK(gpioField(bus.registers[0x1F], 4) == 2);

    // From transmit: amplifier, power and transmit path off, the
    // microphone muted, no band switch left on.
    REQUIRE(fm.receive(FmChannel{433'500'000, 0, false, {}, {}, false}, 1) == nullptr);
    REQUIRE(fm.transmit(FmChannel{433'500'000, 433'500'000, false, {}, {}, false}, PowerLevel::Low) == nullptr);
    REQUIRE(rf.amplifier);
    fm.switchOff();
    CHECK_FALSE(fm.transmitting());
    CHECK_FALSE(fm.receiving());
    CHECK_FALSE(rf.amplifier);
    CHECK_FALSE(rf.path);
    CHECK(rf.power == 0);
    CHECK(fm.transmitPower() == 0);
    const std::uint16_t gpio = bus.registers[0x1F];
    CHECK(gpioField(gpio, 3) == 3); // microphone muted
    for (unsigned pin : {0u, 4u, 5u, 7u}) {
        CHECK(gpioField(gpio, pin) == 2); // front ends and transmit switches low
    }
    CHECK(gpioField(gpio, 2) == 3); // the GPS supply is left as it was
    CHECK(bus.registers[0x30] == 0x4006);
}
