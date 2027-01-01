// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Tommi Tauriainen

#include "dmm/drivers/baseband/sct3258.h"
#include "dmm/drivers/baseband/tlv320aic3204.h"
#include "fake_sct3258.h"

#include <doctest/doctest.h>

#include <cstring>
#include <string>
#include <utility>
#include <vector>

using namespace dmm::drivers::baseband;

namespace {

void noDelay(unsigned) {}

const std::vector<std::uint8_t> Blob(2048, 0x11);

} // namespace

TEST_CASE("the parser finds packets and skips padding and noise")
{
    PacketParser parser;
    Packet p;
    const std::vector<std::uint8_t> stream = {0x00, 0x84, 0x84, 0xA9, 0x61, 0x00, 0x03, 0x20, 0x31, 0x01, 0x41, 0x00,
        0x84, 0xA9, 0x61, 0x00, 0x02, 0x00, 0x10, 0x00};
    std::vector<Packet> found;
    for (std::uint8_t b : stream) {
        if (parser.feed(b, p)) {
            found.push_back(p);
        }
    }
    REQUIRE(found.size() == 2);
    CHECK(found[0].type == 0x20);
    CHECK(found[0].field(0x31).size() == 2);
    CHECK(found[1].field(0x10)[0] == 0x00);
    CHECK(found[1].field(0x31).empty());
}

TEST_CASE("boot sends the program raw and waits for ready")
{
    FakeSct3258 chip;
    Sct3258 sct(chip, noDelay);
    std::uint8_t ack = 0xFF;
    CHECK(sct.boot(Blob, ack) == Sct3258::BootResult::Ready);
    CHECK(ack == 0x01);
    CHECK(chip.bootBytes == 2048);
    CHECK(chip.packets.empty());
}

TEST_CASE("boot reports silence, no firmware and a wrong size")
{
    std::uint8_t ack = 0;
    {
        FakeSct3258 chip;
        chip.answerBoot = false;
        Sct3258 sct(chip, noDelay);
        CHECK(sct.boot(Blob, ack, 20) == Sct3258::BootResult::NoAnswer);
    }
    {
        FakeSct3258 chip;
        chip.bootAck = 0x00;
        Sct3258 sct(chip, noDelay);
        CHECK(sct.boot(Blob, ack) == Sct3258::BootResult::NoFirmware);
    }
    {
        FakeSct3258 chip;
        Sct3258 sct(chip, noDelay);
        CHECK(sct.boot(std::vector<std::uint8_t>(100), ack) == Sct3258::BootResult::BadBlob);
        CHECK(chip.bootBytes == 0);
    }
}

namespace {

// A chip whose status line is stuck low and returns noise.
class StuckBus final : public dmm::hal::HostPortBus
{
public:
    int reads = 0;
    void write(const std::uint8_t *, std::size_t) override {}
    std::uint8_t read() override
    {
        ++reads;
        return 0x5A;
    }
    bool dataWaiting() override { return true; }
};

} // namespace

TEST_CASE("a stuck status line cannot hold a request forever")
{
    StuckBus bus;
    Sct3258 sct(bus, noDelay);
    Packet p;
    const std::uint8_t q[] = {Sct3258::QueryHardware};
    CHECK_FALSE(sct.request(Sct3258::TypeControl, q, p, 5));
    CHECK(bus.reads < 5000);
}

TEST_CASE("queries, control fields and codec writes; packets are padded to 16 bits")
{
    FakeSct3258 chip;
    Sct3258 sct(chip, noDelay);
    std::uint8_t ack = 0;
    REQUIRE(sct.boot(Blob, ack) == Sct3258::BootResult::Ready);

    char text[16];
    REQUIRE(sct.queryText(Sct3258::QuerySoftware, text, sizeof text));
    CHECK(std::strcmp(text, "V2.01.07") == 0);
    REQUIRE(sct.queryText(Sct3258::QueryProduct, text, 5));
    CHECK(std::strcmp(text, "CT32") == 0);

    const std::uint8_t codec[] = {Sct3258::CodecSelect, 0x01};
    CHECK(sct.control(codec) == 0);
    const std::uint8_t unknown[] = {0x7E, 0x00};
    CHECK(sct.control(unknown) == 0x104);
    CHECK(sct.codecWrite(1, 0x10, 0x3A));

    CHECK_FALSE(chip.oddWriteSeen);
    REQUIRE(chip.packets.size() == 5);
    CHECK(chip.packets[0] == std::vector<std::uint8_t>{0x20, 0x32});
    CHECK(chip.packets[2] == std::vector<std::uint8_t>{0x00, 0x2D, 0x01});
    CHECK(chip.packets[4] == std::vector<std::uint8_t>{0x40, 0x00, 0x01, 0x10, 0x3A, 0x00, 0x00});
}

TEST_CASE("commands the chip does not take are counted in a row until one is taken or it boots")
{
    FakeSct3258 chip;
    Sct3258 sct(chip, noDelay);
    std::uint8_t ack = 0;
    REQUIRE(sct.boot(Blob, ack) == Sct3258::BootResult::Ready);
    const std::uint8_t codec[] = {Sct3258::CodecSelect, 0x01};
    const std::uint8_t unknown[] = {0x7E, 0x00};
    CHECK(sct.refusedInRow() == 0);
    CHECK(sct.control(unknown) == 0x104); // an error reply
    CHECK(sct.refusedInRow() == 1);
    chip.silent = true; // no reply
    CHECK(sct.control(codec, 5) == -1);
    CHECK(sct.refusedInRow() == 2);
    chip.silent = false;
    chip.echoInstead = 0x18; // the reply to some other command
    CHECK(sct.control(codec) == -1);
    CHECK(sct.refusedInRow() == 3);
    chip.echoInstead = 0;
    CHECK(sct.control(codec) == 0);
    CHECK(sct.refusedInRow() == 0);
    // A status in the echo is still a command taken.
    char text[16];
    REQUIRE(sct.queryText(Sct3258::QuerySoftware, text, sizeof text));
    CHECK(sct.refusedInRow() == 0);
    chip.silent = true;
    for (int i = 0; i < 4; ++i) {
        CHECK(sct.control(codec, 5) == -1);
    }
    CHECK(sct.refusedInRow() == 4);
    chip.silent = false;
    chip.bootBytes = 0;
    REQUIRE(sct.boot(Blob, ack) == Sct3258::BootResult::Ready);
    CHECK(sct.refusedInRow() == 0);
}

TEST_CASE("a status line stuck at data waiting still lets the caller yield and time out")
{
    class StuckBus final : public dmm::hal::HostPortBus
    {
    public:
        void write(const std::uint8_t *, std::size_t) override {}
        std::uint8_t read() override { return 0xFF; }
        bool dataWaiting() override { return true; }
    } bus;
    static unsigned delayedUs = 0;
    delayedUs = 0;
    Sct3258 sct(bus, [](unsigned us) { delayedUs += us; });
    Packet p;
    CHECK_FALSE(sct.receive(p, 5));
    CHECK(delayedUs >= 5000);
    std::uint8_t ack = 0;
    delayedUs = 0;
    CHECK(sct.boot(Blob, ack, 10) == Sct3258::BootResult::NoAnswer);
    CHECK(delayedUs >= 10000);
}

TEST_CASE("reports from the chip survive a request and never pass for its reply")
{
    FakeSct3258 chip;
    Sct3258 sct(chip, noDelay);
    std::uint8_t ack = 0;
    REQUIRE(sct.boot(std::vector<std::uint8_t>(2048, 0x11), ack) == Sct3258::BootResult::Ready);
    chip.queue(0x30, {0x7F, 0x87});                  // waiting before the request
    chip.reportsBeforeReply = {{0x30, {0x1B, 0x05}}, // a far-end event
        {0x20, {0x17, 0x0A}}};                       // everything sent
    const std::uint8_t cc[] = {Sct3258::DmrColourCode, 0x01};
    CHECK(sct.control(cc) == 0);

    Packet r;
    REQUIRE(sct.nextReport(r));
    CHECK(r.type == 0x30);
    CHECK(r.fields[0] == 0x7F);
    REQUIRE(sct.nextReport(r));
    CHECK(r.fields[0] == 0x1B);
    REQUIRE(sct.nextReport(r));
    CHECK(r.field(0x17)[0] == 0x0A);
    CHECK_FALSE(sct.nextReport(r));

    chip.queue(0x30, {0x77, 0x01, 0x43, 0x01, 0x09, 0, 0, 0, 0, 0, 1, 0, 0, 1}); // arrives later
    REQUIRE(sct.nextReport(r));
    CHECK(r.length == 14);
}

TEST_CASE("a long reply left from an earlier request never passes for the next one's")
{
    FakeSct3258 chip;
    Sct3258 sct(chip, noDelay);
    std::uint8_t ack = 0;
    REQUIRE(sct.boot(Blob, ack) == Sct3258::BootResult::Ready);
    // A text reply that came after its request gave up, longer than one poll.
    const char text[] = "a late reply, longer than one poll";
    std::vector<std::uint8_t> late = {Sct3258::QuerySoftware, static_cast<std::uint8_t>(sizeof text - 1)};
    late.insert(late.end(), text, text + sizeof text - 1);
    chip.queue(0x20, late);

    const std::uint8_t cc[] = {Sct3258::DmrColourCode, 0x01};
    CHECK(sct.control(cc) == 0);
    Packet r;
    CHECK_FALSE(sct.nextReport(r));
}

TEST_CASE("a late packet the drain stops inside of never passes for the next reply")
{
    FakeSct3258 chip;
    Sct3258 sct(chip, noDelay);
    std::uint8_t ack = 0;
    REQUIRE(sct.boot(Blob, ack) == Sct3258::BootResult::Ready);
    // Two long late replies, more than the drain before a request reads:
    // it stops inside the second.
    std::vector<std::uint8_t> late = {Sct3258::QuerySoftware, 250};
    late.insert(late.end(), 250, 'x');
    chip.queue(0x20, late);
    chip.queue(0x20, late);

    const std::uint8_t cc[] = {Sct3258::DmrColourCode, 0x01};
    CHECK(sct.control(cc) == 0);
    // The drain really stopped inside the second packet.
    CHECK(chip.queuedAtLastPacket > 0);
    CHECK(chip.queuedAtLastPacket < 6 + late.size());
}

TEST_CASE("a DMR data frame goes out with the colour code and is acknowledged")
{
    FakeSct3258 chip;
    Sct3258 sct(chip, noDelay);
    std::uint8_t ack = 0;
    REQUIRE(sct.boot(std::vector<std::uint8_t>(2048, 0x11), ack) == Sct3258::BootResult::Ready);
    const std::uint8_t lc[] = {0, 0, 0, 0, 0, 0xF4, 0x12, 0xD6, 0x87};
    CHECK(sct.sendFrame(1, 0x01, lc));
    REQUIRE(chip.packets.size() == 1);
    CHECK(chip.packets[0] ==
        std::vector<std::uint8_t>{0x08, 0x77, 0x01, 0x43, 0x01, 0x09, 0, 0, 0, 0, 0, 0xF4, 0x12, 0xD6, 0x87});
    const std::vector<std::uint8_t> tooLong(37, 0);
    CHECK_FALSE(sct.sendFrame(1, 0x01, tooLong));
}

TEST_CASE("a late answer to an earlier packet does not pass for the next one's")
{
    FakeSct3258 chip;
    Sct3258 sct(chip, noDelay);
    std::uint8_t ack = 0;
    REQUIRE(sct.boot(Blob, ack) == Sct3258::BootResult::Ready);
    // The answer to an earlier packet, after the next one went out.
    const std::pair<std::uint8_t, std::vector<std::uint8_t>> lateAnswer{0x00, {0x18, 0x00}};
    chip.reportsBeforeReply = {lateAnswer};
    CHECK(sct.codecWrite(0, 0x2A, 0x30));
    const std::uint8_t carrier[] = {Sct3258::CarrierReady, 0};
    chip.reportsBeforeReply = {lateAnswer};
    CHECK(sct.control(carrier) == 0);
    // A codec command's late acknowledgement.
    chip.reportsBeforeReply = {{0x40, {0x17, 0x00}}};
    CHECK(sct.control(carrier) == 0);
    chip.reportsBeforeReply = {lateAnswer};
    char text[16];
    REQUIRE(sct.queryText(Sct3258::QueryProduct, text, sizeof text));
    CHECK(std::string(text) == "CT3258F");
    CHECK(sct.refusedInRow() == 0);
    // An error still answers a control packet.
    const std::uint8_t unknown[] = {0x7E, 0x00};
    chip.reportsBeforeReply = {lateAnswer};
    CHECK(sct.control(unknown) == 0x104);
    CHECK(sct.refusedInRow() == 1);
}

TEST_CASE("an answer marked as a far-end report is taken; the event before it is kept")
{
    FakeSct3258 chip;
    Sct3258 sct(chip, noDelay);
    std::uint8_t ack = 0;
    REQUIRE(sct.boot(std::vector<std::uint8_t>(2048, 0x11), ack) == Sct3258::BootResult::Ready);
    // As seen from the chip: "carrier lost", then the answer, both marked
    // as far-end reports.
    chip.reportsBeforeReply = {{0x30, {0x1B, 0x0D}}};
    chip.farEndAnswer = true;
    const std::uint8_t carrier[] = {Sct3258::CarrierReady, 0};
    CHECK(sct.control(carrier) == 0);
    CHECK(sct.lastWait().answerMarkedFarEnd);
    CHECK(sct.lastWait().count == 2);
    CHECK(sct.refusedInRow() == 0);
    Packet r;
    REQUIRE(sct.nextReport(r));
    CHECK(r.fields[0] == 0x1B);
    CHECK_FALSE(sct.nextReport(r));

    // A plain answer leaves the flag clear.
    CHECK(sct.control(carrier) == 0);
    CHECK_FALSE(sct.lastWait().answerMarkedFarEnd);

    // A far-end report of a field not sent never passes for the answer.
    chip.reportsBeforeReply = {{0x30, {0x7F, 0x8F}}};
    CHECK(sct.control(carrier) == 0);
    CHECK_FALSE(sct.lastWait().answerMarkedFarEnd);
    REQUIRE(sct.nextReport(r));
    CHECK(r.fields[0] == 0x7F);
}

TEST_CASE("the codec's microphone amplifier and AGC codes count half dB steps within their ranges")
{
    namespace aic = dmm::drivers::baseband::tlv320aic3204;
    CHECK(aic::micPgaVolume(0) == 0);
    CHECK(aic::micPgaVolume(8) == 16);
    CHECK(aic::micPgaVolume(16) == 32);
    CHECK(aic::micPgaVolume(30) == 60);
    CHECK(aic::micPgaVolume(60) == 94); // 47 dB, below the 47.5 dB top
    CHECK(aic::micPgaVolume(-3) == 0);
    CHECK(aic::agcMaxGain(16) == 32);
    CHECK(aic::agcMaxGain(24) == 48);
    CHECK(aic::agcMaxGain(58) == 116);
    CHECK(aic::agcMaxGain(70) == 116);
    CHECK((aic::AgcOn | aic::AgcTargetMinus10Db) == 0xA0);
    CHECK(aic::hplDb(-6) == 0x3A);
    CHECK(aic::hplDb(23) == 23);
}

TEST_CASE("a resting chip is woken before the next packet")
{
    FakeSct3258 chip;
    Sct3258 sct(chip, noDelay);
    std::uint8_t ack = 0;
    REQUIRE(sct.boot(Blob, ack) == Sct3258::BootResult::Ready);
    chip.packets.clear();
    REQUIRE(sct.rest());
    CHECK(sct.resting());
    const std::uint8_t carrier[] = {Sct3258::CarrierReady, 1};
    CHECK(sct.control(carrier) == 0);
    CHECK_FALSE(sct.resting());
    REQUIRE(chip.packets.size() == 3);
    CHECK(chip.packets[0] == std::vector<std::uint8_t>{0x00, 0x15, 0x14});
    CHECK(chip.packets[1] == std::vector<std::uint8_t>{0x00, 0x15, 0x00});
    CHECK(chip.packets[2] == std::vector<std::uint8_t>{0x00, 0x19, 0x01});

    // Woken on its own: the next packet goes out alone.
    chip.packets.clear();
    REQUIRE(sct.wake());
    CHECK(chip.packets.empty());
    REQUIRE(sct.rest());
    REQUIRE(sct.wake());
    CHECK_FALSE(sct.resting());
    CHECK(sct.control(carrier) == 0);
    REQUIRE(chip.packets.size() == 3);
    CHECK(chip.packets[1] == std::vector<std::uint8_t>{0x00, 0x15, 0x00});
    CHECK(chip.packets[2] == std::vector<std::uint8_t>{0x00, 0x19, 0x01});

    // Rested with the codec on, only the chip idles.
    chip.packets.clear();
    REQUIRE(sct.rest(true));
    CHECK(sct.resting());
    REQUIRE(sct.wake());
    REQUIRE(chip.packets.size() == 2);
    CHECK(chip.packets[0] == std::vector<std::uint8_t>{0x00, 0x15, 0x04});
    CHECK(chip.packets[1] == std::vector<std::uint8_t>{0x00, 0x15, 0x00});
}

TEST_CASE("a woken chip's late answer to the wake does not pass for the next packet's")
{
    FakeSct3258 chip;
    auto wait = [&chip](unsigned us) { chip.wait(us); };
    Sct3258 sct(chip, wait);
    std::uint8_t ack = 0;
    REQUIRE(sct.boot(Blob, ack) == Sct3258::BootResult::Ready);
    chip.restAnswersOnWake = true;
    chip.inOrder = true;
    const std::uint8_t carrier[] = {Sct3258::CarrierReady, 0};

    // The wake's answer soon after the rest's: the wake takes both.
    chip.wakeLateUs = 5'000;
    REQUIRE(sct.rest());
    REQUIRE(sct.wake());
    CHECK(sct.codecWrite(0, 0x2A, 0x30));
    CHECK(sct.control(carrier) == 0);

    // Later than the wake waits: the codec command after it still takes
    // its own answer, and so does each packet after.
    chip.wakeLateUs = 50'000;
    REQUIRE(sct.rest());
    REQUIRE(sct.wake());
    CHECK(sct.codecWrite(0, 0x2A, 0x30));
    CHECK(sct.control(carrier) == 0);
    CHECK(sct.control(carrier) == 0);
    CHECK(sct.refusedInRow() == 0);
}

TEST_CASE("a wake the chip does not hear is sent once more")
{
    FakeSct3258 chip;
    auto wait = [&chip](unsigned us) { chip.wait(us); };
    Sct3258 sct(chip, wait);
    std::uint8_t ack = 0;
    REQUIRE(sct.boot(Blob, ack) == Sct3258::BootResult::Ready);
    chip.restAnswersOnWake = true;
    chip.inOrder = true;
    const std::uint8_t carrier[] = {Sct3258::CarrierReady, 0};

    REQUIRE(sct.rest());
    REQUIRE(sct.wake());
    CHECK_FALSE(sct.wokenAgain());

    chip.packets.clear();
    chip.wakesMissed = 1;
    REQUIRE(sct.rest());
    CHECK(sct.wake());
    CHECK(sct.wokenAgain());
    CHECK(chip.packets.size() == 3);
    CHECK(sct.control(carrier) == 0);
    CHECK(sct.codecWrite(0, 0x2A, 0x30));
    CHECK(sct.refusedInRow() == 0);

    // The packet that finds the chip resting wakes it the same way.
    chip.packets.clear();
    chip.wakesMissed = 1;
    REQUIRE(sct.rest());
    CHECK(sct.control(carrier) == 0);
    CHECK(chip.packets.size() == 4);

    // Twice and no more.
    chip.packets.clear();
    chip.wakesMissed = 2;
    REQUIRE(sct.rest());
    CHECK_FALSE(sct.wake());
    CHECK(chip.packets.size() == 3);
}
