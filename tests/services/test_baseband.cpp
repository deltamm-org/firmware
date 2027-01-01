// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Tommi Tauriainen

#include "../drivers/fake_sct3258.h"
#include "dmm/drivers/baseband/tlv320aic3204.h"
#include "dmm/services/sct3258_baseband.h"

#include <doctest/doctest.h>

#include <cmath>
#include <complex>

#include <cstring>
#include <optional>
#include <string>
#include <vector>

using dmm::drivers::baseband::Sct3258;
using dmm::services::Sct3258Baseband;
using dmm::services::VolumeRange;
using dmm::services::VolumeRanges;

namespace {

void noDelay(unsigned) {}

class FakeBoard final : public dmm::services::BasebandBoard
{
public:
    int powerUps = 0;

    void powerUpAndReset() override { ++powerUps; }
};

const std::vector<std::uint8_t> Blob(2048, 0x22);

using CodecWrite = Sct3258Baseband::CodecWrite;
constexpr CodecWrite Receive[] = {{1, 52, 0x00}};
constexpr CodecWrite Transmit[] = {{0, 65, 0x00}, {1, 59, 32}, {0, 86, 0xA0}, {0, 88, 32}, {1, 52, 0x80}};

// All-round: steps 1 and 2 share the lowest driver gain, the converter tells
// them apart. Every other range: the converter 12 dB down.
constexpr std::array<Sct3258Baseband::Audio::SpeakerSteps, VolumeRanges> speakerRanges()
{
    std::array<Sct3258Baseband::Audio::SpeakerSteps, VolumeRanges> ranges{};
    for (std::size_t r = 0; r < ranges.size(); ++r) {
        for (std::size_t i = 0; i < ranges[r].size(); ++i) {
            const auto step = static_cast<std::uint8_t>(i + 1);
            ranges[r][i] = {step, static_cast<std::uint8_t>(r != 0 ? 0xE8 : i == 0 ? 0xF0
                                                                                   : 0)};
        }
    }
    return ranges;
}

constexpr Sct3258Baseband::Audio TestAudio{
    .codec = Sct3258::CodecTlv320aic3204,
    .receive = Receive,
    .transmit = Transmit,
    .speakerDriver = {1, 0x10},
    .speakerMuted = 0x40,
    .speakerConverter = {0, 65},
    .speakerRanges = speakerRanges(),
    .trims = {{{1, 0x12}, {1, 0x13}, {1, 0x3C}}},
    .digitalSquelch = {},
    .analogSquelch = {},
    .demodulatorInverted = false,
};

std::optional<Sct3258Baseband::Trims> testTrims()
{
    return Sct3258Baseband::Trims{{0x46, 0x50, 0x05, 0x78, 0x09, 0xC4, 0x05, 0xDC, 0x01, 0x0E}, {4, 8, 12}};
}

// Trims that appear once the calibration has been read.
bool calibrationRead = false;
std::optional<Sct3258Baseband::Trims> laterTrims()
{
    return calibrationRead ? testTrims() : std::nullopt;
}

} // namespace

TEST_CASE("start boots the chip, reads its versions, picks the codec and leaves it in analog mode")
{
    FakeSct3258 chip;
    FakeBoard board;
    Sct3258 sct(chip, noDelay);
    Sct3258Baseband baseband(sct, board, Blob, TestAudio, testTrims);

    REQUIRE(baseband.start());
    CHECK(board.powerUps == 1);
    CHECK(chip.bootBytes == 2048);
    const auto info = baseband.info();
    CHECK(info.running);
    CHECK(info.problem == nullptr);
    CHECK(std::strcmp(info.product, "CT3258F") == 0);
    CHECK(std::strcmp(info.software, "V2.01.07") == 0);

    REQUIRE(chip.packets.size() == 11);
    CHECK(chip.packets[3] == std::vector<std::uint8_t>{0x00, 0x2D, 0x01});
    CHECK(chip.packets[4] == std::vector<std::uint8_t>{0x00, 0x10, 0x04});
    CHECK(chip.packets[5] == std::vector<std::uint8_t>{0x00, 0x10, 0x10});
    CHECK(chip.packets[6] == std::vector<std::uint8_t>{0x40, 0x00, 0x01, 52, 0x00, 0x00, 0x00}); // mic off
    CHECK(chip.packets[7] == std::vector<std::uint8_t>{0x40, 0x00, 0x00, 65, 0xF0, 0x00, 0x00}); // the lowest step's converter level
    // The calibrated codec trims.
    CHECK(chip.packets[8] == std::vector<std::uint8_t>{0x40, 0x00, 0x01, 0x12, 0x04, 0x00, 0x00});
    CHECK(chip.packets[10] == std::vector<std::uint8_t>{0x40, 0x00, 0x01, 0x3C, 0x0C, 0x00, 0x00});
}

TEST_CASE("without a boot program or an answer the baseband reports why and stays off")
{
    {
        FakeSct3258 chip;
        FakeBoard board;
        Sct3258 sct(chip, noDelay);
        Sct3258Baseband baseband(sct, board, {}, TestAudio, testTrims);
        CHECK_FALSE(baseband.start());
        CHECK(board.powerUps == 0);
        CHECK(baseband.info().problem != nullptr);
        CHECK_FALSE(baseband.running());
        CHECK_FALSE(baseband.setSpeakerVolume(5, VolumeRange::AllRound));
        CHECK_FALSE(baseband.playTone(1000, 100, 50));
    }
    {
        FakeSct3258 chip;
        chip.answerBoot = false;
        FakeBoard board;
        Sct3258 sct(chip, noDelay);
        Sct3258Baseband baseband(sct, board, Blob, TestAudio, testTrims);
        CHECK_FALSE(baseband.start());
        CHECK(board.powerUps == 1);
        CHECK_FALSE(baseband.info().running);
        CHECK_FALSE(baseband.running());
        CHECK(chip.packets.empty());
    }
}

TEST_CASE("a volume step sets the driver gain and the converter from its range")
{
    using Packets = std::vector<std::vector<std::uint8_t>>;
    const auto driver = [](std::uint8_t v) { return std::vector<std::uint8_t>{0x40, 0x00, 0x01, 0x10, v, 0x00, 0x00}; };
    const auto converter = [](std::uint8_t v) { return std::vector<std::uint8_t>{0x40, 0x00, 0x00, 65, v, 0x00, 0x00}; };
    FakeSct3258 chip;
    FakeBoard board;
    Sct3258 sct(chip, noDelay);
    Sct3258Baseband baseband(sct, board, Blob, TestAudio, testTrims);
    REQUIRE(baseband.start());
    const auto set = [&](int step, VolumeRange range) {
        chip.packets.clear();
        CHECK(baseband.setSpeakerVolume(step, range));
        return chip.packets;
    };
    // The converter goes out only when it changes.
    CHECK(set(0, VolumeRange::AllRound) == Packets{driver(0x40)});
    CHECK(set(1, VolumeRange::AllRound) == Packets{driver(1)});
    CHECK(set(2, VolumeRange::AllRound) == Packets{converter(0), driver(2)});
    CHECK(set(15, VolumeRange::AllRound) == Packets{driver(15)});
    CHECK(set(99, VolumeRange::AllRound) == Packets{driver(15)});
    CHECK(set(15, VolumeRange::Indoor) == Packets{converter(0xE8), driver(15)});

    // Muted, the driver stays silent through volume steps, and gets the
    // last one's gain back; a repeated order sends nothing.
    const auto mute = [&](bool muted) {
        chip.packets.clear();
        CHECK(baseband.muteSpeaker(muted));
        return chip.packets;
    };
    CHECK(mute(false).empty());
    CHECK(mute(true) == Packets{driver(0x40)});
    CHECK(mute(true).empty());
    CHECK(set(4, VolumeRange::Indoor) == Packets{driver(0x40)});
    CHECK(mute(false) == Packets{driver(4)});
    CHECK(set(0, VolumeRange::Indoor) == Packets{driver(0x40)});
    CHECK(mute(true) == Packets{driver(0x40)});
    CHECK(mute(false) == Packets{driver(0x40)});
    CHECK(set(15, VolumeRange::Indoor) == Packets{driver(15)});

    // While the microphone is connected the converter keeps the transmit
    // level; the volume's comes back after it.
    REQUIRE(baseband.setMicrophone(true));
    CHECK(set(3, VolumeRange::AllRound) == Packets{driver(3)});
    chip.packets.clear();
    REQUIRE(baseband.setMicrophone(false));
    CHECK(chip.packets.back() == converter(0));
}

TEST_CASE("volume, tone, codec writes and audio pins after start")
{
    FakeSct3258 chip;
    FakeBoard board;
    Sct3258 sct(chip, noDelay);
    Sct3258Baseband baseband(sct, board, Blob, TestAudio, testTrims);
    REQUIRE(baseband.start());
    chip.packets.clear();

    CHECK(baseband.setSpeakerVolume(1, VolumeRange::AllRound));
    CHECK(baseband.playTone(1000, 300, 50));
    CHECK(baseband.codecWrite(1, 0x12, 0x04));
    REQUIRE(chip.packets.size() == 3);
    CHECK(chip.packets[0] == std::vector<std::uint8_t>{0x40, 0x00, 0x01, 0x10, 0x01, 0x00, 0x00});
    CHECK(chip.packets[1] == std::vector<std::uint8_t>{0x00, 0x1F, 0x01, 0x03, 0xE8, 0, 0, 0, 0, 0, 0, 0x20, 0, 0, 0, 0x01, 0x2C, 0, 1});
    CHECK(chip.packets[2] == std::vector<std::uint8_t>{0x40, 0x00, 0x01, 0x12, 0x04, 0x00, 0x00});
}

TEST_CASE("analog mode, work mode and carrier packets")
{
    FakeSct3258 chip;
    FakeBoard board;
    Sct3258 sct(chip, noDelay);
    Sct3258Baseband baseband(sct, board, Blob, TestAudio, testTrims);
    CHECK_FALSE(baseband.setAnalog(false)); // not started
    REQUIRE(baseband.start());
    chip.packets.clear();

    CHECK(baseband.setAnalog(true));
    CHECK(baseband.setWorkMode(dmm::services::BasebandWorkMode::Receive));
    CHECK(baseband.setCarrier(true));
    // The codec trims went in at start.
    REQUIRE(chip.packets.size() == 4);
    CHECK(chip.packets[0] == std::vector<std::uint8_t>{0x00, 0x1A, 0x80});
    CHECK(chip.packets[1] ==
        std::vector<std::uint8_t>{0x00, 0x3C, 0xC2, 0x46, 0x50, 0x05, 0x78, 0x09, 0xC4, 0x05, 0xDC, 0x01, 0x0E});
    CHECK(chip.packets[2] == std::vector<std::uint8_t>{0x00, 0x18, 0x01, 0x00, 0x00});
    CHECK(chip.packets[3] == std::vector<std::uint8_t>{0x00, 0x19, 0x01});
    chip.packets.clear();
    CHECK(baseband.setAnalog(false));
    CHECK(chip.packets.size() == 2);
}

TEST_CASE("analog mode needs the calibrated values")
{
    FakeSct3258 chip;
    FakeBoard board;
    Sct3258 sct(chip, noDelay);
    Sct3258Baseband baseband(sct, board, Blob, TestAudio, [] { return std::optional<Sct3258Baseband::Trims>{}; });
    REQUIRE(baseband.start());
    chip.packets.clear();
    CHECK_FALSE(baseband.setAnalog(true));
    CHECK(chip.packets.empty());
}

TEST_CASE("codec trims read after start go in with the first analog set-up, once")
{
    FakeSct3258 chip;
    FakeBoard board;
    Sct3258 sct(chip, noDelay);
    calibrationRead = false;
    Sct3258Baseband baseband(sct, board, Blob, TestAudio, laterTrims);
    REQUIRE(baseband.start());
    CHECK(chip.packets.size() == 8);
    chip.packets.clear();

    calibrationRead = true;
    CHECK(baseband.setAnalog(false));
    REQUIRE(chip.packets.size() == 5);
    CHECK(chip.packets[0] == std::vector<std::uint8_t>{0x40, 0x00, 0x01, 0x12, 0x04, 0x00, 0x00});
    chip.packets.clear();
    CHECK(baseband.setAnalog(false));
    CHECK(chip.packets.size() == 2);
}

TEST_CASE("microphone path")
{
    FakeSct3258 chip;
    FakeBoard board;
    Sct3258 sct(chip, noDelay);
    Sct3258Baseband baseband(sct, board, Blob, TestAudio, testTrims);
    CHECK_FALSE(baseband.setMicrophone(true)); // not started
    REQUIRE(baseband.start());
    chip.packets.clear();

    CHECK(baseband.setMicrophone(true));
    REQUIRE(chip.packets.size() == 5);
    // The microphone is connected last, after its gain is set.
    CHECK(chip.packets[4] == std::vector<std::uint8_t>{0x40, 0x00, 0x01, 0x34, 0x80, 0x00, 0x00});
    chip.packets.clear();
    CHECK(baseband.setMicrophone(false));
    REQUIRE(chip.packets.size() == 2);
    CHECK(chip.packets[0] == std::vector<std::uint8_t>{0x40, 0x00, 0x01, 0x34, 0x00, 0x00, 0x00});
}

TEST_CASE("the chip's console commands write codec registers and send raw packets")
{
    FakeSct3258 chip;
    FakeBoard board;
    Sct3258 sct(chip, noDelay);
    Sct3258Baseband baseband(sct, board, Blob, TestAudio, testTrims);
    REQUIRE(baseband.start());
    chip.packets.clear();

    CHECK(baseband.debugCommand("codec 1 12 4"));
    REQUIRE(chip.packets.size() == 1);
    CHECK(chip.packets[0] == std::vector<std::uint8_t>{0x40, 0x00, 0x01, 0x12, 0x04, 0x00, 0x00});
    CHECK(baseband.debugCommand("packet 20 30"));
    REQUIRE(chip.packets.size() == 2);
    CHECK(chip.packets[1] == std::vector<std::uint8_t>{0x20, 0x30});
    CHECK_FALSE(baseband.debugCommand("codec 1 80 4")); // register out of range
    CHECK_FALSE(baseband.debugCommand("codec 1 12"));
    CHECK_FALSE(baseband.debugCommand("packet"));
    CHECK_FALSE(baseband.debugCommand("restart"));
}

TEST_CASE("digital receive: the old reception ends, then vocoder, layer 2, call options once, colour code, receive, slot")
{
    FakeSct3258 chip;
    FakeBoard board;
    Sct3258 sct(chip, noDelay);
    Sct3258Baseband baseband(sct, board, Blob, TestAudio, testTrims);
    REQUIRE(baseband.start());
    chip.packets.clear();

    const std::vector<std::uint8_t> carrierOff{0x00, 0x19, 0x00};
    const std::vector<std::uint8_t> idle{0x00, 0x18, 0x00, 0x00, 0x00};
    const std::vector<std::uint8_t> receive{0x00, 0x18, 0x01, 0x00, 0x00};
    const std::vector<std::uint8_t> carrier{0x00, 0x19, 0x01};
    dmm::services::dmr::ChannelSettings settings;
    settings.colourCode = 7;
    settings.slot = 2;
    REQUIRE(baseband.setDigital(settings, 433'450'000, 433'450'000, true));
    REQUIRE(chip.packets.size() == 11);
    // The packet manual's order. Without a calibration source, no DC offset
    // or demodulator gain.
    CHECK(chip.packets[0] == carrierOff);
    CHECK(chip.packets[1] == idle);
    CHECK(chip.packets[2] == std::vector<std::uint8_t>{0x00, 0x10, 0x0C});
    CHECK(chip.packets[3] == std::vector<std::uint8_t>{0x00, 0x1A, 0x02});
    CHECK(chip.packets[4] == std::vector<std::uint8_t>{0x00, 0x1D, 0xFF});
    CHECK(chip.packets[5] == std::vector<std::uint8_t>{0x00, 0x2F, 0x01});
    CHECK(chip.packets[6] == std::vector<std::uint8_t>{0x08, 0x79, 0x41, 0x40, 0x43, 0x4D, 0x08});
    CHECK(chip.packets[7] == std::vector<std::uint8_t>{0x08, 0x77, 0x07});
    CHECK(chip.packets[8] == receive);
    CHECK(chip.packets[9] == std::vector<std::uint8_t>{0x08, 0x6F, 0x02}); // the channel's slot alone
    CHECK(chip.packets[10] == carrier);

    // Direct: both slots.
    chip.packets.clear();
    REQUIRE(baseband.setDigital(settings, 433'450'000, 433'450'000, false));
    REQUIRE(chip.packets.size() == 5);
    CHECK(chip.packets[0] == carrierOff);
    CHECK(chip.packets[1] == idle);
    CHECK(chip.packets[2] == receive);
    CHECK(chip.packets[3] == std::vector<std::uint8_t>{0x08, 0x6F, 0x03});
    CHECK(chip.packets[4] == carrier);

    // A retune with nothing changed: the reception ends and starts again.
    chip.packets.clear();
    REQUIRE(baseband.setDigital(settings, 433'450'000, 433'450'000, false));
    REQUIRE(chip.packets.size() == 5);
    // Another colour code: it goes too, before receive mode.
    chip.packets.clear();
    settings.colourCode = 3;
    REQUIRE(baseband.setDigital(settings, 433'450'000, 433'450'000, false));
    REQUIRE(chip.packets.size() == 6);
    CHECK(chip.packets[2] == std::vector<std::uint8_t>{0x08, 0x77, 0x03});
    // After anything else told to the chip, all of it again.
    REQUIRE(baseband.setCarrier(true));
    chip.packets.clear();
    REQUIRE(baseband.setDigital(settings, 433'450'000, 433'450'000, false));
    CHECK(chip.packets.size() == 7); // carrier off, idle, layer 2, colour code, receive mode, slot, carrier

    // Back to FM: the analog vocoder first.
    chip.packets.clear();
    REQUIRE(baseband.setAnalog(false));
    CHECK(chip.packets[0] == std::vector<std::uint8_t>{0x00, 0x10, 0x10});
}

TEST_CASE("a slot's sync search restarts only on a digital reception")
{
    FakeSct3258 chip;
    FakeBoard board;
    Sct3258 sct(chip, noDelay);
    Sct3258Baseband baseband(sct, board, Blob, TestAudio, testTrims);
    REQUIRE(baseband.start());
    CHECK_FALSE(baseband.searchSlot(1));

    dmm::services::dmr::ChannelSettings settings;
    settings.slot = 1;
    REQUIRE(baseband.setDigital(settings, 433'450'000, 433'450'000, true));
    chip.packets.clear();
    REQUIRE(baseband.searchSlot(1));
    REQUIRE(baseband.searchSlot(2));
    REQUIRE(chip.packets.size() == 2);
    CHECK(chip.packets[0] == std::vector<std::uint8_t>{0x00, 0x19, 0x11});
    CHECK(chip.packets[1] == std::vector<std::uint8_t>{0x00, 0x19, 0x19});
    // The reception is unchanged: a retune with the same settings still
    // sends only the reception's restart.
    chip.packets.clear();
    REQUIRE(baseband.setDigital(settings, 433'450'000, 433'450'000, true));
    CHECK(chip.packets.size() == 5);

    REQUIRE(baseband.setCarrier(false));
    CHECK_FALSE(baseband.searchSlot(1));
}

TEST_CASE("stopping a reception waits for a slow carrier-off answer before idling")
{
    FakeSct3258 chip;
    FakeBoard board;
    auto wait = [&chip](unsigned us) { chip.wait(us); };
    Sct3258 sct(chip, wait);
    Sct3258Baseband baseband(sct, board, Blob, TestAudio, testTrims);
    REQUIRE(baseband.start());
    dmm::services::dmr::ChannelSettings settings;
    REQUIRE(baseband.setDigital(settings, 433'450'000, 433'450'000, false));

    // The chip answers "no carrier" after 30 ms, inside its 40 ms; idle
    // goes only once it has.
    chip.lateField = 0x19;
    chip.lateUs = 30'000;
    chip.packets.clear();
    CHECK(baseband.stopReceiving());
    REQUIRE(chip.packets.size() == 2);
    CHECK(chip.packets[0] == std::vector<std::uint8_t>{0x00, 0x19, 0x00});
    CHECK(chip.packets[1] == std::vector<std::uint8_t>{0x00, 0x18, 0x00, 0x00, 0x00});
    CHECK(baseband.info().refusedInRow == 0);

    // An answer marked as a far-end report after the event the command
    // brought is taken: no second try.
    chip.lateField = 0;
    REQUIRE(baseband.setDigital(settings, 433'450'000, 433'450'000, false));
    chip.reportsBeforeReply = {{0x30, {0x1B, 0x0D}}};
    chip.farEndAnswer = true;
    chip.packets.clear();
    CHECK(baseband.stopReceiving());
    REQUIRE(chip.packets.size() == 2);
    CHECK(chip.packets[0] == std::vector<std::uint8_t>{0x00, 0x19, 0x00});
    CHECK(chip.packets[1] == std::vector<std::uint8_t>{0x00, 0x18, 0x00, 0x00, 0x00});
    CHECK(baseband.info().refusedInRow == 0);

    // A first try left unanswered past its wait: the carrier off is asked
    // once more, taken, and idle follows; the first try's late answer is
    // dropped.
    chip.lateField = 0;
    REQUIRE(baseband.setDigital(settings, 433'450'000, 433'450'000, false));
    chip.lateField = 0x19;
    chip.lateUs = 700'000;
    chip.lateOnce = true;
    chip.packets.clear();
    CHECK(baseband.stopReceiving());
    REQUIRE(chip.packets.size() == 3);
    CHECK(chip.packets[0] == std::vector<std::uint8_t>{0x00, 0x19, 0x00});
    CHECK(chip.packets[1] == std::vector<std::uint8_t>{0x00, 0x19, 0x00});
    CHECK(chip.packets[2] == std::vector<std::uint8_t>{0x00, 0x18, 0x00, 0x00, 0x00});

    // An answer that never comes, in digital receive: the carrier off is
    // asked twice, idle is not sent and the stop fails.
    chip.lateField = 0;
    REQUIRE(baseband.setDigital(settings, 433'450'000, 433'450'000, false));
    chip.lateField = 0x19;
    chip.lateUs = 10'000'000;
    chip.packets.clear();
    CHECK_FALSE(baseband.stopReceiving());
    REQUIRE(chip.packets.size() == 2);
    CHECK(chip.packets[0] == std::vector<std::uint8_t>{0x00, 0x19, 0x00});
    CHECK(chip.packets[1] == std::vector<std::uint8_t>{0x00, 0x19, 0x00});
    CHECK(baseband.info().refusedInRow == 2);

    // The next digital reception is set up in full, as the chip's state is
    // not known; taken, it clears the refusal.
    chip.lateField = 0;
    chip.packets.clear();
    REQUIRE(baseband.setDigital(settings, 433'450'000, 433'450'000, false));
    CHECK(chip.packets.size() == 7); // carrier off, idle, layer 2, colour code, receive mode, slot, carrier
    CHECK(baseband.info().refusedInRow == 0);

    // Not running: nothing is sent.
    FakeSct3258 offChip;
    Sct3258 offSct(offChip, noDelay);
    Sct3258Baseband off(offSct, board, {}, TestAudio, testTrims);
    CHECK_FALSE(off.start());
    CHECK_FALSE(off.stopReceiving());
    CHECK(offChip.packets.empty());
}

TEST_CASE("a digital retune starts with no carrier heard: reports from before it are dropped")
{
    using Kind = dmm::services::dmr::Event::Kind;
    FakeSct3258 chip;
    FakeBoard board;
    Sct3258 sct(chip, noDelay);
    Sct3258Baseband baseband(sct, board, Blob, TestAudio, testTrims);
    REQUIRE(baseband.start());
    dmm::services::dmr::ChannelSettings settings;
    settings.slot = 1;
    REQUIRE(baseband.setDigital(settings, 433'450'000, 433'450'000, true));

    chip.queue(0x30, {0x1B, 0x0C});                  // carrier found, not read before the retune
    chip.reportsBeforeReply = {{0x30, {0x1B, 0x0C}}, // and again during it
        {0x30, {0x7F, 0xA9}}};                       // with the repeater's timing
    REQUIRE(baseband.setDigital(settings, 434'000'000, 434'000'000, true));
    dmm::services::dmr::Event e;
    CHECK_FALSE(baseband.nextEvent(e));

    // A carrier on the new frequency is reported.
    chip.queue(0x30, {0x1B, 0x0C});
    REQUIRE(baseband.nextEvent(e));
    CHECK(e.kind == Kind::CarrierFound);
    CHECK_FALSE(baseband.nextEvent(e));
}

TEST_CASE("after a sleep the digital reception listens again, its set-up kept")
{
    FakeSct3258 chip;
    FakeBoard board;
    Sct3258 sct(chip, noDelay);
    Sct3258Baseband baseband(sct, board, Blob, TestAudio, testTrims);
    REQUIRE(baseband.start());
    CHECK_FALSE(baseband.stopListening());
    CHECK_FALSE(baseband.listenAgain());

    dmm::services::dmr::ChannelSettings settings;
    settings.slot = 1;
    REQUIRE(baseband.setDigital(settings, 433'450'000, 433'450'000, true));
    chip.packets.clear();
    REQUIRE(baseband.stopListening());
    REQUIRE(chip.packets.size() == 1);
    CHECK(chip.packets[0] == std::vector<std::uint8_t>{0x00, 0x19, 0x00});
    chip.packets.clear();
    chip.reportsBeforeReply = {{0x30, {0x1B, 0x0C}}}; // a carrier from the sleep
    REQUIRE(baseband.listenAgain());
    REQUIRE(chip.packets.size() == 1);
    CHECK(chip.packets[0] == std::vector<std::uint8_t>{0x00, 0x19, 0x01});
    dmm::services::dmr::Event e;
    CHECK_FALSE(baseband.nextEvent(e));
    // Still set up: a retune with the same settings sends only the
    // reception's restart.
    chip.packets.clear();
    REQUIRE(baseband.setDigital(settings, 433'450'000, 433'450'000, true));
    CHECK(chip.packets.size() == 5);

    REQUIRE(baseband.setCarrier(false));
    CHECK_FALSE(baseband.stopListening());
    CHECK_FALSE(baseband.listenAgain());
}

TEST_CASE("a rested chip wakes on FM; a rested digital reception is set to receive before it listens again")
{
    FakeSct3258 chip;
    FakeBoard board;
    Sct3258 sct(chip, noDelay);
    Sct3258Baseband baseband(sct, board, Blob, TestAudio, testTrims);
    REQUIRE(baseband.start());

    // On FM the chip rests too, and wakes on its own order; nothing listens.
    chip.packets.clear();
    REQUIRE(baseband.rest(false));
    REQUIRE(baseband.wake());
    REQUIRE(chip.packets.size() == 2);
    CHECK(chip.packets[0] == std::vector<std::uint8_t>{0x00, 0x15, 0x14});
    CHECK(chip.packets[1] == std::vector<std::uint8_t>{0x00, 0x15, 0x00});
    CHECK_FALSE(baseband.listenAgain());
    chip.packets.clear();
    REQUIRE(baseband.wake()); // awake already: nothing sent
    CHECK(chip.packets.empty());

    dmm::services::dmr::ChannelSettings settings;
    settings.slot = 1;
    REQUIRE(baseband.setDigital(settings, 433'450'000, 433'450'000, true));
    REQUIRE(baseband.stopListening());
    chip.packets.clear();
    REQUIRE(baseband.rest(false));
    REQUIRE(baseband.listenAgain());
    REQUIRE(chip.packets.size() == 4);
    CHECK(chip.packets[0] == std::vector<std::uint8_t>{0x00, 0x15, 0x14});
    CHECK(chip.packets[1] == std::vector<std::uint8_t>{0x00, 0x15, 0x00});
    CHECK(chip.packets[2] == std::vector<std::uint8_t>{0x00, 0x18, 0x01, 0x00, 0x00});
    CHECK(chip.packets[3] == std::vector<std::uint8_t>{0x00, 0x19, 0x01});
    // With the audio path kept on, only the chip idles.
    chip.packets.clear();
    REQUIRE(baseband.rest(true));
    REQUIRE(baseband.listenAgain());
    REQUIRE(chip.packets.size() == 4);
    CHECK(chip.packets[0] == std::vector<std::uint8_t>{0x00, 0x15, 0x04});
    // Without a rest in between, only the carrier.
    chip.packets.clear();
    REQUIRE(baseband.listenAgain());
    CHECK(chip.packets.size() == 1);
}

TEST_CASE("the chip's reports become DMR events")
{
    using Kind = dmm::services::dmr::Event::Kind;
    using dmm::services::dmr::DataType;
    FakeSct3258 chip;
    FakeBoard board;
    Sct3258 sct(chip, noDelay);
    Sct3258Baseband baseband(sct, board, Blob, TestAudio, testTrims);
    REQUIRE(baseband.start());

    chip.queue(0x30, {0x7F, 0xA9}); // repeater timing, verified, inbound busy, next slot 1
    chip.queue(0x30, {0x1B, 0x05}); // voice sync: passed on as an undecoded report
    chip.queue(0x30, {0x77, 0x01, 0x43, 0x01, 0x09, 0x00, 0x00, 0x00, 0x00, 0x09, 0x89, 0x74, 0xCB, 0xB1});
    chip.queue(0x30, {0x77, 0x01, 0x43, 0x11, 0x09, 0x00, 0x00, 0x00, 0x00, 0x09, 0x89, 0x74, 0xCB, 0xB1});
    chip.queue(0x30, {0x77, 0x01, 0x43, 0x89, 0x01, 0x00}); // idle fill in slot 2
    chip.queue(0x30, {0x1B, 0x08});                         // timing lost, slot 1
    chip.queue(0x30, {0x1B, 0x11});                         // timing lost, slot 2
    chip.queue(0x20, {0x17, 0x0A});                         // all sent

    dmm::services::dmr::Event e;
    REQUIRE(baseband.nextEvent(e));
    CHECK(e.kind == Kind::SlotFound);
    CHECK(e.baseStation);
    CHECK(e.verified);
    CHECK_FALSE(e.inverted);
    CHECK(e.inboundBusy);
    CHECK(e.nextSlot == 1);

    REQUIRE(baseband.nextEvent(e));
    CHECK(e.kind == Kind::Other);
    CHECK(e.data[0] == 0x1B);

    REQUIRE(baseband.nextEvent(e));
    CHECK(e.kind == Kind::Burst);
    CHECK(e.colourCode == 1);
    CHECK_FALSE(e.voice);
    CHECK(e.type == DataType::VoiceLcHeader);
    CHECK(e.slot == 1);
    REQUIRE(e.length == 9);
    const auto lc = dmm::services::dmr::FullLc::decode(e.payload());
    REQUIRE(lc.has_value());
    CHECK(lc->destination == 2441);
    CHECK(lc->source == 7654321);

    REQUIRE(baseband.nextEvent(e));
    CHECK(e.kind == Kind::Burst);
    CHECK(e.voice);
    CHECK(e.slot == 1);

    REQUIRE(baseband.nextEvent(e));
    CHECK(e.kind == Kind::Burst);
    CHECK_FALSE(e.voice);
    CHECK(e.type == DataType::Idle);
    CHECK(e.slot == 2);

    REQUIRE(baseband.nextEvent(e));
    CHECK(e.kind == Kind::SyncLost);
    CHECK(e.slot == 1);
    REQUIRE(baseband.nextEvent(e));
    CHECK(e.kind == Kind::SyncLost);
    CHECK(e.slot == 2);
    REQUIRE(baseband.nextEvent(e));
    CHECK(e.kind == Kind::AllSent);
    CHECK_FALSE(baseband.nextEvent(e));
}

TEST_CASE("digital receive sends the calibrated DC offset and demodulator gain")
{
    FakeSct3258 chip;
    FakeBoard board;
    Sct3258 sct(chip, noDelay);
    Sct3258Baseband baseband(sct, board, Blob, TestAudio, testTrims,
        [](std::uint32_t hz) -> std::optional<Sct3258Baseband::DigitalTrims> {
            if (hz < 400'000'000) {
                return std::nullopt;
            }
            return Sct3258Baseband::DigitalTrims{{1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12}, {0x08, 0x00}, {0x08, 0x00},
                std::array<std::uint8_t, 2>{0x05, 0x40}, std::nullopt, std::nullopt};
        });
    REQUIRE(baseband.start());
    chip.packets.clear();
    dmm::services::dmr::ChannelSettings settings;
    settings.slot = 2;
    REQUIRE(baseband.setDigital(settings, 438'075'000, 438'075'000, true));
    REQUIRE(chip.packets.size() == 15);
    CHECK(chip.packets[3] == std::vector<std::uint8_t>{0x00, 0x39, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12});
    CHECK(chip.packets[4] == std::vector<std::uint8_t>{0x00, 0x1C, 0x08, 0x00});
    CHECK(chip.packets[5] == std::vector<std::uint8_t>{0x00, 0x69, 0x05, 0x40});
    CHECK(chip.packets[6] == std::vector<std::uint8_t>{0x00, 0x2C, 0x08, 0x00}); // modulator gain before any transmission
    CHECK(chip.packets[13] == std::vector<std::uint8_t>{0x08, 0x6F, 0x02});      // the channel's slot alone
    chip.packets.clear();
    REQUIRE(baseband.setDigital(settings, 145'000'000, 145'000'000, false));
    REQUIRE(chip.packets.size() == 5);                                     // no values for this band; the vocoder stays
    CHECK(chip.packets[3] == std::vector<std::uint8_t>{0x08, 0x6F, 0x03}); // direct: both slots
    // Back to the band with values: they go again, while the chip idles.
    chip.packets.clear();
    REQUIRE(baseband.setDigital(settings, 438'075'000, 438'075'000, false));
    CHECK(chip.packets[1] == std::vector<std::uint8_t>{0x00, 0x18, 0x00, 0x00, 0x00});
    CHECK(chip.packets[2] == std::vector<std::uint8_t>{0x00, 0x39, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12});
}

TEST_CASE("a DMR call: slot, microphone, transmit, header, voice; then the terminator")
{
    FakeSct3258 chip;
    FakeBoard board;
    Sct3258 sct(chip, noDelay);
    Sct3258Baseband baseband(sct, board, Blob, TestAudio, testTrims);
    REQUIRE(baseband.start());
    chip.packets.clear();
    dmm::services::dmr::ChannelSettings settings;
    settings.colourCode = 1;
    settings.slot = 1;
    using dmm::services::dmr::CallType;
    const auto lc = dmm::services::dmr::FullLc::voiceCall({CallType::Group, 244}, 1234567);
    REQUIRE(baseband.startDigitalCall(settings, lc, 145'637'500, false, dmm::services::PowerLevel::High));
    const std::vector<std::uint8_t> lcBytes = {0x00, 0x00, 0x00, 0x00, 0x00, 0xF4, 0x12, 0xD6, 0x87};
    auto frame = [&](std::uint8_t property) {
        std::vector<std::uint8_t> f = {0x08, 0x77, 0x01, 0x43, property, 0x09};
        f.insert(f.end(), lcBytes.begin(), lcBytes.end());
        return f;
    };
    REQUIRE(chip.packets.size() == 10);
    CHECK(chip.packets[0] == std::vector<std::uint8_t>{0x00, 0x19, 0x00});                       // carrier off first
    CHECK(chip.packets[1] == std::vector<std::uint8_t>{0x08, 0x6F, 0x80});                       // direct: the chip's own timing
    CHECK(chip.packets[6] == std::vector<std::uint8_t>{0x40, 0x00, 0x01, 52, 0x80, 0x00, 0x00}); // microphone in
    CHECK(chip.packets[7] == std::vector<std::uint8_t>{0x00, 0x18, 0x02, 0x00, 0x00});
    CHECK(chip.packets[8] == frame(0x01));
    CHECK(chip.packets[9] == frame(0x11));
    chip.packets.clear();
    REQUIRE(baseband.endDigitalCall(settings, lc));
    CHECK(chip.packets[0] == frame(0x02));
}

TEST_CASE("the repeater wake block")
{
    const auto b = dmm::services::dmr::repeaterWake(1234567);
    CHECK(b == std::array<std::uint8_t, 10>{0xB8, 0x00, 0x00, 0x00, 0xFF, 0xFF, 0xFF, 0x12, 0xD6, 0x87});
}

TEST_CASE("on a repeater's fresh timing a DMR call takes the channel's slot on it")
{
    FakeSct3258 chip;
    FakeBoard board;
    Sct3258 sct(chip, noDelay);
    Sct3258Baseband baseband(sct, board, Blob, TestAudio, testTrims);
    REQUIRE(baseband.start());
    dmm::services::dmr::ChannelSettings settings;
    settings.slot = 2;
    REQUIRE(baseband.setDigital(settings, 438'075'000, 438'075'000, true));
    chip.packets.clear();
    using dmm::services::dmr::CallType;
    REQUIRE(baseband.startDigitalCall(settings, dmm::services::dmr::FullLc::voiceCall({CallType::Group, 91}, 1234567), 430'475'000, true, dmm::services::PowerLevel::High));
    CHECK(chip.packets[1] == std::vector<std::uint8_t>{0x08, 0x6F, 0xC2});
}

TEST_CASE("the repeater wake-up goes on the chip's own timing")
{
    FakeSct3258 chip;
    FakeBoard board;
    Sct3258 sct(chip, noDelay);
    Sct3258Baseband baseband(sct, board, Blob, TestAudio, testTrims);
    REQUIRE(baseband.start());
    dmm::services::dmr::ChannelSettings settings;
    settings.slot = 2;
    chip.packets.clear();
    REQUIRE(baseband.wakeRepeater(settings, 1234567));
    REQUIRE(chip.packets.size() >= 3);
    CHECK(chip.packets[0] == std::vector<std::uint8_t>{0x00, 0x19, 0x00}); // carrier off
    CHECK(chip.packets[1] == std::vector<std::uint8_t>{0x08, 0x6F, 0x80}); // no slot: there is no timing yet
}

TEST_CASE("voice enhancement sends the board's bands as transmit equalizer filters")
{
    FakeSct3258 chip;
    FakeBoard board;
    Sct3258 sct(chip, noDelay);
    Sct3258Baseband::Audio audio = TestAudio;
    audio.transmitEqualizer = {{{1000.0F, 6.0F, 1.0F, 0.0F}, {}, {}}};
    Sct3258Baseband baseband(sct, board, Blob, audio, testTrims);
    REQUIRE(baseband.start());
    chip.packets.clear();
    REQUIRE(baseband.setVoiceEnhancement(true));
    REQUIRE(chip.packets.size() == 3);
    CHECK(chip.packets[0][1] == 0x70);
    CHECK(chip.packets[0][2] == 0x31); // transmit, on, filter 1
    CHECK(chip.packets[1][2] == 0x22); // unused bands stay off
    CHECK(chip.packets[2][2] == 0x23);
    // The filter's gain from its Q16.14 coefficients: +6 dB at 1 kHz,
    // about 0 dB far from it.
    const auto &p = chip.packets[0];
    auto coef = [&p](int k) { return static_cast<std::int16_t>(p[3 + 2 * k] << 8 | p[4 + 2 * k]) / 16384.0; };
    auto gainDb = [&](double hz) {
        const std::complex<double> z = std::polar(1.0, -2.0 * 3.141592653589793 * hz / 24000.0);
        const auto h = (coef(2) + coef(3) * z + coef(4) * z * z) / (1.0 + coef(0) * z + coef(1) * z * z);
        return 20.0 * std::log10(std::abs(h));
    };
    CHECK(gainDb(1000.0) == doctest::Approx(6.0).epsilon(0.02));
    CHECK(std::abs(gainDb(100.0)) < 0.5);
    chip.packets.clear();
    REQUIRE(baseband.setVoiceEnhancement(false));
    CHECK(chip.packets[0][2] == 0x21); // off again
}

TEST_CASE("the slot line leads by the calibrated time at High, 20 steps less at Low")
{
    using dmm::services::PowerLevel;
    FakeSct3258 chip;
    FakeBoard board;
    Sct3258 sct(chip, noDelay);
    Sct3258Baseband baseband(sct, board, Blob, TestAudio, testTrims,
        [](std::uint32_t) -> std::optional<Sct3258Baseband::DigitalTrims> {
            return Sct3258Baseband::DigitalTrims{{}, {0x08, 0x00}, {0x08, 0x00}, std::nullopt, std::nullopt,
                std::array<std::uint8_t, 8>{0x00, 0x6E, 1, 2, 3, 4, 5, 6}};
        });
    REQUIRE(baseband.start());
    dmm::services::dmr::ChannelSettings settings;
    using dmm::services::dmr::CallType;
    const auto lc = dmm::services::dmr::FullLc::voiceCall({CallType::Group, 91}, 1234567);
    auto offset = [&chip] {
        for (const auto &p : chip.packets) {
            if (p.size() > 2 && p[0] == 0x08 && p[1] == 0x7A) {
                return p;
            }
        }
        return std::vector<std::uint8_t>{};
    };
    chip.packets.clear();
    REQUIRE(baseband.startDigitalCall(settings, lc, 430'475'000, false, PowerLevel::High));
    CHECK(offset() == std::vector<std::uint8_t>{0x08, 0x7A, 0x00, 0x6E, 1, 2, 3, 4, 5, 6});
    chip.packets.clear();
    REQUIRE(baseband.startDigitalCall(settings, lc, 430'475'000, false, PowerLevel::Low));
    CHECK(offset() == std::vector<std::uint8_t>{0x08, 0x7A, 0x00, 0x82, 1, 2, 3, 4, 5, 6});
}

TEST_CASE("switching off idles the chip, then puts it and the codec into low power; commands are refused after")
{
    FakeSct3258 chip;
    FakeBoard board;
    Sct3258 sct(chip, noDelay);
    Sct3258Baseband baseband(sct, board, Blob, TestAudio, testTrims);
    CHECK_FALSE(baseband.switchOff()); // not started
    CHECK_FALSE(baseband.running());
    REQUIRE(baseband.start());
    CHECK(baseband.running());
    chip.packets.clear();

    CHECK(baseband.switchOff());
    REQUIRE(chip.packets.size() == 3);
    CHECK(chip.packets[0] == std::vector<std::uint8_t>{0x00, 0x19, 0x00});             // carrier off
    CHECK(chip.packets[1] == std::vector<std::uint8_t>{0x00, 0x18, 0x00, 0x00, 0x00}); // idle
    CHECK(chip.packets[2] == std::vector<std::uint8_t>{0x00, 0x15, 0x14});             // idle mode, codec off
    CHECK_FALSE(baseband.info().running);
    CHECK_FALSE(baseband.running());
    CHECK(baseband.info().problem != nullptr);

    chip.packets.clear();
    CHECK_FALSE(baseband.setWorkMode(dmm::services::BasebandWorkMode::Receive));
    CHECK_FALSE(baseband.setSpeakerVolume(5, VolumeRange::AllRound));
    CHECK_FALSE(baseband.setMicrophone(true));
    dmm::services::dmr::ChannelSettings settings;
    settings.colourCode = 1;
    settings.slot = 1;
    CHECK_FALSE(baseband.setDigital(settings, 433'450'000, 438'450'000, true));
    const auto lc = dmm::services::dmr::FullLc::voiceCall({dmm::services::dmr::CallType::Group, 244}, 1234567);
    CHECK_FALSE(baseband.startDigitalCall(settings, lc, 438'450'000, false, dmm::services::PowerLevel::Low));
    CHECK_FALSE(baseband.wakeRepeater(settings, 1234567));
    CHECK_FALSE(baseband.endDigitalCall(settings, lc));
    CHECK(chip.packets.empty());
    CHECK_FALSE(baseband.switchOff());
}

TEST_CASE("the microphone gain goes to the codec before the transmit writes, by mode")
{
    namespace aic = dmm::drivers::baseband::tlv320aic3204;
    FakeSct3258 chip;
    FakeBoard board;
    Sct3258 sct(chip, noDelay);
    constexpr CodecWrite GainTransmit[] = {{0, 65, 0x00}, {0, 86, 0xA0}, {1, 52, 0x80}};
    Sct3258Baseband::Audio audio = TestAudio;
    audio.transmit = GainTransmit;
    audio.microphoneGain = [](int db) {
        return Sct3258Baseband::MicrophoneGainWrites{
            {{1, 59, aic::micPgaVolume(db)}, {0, 88, aic::agcMaxGain(db)}}};
    };
    Sct3258Baseband baseband(sct, board, Blob, audio, testTrims);
    REQUIRE(baseband.start());
    chip.packets.clear();

    // The standard gain until set: amplifier and AGC at 16 dB.
    CHECK(baseband.setMicrophone(true));
    REQUIRE(chip.packets.size() == 5);
    CHECK(chip.packets[0] == std::vector<std::uint8_t>{0x40, 0x00, 0x01, 59, 32, 0x00, 0x00});
    CHECK(chip.packets[1] == std::vector<std::uint8_t>{0x40, 0x00, 0x00, 88, 32, 0x00, 0x00});
    CHECK(chip.packets[3] == std::vector<std::uint8_t>{0x40, 0x00, 0x00, 86, 0xA0, 0x00, 0x00});
    CHECK(chip.packets[4] == std::vector<std::uint8_t>{0x40, 0x00, 0x01, 52, 0x80, 0x00, 0x00});

    // Analog mode takes the FM gain, limited to the FM range.
    baseband.setMicrophoneGain(30, 40);
    chip.packets.clear();
    CHECK(baseband.setMicrophone(true));
    REQUIRE(chip.packets.size() == 5);
    CHECK(chip.packets[0] == std::vector<std::uint8_t>{0x40, 0x00, 0x01, 59, 48, 0x00, 0x00});
    CHECK(chip.packets[1] == std::vector<std::uint8_t>{0x40, 0x00, 0x00, 88, 48, 0x00, 0x00});

    // Digital mode takes the DMR gain, and a DMR call writes it too.
    dmm::services::dmr::ChannelSettings settings;
    settings.colourCode = 1;
    settings.slot = 1;
    REQUIRE(baseband.setDigital(settings, 433'450'000, 433'450'000, true));
    chip.packets.clear();
    CHECK(baseband.setMicrophone(true));
    REQUIRE(chip.packets.size() == 5);
    CHECK(chip.packets[0] == std::vector<std::uint8_t>{0x40, 0x00, 0x01, 59, 60, 0x00, 0x00});
    CHECK(chip.packets[1] == std::vector<std::uint8_t>{0x40, 0x00, 0x00, 88, 60, 0x00, 0x00});
    baseband.setMicrophoneGain(8, 16);
    chip.packets.clear();
    CHECK(baseband.setMicrophone(true));
    CHECK(chip.packets[1] == std::vector<std::uint8_t>{0x40, 0x00, 0x00, 88, 16, 0x00, 0x00});
}
