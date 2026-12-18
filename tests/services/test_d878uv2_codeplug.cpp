// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Tommi Tauriainen

#include "../drivers/fake_spi_nand.h"
#include "dmm/services/d878uv2_codeplug.h"
#include "dmm/services/d878uv2_storage.h"
#include "dmm/services/microphone_gain.h"

#include <doctest/doctest.h>

#include <algorithm>
#include <array>
#include <cstring>
#include <string>
#include <utility>
#include <vector>

using dmm::drivers::storage::SpiNand;
using dmm::services::Channel;
using dmm::services::ChannelMode;
using dmm::services::D878Uv2Codeplug;
using dmm::services::D878Uv2Storage;
using dmm::services::PowerLevel;
using dmm::services::Tone;

namespace {

void noDelay(unsigned) {}

// A channel record: receive 145.600 MHz, -600 kHz, 25 kHz, analog, high
// power, CTCSS 88.5 Hz on transmit, DCS 023 inverted on receive.
std::array<std::uint8_t, 64> sampleRecord()
{
    std::array<std::uint8_t, 64> r{};
    // 14560000 x 10 Hz in BCD
    r[0] = 0x14;
    r[1] = 0x56;
    r[2] = 0x00;
    r[3] = 0x00;
    // 60000 x 10 Hz
    r[4] = 0x00;
    r[5] = 0x06;
    r[6] = 0x00;
    r[7] = 0x00;
    r[8] = 0x00 | (2 << 2) | 0x10 | (2 << 6); // analog, high, wide, minus offset
    r[9] = 2 | (1 << 2);                      // receive DCS, transmit CTCSS
    r[0x0A] = 9;                              // 88.5 Hz
    r[0x0E] = 19;                             // DCS 023 (octal) = 19, inverted: +512
    r[0x0F] = 0x02;
    r[0x19] = 1 << 4; // squelch on the receive tone
    std::memcpy(&r[0x23], "RPT 2M", 6);
    return r;
}

} // namespace

TEST_CASE("a channel record decodes to frequencies, mode, power and tones")
{
    const auto r = sampleRecord();
    const auto c = dmm::services::decodeChannel(r);
    REQUIRE(c.has_value());
    CHECK(c->receiveHz == 145'600'000);
    CHECK(c->transmitHz == 145'000'000);
    CHECK(c->mode == ChannelMode::Analog);
    CHECK(c->analog());
    CHECK(c->power == PowerLevel::High);
    CHECK(c->wide);
    CHECK_FALSE(c->receiveOnly);
    CHECK(c->transmitTone == Tone{Tone::Kind::Ctcss, 885, false});
    CHECK(c->receiveTone == Tone{Tone::Kind::Dcs, 19, true});
    CHECK(c->squelchMode == dmm::services::SquelchMode::Tone);
    CHECK(std::string(c->name) == "RPT 2M");
}

TEST_CASE("Latin-1 channel names read as UTF-8, all 16 characters of them")
{
    auto r = sampleRecord();
    std::memcpy(&r[0x23], "P\xF6yt\xE4\0", 6);
    auto c = dmm::services::decodeChannel(r);
    REQUIRE(c.has_value());
    CHECK(std::string(c->name) == "Pöytä");
    // Sixteen characters of two bytes each fill the name; the record's next
    // byte is not part of it.
    std::memcpy(&r[0x23], "\xC5\xC4\xD6\xE5\xE4\xF6\xDC\xFC\xC9\xE9\xD8\xF8\xC6\xE6\xDF\xF1", 16);
    r[0x33] = 'X';
    c = dmm::services::decodeChannel(r);
    REQUIRE(c.has_value());
    CHECK(std::string(c->name) == "ÅÄÖåäöÜüÉéØøÆæßñ");
    CHECK(std::strlen(c->name) == Channel::NameBytes);
    // Control bytes, 0x80-0x9F among them, are no letters to show.
    std::memcpy(&r[0x23], "a\x85"
                          "b\x1B"
                          "c\x7F"
                          "d\x9F"
                          "e\xA0\0",
        11);
    c = dmm::services::decodeChannel(r);
    REQUIRE(c.has_value());
    CHECK(std::string(c->name) == "a?b?c?d?e\u00A0");
}

TEST_CASE("the squelch mode is read as the codeplug holds it")
{
    using dmm::services::SquelchMode;
    auto r = sampleRecord();
    const auto mode = [&](unsigned stored) {
        r[0x19] = static_cast<std::uint8_t>(0x80 | stored << 4 | 0x05);
        return dmm::services::decodeChannel(r)->squelchMode;
    };
    CHECK(mode(0) == SquelchMode::Carrier);
    CHECK(mode(1) == SquelchMode::Tone);
    CHECK(mode(2) == SquelchMode::Signalling);
    CHECK(mode(3) == SquelchMode::ToneAndSignalling);
    CHECK(mode(4) == SquelchMode::ToneOrSignalling);
    for (unsigned unused = 5; unused < 8; ++unused) {
        CHECK(mode(unused) == SquelchMode::Tone);
    }
    r[9] = 1 << 2; // no receive tone
    CHECK(mode(1) == SquelchMode::Tone);
}

TEST_CASE("the speaker opens on the receive tone in the modes with a tone")
{
    using dmm::services::opensOnTone;
    using dmm::services::SquelchMode;
    CHECK_FALSE(opensOnTone(SquelchMode::Carrier));
    CHECK(opensOnTone(SquelchMode::Tone));
    CHECK_FALSE(opensOnTone(SquelchMode::Signalling));
    CHECK(opensOnTone(SquelchMode::ToneAndSignalling));
    CHECK(opensOnTone(SquelchMode::ToneOrSignalling));
}

TEST_CASE("the transmit permit follows the codeplug, by channel mode")
{
    using dmm::services::TransmitPermit;
    auto r = sampleRecord();
    const auto permit = [&](unsigned mode, unsigned stored) {
        r[8] = static_cast<std::uint8_t>((r[8] & ~3u) | mode);
        r[0x1A] = static_cast<std::uint8_t>(stored | 0x30); // optional signalling above it
        return dmm::services::decodeChannel(r)->transmitPermit;
    };
    CHECK(permit(0, 0) == TransmitPermit::Always);
    CHECK(permit(0, 1) == TransmitPermit::MatchingTone);
    CHECK(permit(0, 2) == TransmitPermit::ChannelFree);
    CHECK(permit(0, 3) == TransmitPermit::Always);
    CHECK(permit(2, 2) == TransmitPermit::ChannelFree); // analog, digital heard too
    CHECK(permit(1, 0) == TransmitPermit::Always);
    CHECK(permit(1, 1) == TransmitPermit::ChannelFree);
    CHECK(permit(1, 2) == TransmitPermit::OtherColourCode);
    CHECK(permit(1, 3) == TransmitPermit::SameColourCode);
    CHECK(permit(3, 1) == TransmitPermit::ChannelFree); // digital, analog heard too
    CHECK(permit(1, 9) == TransmitPermit::Always);
}

TEST_CASE("plus offset, simplex, digital, custom tone and bad records")
{
    auto r = sampleRecord();
    r[8] = static_cast<std::uint8_t>((r[8] & 0x3F) | (1 << 6));
    CHECK(dmm::services::decodeChannel(r)->transmitHz == 146'200'000);
    r[8] = static_cast<std::uint8_t>(r[8] & 0x3F);
    CHECK(dmm::services::decodeChannel(r)->transmitHz == 145'600'000);
    r[8] = static_cast<std::uint8_t>((r[8] & ~3) | 1);
    CHECK(dmm::services::decodeChannel(r)->mode == ChannelMode::Digital);
    CHECK_FALSE(dmm::services::decodeChannel(r)->analog());
    r[0x0A] = 51; // the channel's own tone, 0.1 Hz little-endian
    r[0x10] = 0xD2;
    r[0x11] = 0x04; // 123.4 Hz
    CHECK(dmm::services::decodeChannel(r)->transmitTone == Tone{Tone::Kind::Ctcss, 1234, false});
    r[0] = 0xFF; // erased flash: not BCD
    CHECK_FALSE(dmm::services::decodeChannel(r).has_value());
}

TEST_CASE("the extended settings give the GPS satellite systems")
{
    std::vector<std::uint8_t> e(0x40, 0);
    dmm::services::CodeplugSettings s;
    e[0x35] = 4; // GPS and GLONASS
    dmm::services::decodeSettingsExtension(e, s);
    CHECK(s.gpsSystems == 5);
    e[0x35] = 6; // all three
    dmm::services::decodeSettingsExtension(e, s);
    CHECK(s.gpsSystems == 7);
    e[0x35] = 9; // out of range: GPS and BeiDou
    dmm::services::decodeSettingsExtension(e, s);
    CHECK(s.gpsSystems == 3);
    CHECK(s.fmMicrophoneLevel == 2); // a block too short for it: the middle one

    e.resize(0x44);
    e[0x43] = 4;
    dmm::services::decodeSettingsExtension(e, s);
    CHECK(s.fmMicrophoneLevel == 4);
    e[0x43] = 7; // out of range: the middle one
    dmm::services::decodeSettingsExtension(e, s);
    CHECK(s.fmMicrophoneLevel == 2);
}

TEST_CASE("microphone gain levels 1 to 5 are 12, 14, 16, 18 and 21 dB around the standard 16 dB")
{
    namespace gain = dmm::services::microphone_gain;
    CHECK(gain::fromLevel(0) == 12);
    CHECK(gain::fromLevel(1) == 14);
    CHECK(gain::fromLevel(2) == gain::StandardDb);
    CHECK(gain::fromLevel(3) == 18);
    CHECK(gain::fromLevel(4) == 21);
    CHECK(gain::fromLevel(-1) == gain::StandardDb);
    CHECK(gain::fromLevel(5) == gain::StandardDb);
    CHECK(gain::nearestLevel(0) == 0);
    CHECK(gain::nearestLevel(15) == 1); // as near to 14 as to 16: the lower
    CHECK(gain::nearestLevel(16) == 2);
    CHECK(gain::nearestLevel(20) == 4);
    CHECK(gain::nearestLevel(30) == 4);
    CHECK(gain::clampDigital(-1) == 0);
    CHECK(gain::clampDigital(31) == 30);
    CHECK(gain::clampFm(25) == 24);
    std::vector<std::uint8_t> b(0x100, 0);
    b[0x0F] = 0; // level 1
    CHECK(dmm::services::decodeSettings(b).dmrMicrophoneLevel == 0);
    b[0x0F] = 3; // level 4
    CHECK(dmm::services::decodeSettings(b).dmrMicrophoneLevel == 3);
    b[0x0F] = 0xFF; // erased: the middle one
    CHECK(dmm::services::decodeSettings(b).dmrMicrophoneLevel == 2);
}

TEST_CASE("settings: squelch, zones, sides, timeout, key lock, battery save and backlight")
{
    std::vector<std::uint8_t> b(0x100, 0);
    b[0x02] = 1; // auto key lock
    b[0x04] = 4; // 120 s
    b[0x09] = 2;
    b[0x0A] = 9; // out of range: default
    b[0x0B] = 2; // battery save, short sleep
    b[0x15] = 1; // side A in VFO
    b[0x1F] = 3;
    b[0x20] = 7;
    b[0x27] = 7;  // backlight 1 min
    b[0x57] = 1;  // voice enhancement
    b[0x28] = 1;  // GPS on
    b[0x30] = 30; // UTC+3:00
    b[0x2C] = 1;
    b[0x2D] = 1;    // dual watch
    b[0x11] = 0x13; // PF2 short: the other side becomes main
    b[0x42] = 0x24; // PF2 long: roaming search
    b[0x43] = 0x05; // PF3 long: a function the radio does not have
    b[0x37] = 2;    // menu exit 15 s
    b[0xBE] = 0x0B; // knob, keypad, side
    const auto s = dmm::services::decodeSettings(b);
    CHECK(s.squelchA == 2);
    CHECK(s.squelchB == 3);
    CHECK(s.transmitTimeoutS == 120);
    CHECK(s.vfoA);
    CHECK_FALSE(s.vfoB);
    CHECK(s.zoneA == 3);
    CHECK(s.zoneB == 7);
    CHECK(s.sideBMain);
    CHECK(s.dualWatch);
    CHECK(s.sideShort[0] == dmm::services::KeyFunction::None);
    CHECK(s.sideShort[1] == dmm::services::KeyFunction::SwapSides);
    CHECK(s.sideLong[1] == dmm::services::KeyFunction::Roam);
    CHECK(s.sideLong[2] == dmm::services::KeyFunction::None);
    CHECK(s.keyLock.knob);
    CHECK(s.keyLock.keypad);
    CHECK(s.keyLock.side);
    CHECK_FALSE(s.keyLock.forced);
    CHECK(s.keyLock.autoLockMs == 15'000);
    CHECK(s.batterySave == 2);
    CHECK(s.backlightS == 60);
    CHECK(s.voiceEnhancement);
    CHECK(s.gps);
    CHECK(s.timeZoneMinutes == 180);
    b[0x02] = 0;
    b[0x0B] = 7;  // out of range: on
    b[0x27] = 99; // out of range: always on
    b[0x28] = 0;
    b[0x30] = 7; // UTC-8:30
    b[0x2D] = 0;
    b[0xBE] = 0x10;
    const auto t = dmm::services::decodeSettings(b);
    CHECK_FALSE(t.dualWatch);
    CHECK(t.batterySave == 1);
    CHECK(t.backlightS == 0);
    CHECK_FALSE(t.gps);
    CHECK(t.timeZoneMinutes == -510);
    CHECK(t.keyLock.autoLockMs == 0);
    CHECK(t.keyLock.forced);
    CHECK_FALSE(t.keyLock.keypad);
}

TEST_CASE("the codeplug reads channels and zones from the valid copy of each block")
{
    FakeSpiNand chip;
    const std::uint32_t ValidMarker = 0x1FFF8;
    auto markValid = [&](std::uint32_t block) {
        chip.put(block + ValidMarker, {0xFF, 0xFF, 0xFF, 0xFF, 0x55, 0x55, 0xAA, 0xAA});
    };
    // Channel bitmap and zone bitmap block: first copy valid.
    markValid(0x024C0000);
    chip.put(0x024C1500, {0x05});                 // channels 0 and 2 in use
    std::vector<std::uint8_t> zoneBits(32, 0x00); // the codeplug writes the whole bitmap
    zoneBits[0] = 0x01;                           // zone 0 in use
    chip.put(0x024C1300, zoneBits);
    // Channel bank 0: the first copy is stale, the second holds the data.
    const auto rec = sampleRecord();
    std::vector<std::uint8_t> two(rec.begin(), rec.end());
    two[0x23] = 'B';
    chip.put(0x00800000 + 2 * 0x40, {0xFF}); // garbage in the stale copy
    chip.put(0x00820000 + 2 * 0x40, two);
    chip.put(0x00820000, std::vector<std::uint8_t>(rec.begin(), rec.end()));
    markValid(0x00820000); // the first copy (0x00800000) has no marker
    // Zone 0: channels 2 then 0; name; selections.
    markValid(0x01000000);
    chip.put(0x01000000, {0x02, 0x00, 0x00, 0x00, 0xFF, 0xFF});
    markValid(0x02540000);
    chip.put(0x02540000, {'Z', 'o', 'n', 'e', ' ', 0xE5, 0xE4, 0xF6}); // Latin-1, then erased bytes
    markValid(0x02500000);
    chip.put(0x02500000 + 0x09, {4});
    chip.put(0x02500100, {0x02, 0x00});

    SpiNand nand(chip, noDelay);
    D878Uv2Storage storage(nand);
    storage.start();
    D878Uv2Codeplug cp(storage);

    const auto c0 = cp.channel(0);
    REQUIRE(c0.has_value());
    CHECK(c0->receiveHz == 145'600'000);
    const auto c2 = cp.channel(2);
    REQUIRE(c2.has_value());
    CHECK(c2->name[0] == 'B');
    CHECK_FALSE(cp.channel(1).has_value()); // not in the bitmap
    CHECK_FALSE(cp.channel(4000).has_value());

    CHECK(cp.zoneInUse(0));
    CHECK_FALSE(cp.zoneInUse(1));
    std::array<std::uint8_t, 4> used{};
    REQUIRE(cp.zonesInUse(used) == 1);
    CHECK(used[0] == 0);
    std::array<char, D878Uv2Codeplug::ZoneNameBytes + 1> name{};
    REQUIRE(cp.zoneName(0, name));
    CHECK(std::string(name.data()) == "Zone åäö");
    std::array<std::uint16_t, 8> list{};
    REQUIRE(cp.zoneChannels(0, list) == 2);
    CHECK(list[0] == 2);
    CHECK(list[1] == 0);
    CHECK(cp.zoneSelection(0, false) == 2);
    const auto s = cp.settings();
    REQUIRE(s.has_value());
    CHECK(s->squelchA == 4);
}

TEST_CASE("a digital channel's colour code, slot, group list and links")
{
    auto r = sampleRecord();
    r[8] = static_cast<std::uint8_t>((r[8] & ~3) | 1); // digital
    r[0x14] = 0x34;                                    // contact 0x1234, little-endian
    r[0x15] = 0x12;
    r[0x18] = 2;    // radio ID 2
    r[0x1C] = 5;    // receive group list 5
    r[0x20] = 0x07; // colour code 7
    r[0x21] = 0x01; // slot 2
    const auto c = dmm::services::decodeChannel(r);
    REQUIRE(c.has_value());
    CHECK(c->digital());
    CHECK(c->dmr.colourCode == 7);
    CHECK(c->dmr.slot == 2);
    CHECK(c->dmr.groupList == 5);
    const auto links = dmm::services::channelLinks(r);
    CHECK(links.contact == 0x1234);
    CHECK(links.radioId == 2);
    r[0x21] = 0x00;
    r[0x1C] = 0xFF;
    CHECK(dmm::services::decodeChannel(r)->dmr.slot == 1);
    CHECK(dmm::services::decodeChannel(r)->dmr.groupList == dmm::services::dmr::ChannelSettings::NoGroupList);
}

TEST_CASE("the codeplug looks up a digital channel's contact and own ID")
{
    using dmm::services::dmr::CallType;
    using dmm::services::dmr::Target;
    FakeSpiNand chip;
    auto markValid = [&](std::uint32_t block) {
        chip.put(block + 0x1FFF8, {0xFF, 0xFF, 0xFF, 0xFF, 0x55, 0x55, 0xAA, 0xAA});
    };
    markValid(0x024C0000);
    chip.put(0x024C1500, {0x01}); // channel 0 in use
    chip.put(0x024C1320, {0x04}); // radio ID 2 in use
    markValid(0x02640000);
    // The contact bitmap is inverted: a clear bit marks a contact in use.
    chip.put(0x02640000 + 125, {0xFD}); // contact 1001 in use, 1000 not
    // Channel 0: digital, contact 1001, radio ID 2, colour code 3, slot 1.
    auto rec = sampleRecord();
    rec[8] = static_cast<std::uint8_t>((rec[8] & ~3) | 1);
    rec[0x14] = 0xE9;
    rec[0x15] = 0x03;
    rec[0x18] = 2;
    rec[0x20] = 3;
    markValid(0x00800000);
    chip.put(0x00800000, std::vector<std::uint8_t>(rec.begin(), rec.end()));
    // Contact 1001: second bank, entry 1: a group call to talkgroup 2441.
    markValid(0x026C0000);
    std::vector<std::uint8_t> contact(0x27, 0);
    contact[0] = 1;
    contact[0x23] = 0x00;
    contact[0x24] = 0x00;
    contact[0x25] = 0x24;
    contact[0x26] = 0x41;
    chip.put(0x026C0000 + 0x64, contact);
    // Radio ID 2: 7654321.
    markValid(0x02580000);
    chip.put(0x02580000 + 2 * 0x20, {0x07, 0x65, 0x43, 0x21});

    SpiNand nand(chip, noDelay);
    D878Uv2Storage storage(nand);
    storage.start();
    D878Uv2Codeplug cp(storage);

    const auto c = cp.channel(0);
    REQUIRE(c.has_value());
    CHECK(c->dmr.colourCode == 3);
    CHECK(c->dmr.contact == Target{CallType::Group, 2441});
    CHECK(c->dmr.ownId == 7654321);
    CHECK_FALSE(cp.contact(1000).has_value()); // not in the bitmap
    CHECK_FALSE(cp.radioId(1).has_value());
}

TEST_CASE("contact names are found by ID through the sorted ID table")
{
    FakeSpiNand chip;
    auto markValid = [&](std::uint32_t block) {
        chip.put(block + 0x1FFF8, {0xFF, 0xFF, 0xFF, 0xFF, 0x55, 0x55, 0xAA, 0xAA});
    };
    // Sorted IDs: private 244 (index 2), talkgroup 244 (index 0), private
    // 1234567 (index 1); the rest erased.
    auto entry = [](std::uint32_t bcd, bool group, std::uint32_t index) {
        const std::uint32_t v = bcd << 1 | (group ? 1u : 0u);
        return std::vector<std::uint8_t>{static_cast<std::uint8_t>(v), static_cast<std::uint8_t>(v >> 8),
            static_cast<std::uint8_t>(v >> 16), static_cast<std::uint8_t>(v >> 24), static_cast<std::uint8_t>(index),
            0, 0, 0};
    };
    std::vector<std::uint8_t> table;
    for (const auto &e : {entry(0x244, false, 2), entry(0x244, true, 0), entry(0x1234567, false, 1)}) {
        table.insert(table.end(), e.begin(), e.end());
    }
    table.resize(0x2000, 0xFF);
    markValid(0x04800000);
    chip.put(0x04800000, table);
    markValid(0x02680000);
    auto named = [&](std::uint32_t index, const char *name) {
        std::vector<std::uint8_t> r(0x10, 0);
        std::memcpy(&r[1], name, std::strlen(name));
        chip.put(0x02680000 + index * 0x64, r);
    };
    named(0, "Gr\xFCppe \xC5");
    named(1, "Caller One");
    named(2, "Somebody");

    SpiNand nand(chip, noDelay);
    D878Uv2Storage storage(nand);
    storage.start();
    D878Uv2Codeplug cp(storage);
    std::array<char, D878Uv2Codeplug::ContactNameBytes + 1> name{};
    REQUIRE(cp.contactName(244, true, name));
    CHECK(std::string(name.data()) == "Grüppe Å");
    REQUIRE(cp.contactName(244, false, name));
    CHECK(std::string(name.data()) == "Somebody");
    REQUIRE(cp.contactName(1234567, false, name));
    CHECK(std::string(name.data()) == "Caller One");
    CHECK_FALSE(cp.contactName(1234568, false, name));
    CHECK_FALSE(cp.contactName(1, true, name));
}

TEST_CASE("users are found in the user directory by radio ID, also across a bank end")
{
    FakeSpiNand chip;
    auto markValid = [&](std::uint32_t block) {
        chip.put(block + 0x1FFF8, {0xFF, 0xFF, 0xFF, 0xFF, 0x55, 0x55, 0xAA, 0xAA});
    };
    auto le = [](std::uint32_t v) {
        return std::vector<std::uint8_t>{static_cast<std::uint8_t>(v), static_cast<std::uint8_t>(v >> 8),
            static_cast<std::uint8_t>(v >> 16), static_cast<std::uint8_t>(v >> 24)};
    };
    auto record = [](const char *name, const char *city, const char *call) {
        std::vector<std::uint8_t> r = {0x00, 0, 0, 0, 0, 0};
        for (const char *t : {name, city, call}) {
            r.insert(r.end(), t, t + std::strlen(t) + 1);
        }
        r.push_back(0); // state
        r.push_back(0); // country
        r.push_back(0); // comment
        return r;
    };
    // Two users: 1000001 at the start, 7654321 split over the first bank's
    // end (100000 bytes of records per bank).
    // The first with the longest name, city and callsign, all letters of two
    // UTF-8 bytes in the name and city.
    const auto first = record("\xC5\xC4\xD6\xE5\xE4\xF6\xDC\xFC\xC9\xE9\xD8\xF8\xC6\xE6\xDF\xF1",
        "\xE5\xE4\xF6\xE5\xE4\xF6\xE5\xE4\xF6\xE5\xE4\xF6\xE5\xE4\xF6", "AB1CDEFG");
    const auto second = record("Second Caller \xC6", "C\xEFty", "XY9ZZ");
    const std::uint32_t secondAt = 100'000 - 10;
    std::vector<std::uint8_t> ids;
    for (const auto &[bcd, at] : {std::pair{0x1000001u, 0u}, std::pair{0x7654321u, secondAt}}) {
        const auto k = le(bcd << 1);
        const auto i = le(at);
        ids.insert(ids.end(), k.begin(), k.end());
        ids.insert(ids.end(), i.begin(), i.end());
    }
    markValid(0x04000000);
    chip.put(0x04000000, ids);
    markValid(0x04840000);
    chip.put(0x04840000, le(2));
    markValid(0x05500000);
    chip.put(0x05500000, first);
    chip.put(0x05500000 + secondAt, std::vector<std::uint8_t>(second.begin(), second.begin() + 10));
    markValid(0x05540000);
    chip.put(0x05540000, std::vector<std::uint8_t>(second.begin() + 10, second.end()));

    SpiNand nand(chip, noDelay);
    D878Uv2Storage storage(nand);
    storage.start();
    D878Uv2Codeplug cp(storage);
    D878Uv2Codeplug::DmrUser user;
    REQUIRE(cp.dmrUser(1000001, user));
    CHECK(std::string(user.name.data()) == "ÅÄÖåäöÜüÉéØøÆæßñ");
    CHECK(std::string(user.callsign.data()) == "AB1CDEFG");
    REQUIRE(cp.dmrUser(7654321, user));
    CHECK(std::string(user.name.data()) == "Second Caller Æ");
    CHECK(std::string(user.callsign.data()) == "XY9ZZ");
    CHECK_FALSE(cp.dmrUser(1234567, user));
}

TEST_CASE("a user's callsign is found behind a long name or city, with or without its zero")
{
    FakeSpiNand chip;
    for (const std::uint32_t block : {0x04000000u, 0x04840000u, 0x05500000u}) {
        chip.put(block + 0x1FFF8, {0xFF, 0xFF, 0xFF, 0xFF, 0x55, 0x55, 0xAA, 0xAA});
    }
    using namespace std::string_literals;
    std::string texts;
    std::string shown;
    SUBCASE("city without")
    {
        texts = "Caller\0Sixteen letters.AB1CDE\0State\0Country\0\0"s;
        shown = "Caller";
    }
    SUBCASE("name without")
    {
        texts = "Seventeen lettersCity\0AB1CDE\0State\0Country\0\0"s;
        shown = "Seventeen letter";
    }
    SUBCASE("both without")
    {
        texts = "Seventeen lettersSixteen letters.AB1CDE\0State\0Country\0\0"s;
        shown = "Seventeen letter";
    }
    SUBCASE("name with, city without")
    {
        texts = "Seventeen letters\0Sixteen letters.AB1CDE\0State\0Country\0\0"s;
        shown = "Seventeen letter";
    }
    SUBCASE("both with")
    {
        texts = "Seventeen letters\0Fifteen letters\0AB1CDE\0State\0Country\0\0"s;
        shown = "Seventeen letter";
    }
    SUBCASE("one letter shorter, and no city")
    {
        texts = "Sixteen letters.\0\0AB1CDE\0State\0Country\0\0"s;
        shown = "Sixteen letters.";
    }
    std::vector<std::uint8_t> record(6, 0);
    record.insert(record.end(), texts.begin(), texts.end());
    chip.put(0x05500000, record);
    chip.put(0x04000000, {0x02, 0x00, 0x00, 0x02, 0, 0, 0, 0}); // 1000001 at 0
    chip.put(0x04840000, {1, 0, 0, 0});

    SpiNand nand(chip, noDelay);
    D878Uv2Storage storage(nand);
    storage.start();
    D878Uv2Codeplug cp(storage);
    D878Uv2Codeplug::DmrUser user;
    REQUIRE(cp.dmrUser(1000001, user));
    CHECK(std::string(user.name.data()) == shown);
    CHECK(std::string(user.callsign.data()) == "AB1CDE");
}

TEST_CASE("a digital channel roams unless its exclusion bit is set")
{
    auto r = sampleRecord();
    r[0x34] = 0xFB;
    CHECK_FALSE(dmm::services::decodeChannel(r)->roaming); // analog
    r[8] = static_cast<std::uint8_t>((r[8] & ~3) | 1);
    CHECK(dmm::services::decodeChannel(r)->roaming);
    r[0x34] = 0x04;
    CHECK_FALSE(dmm::services::decodeChannel(r)->roaming);
}

TEST_CASE("a direct channel never roams, whatever its roaming bit")
{
    auto r = sampleRecord();
    r[8] = static_cast<std::uint8_t>((r[8] & ~3) | 1); // digital, minus offset
    r[0x34] = 0x00;
    auto c = dmm::services::decodeChannel(r);
    REQUIRE(c);
    CHECK_FALSE(c->direct());
    CHECK(c->roams());
    r[8] = static_cast<std::uint8_t>(r[8] & ~(3 << 6)); // simplex
    c = dmm::services::decodeChannel(r);
    REQUIRE(c);
    CHECK(c->direct());
    CHECK(c->roaming);
    CHECK_FALSE(c->roams());
}

TEST_CASE("settings: roaming and the side keys")
{
    using dmm::services::KeyFunction;
    using dmm::services::RoamingSettings;
    std::vector<std::uint8_t> b(0x100, 0);
    b[0x12] = 0x24; // PF3 short: roaming
    b[0x41] = 0x24; // PF1 long: roaming
    b[0x10] = 0x02; // PF1 short: something else
    b[0xDC] = 1;    // roaming zone 1
    b[0xE7] = 1;    // automatic
    const auto s = dmm::services::decodeSettings(b);
    CHECK(s.sideShort[0] == KeyFunction::None);
    CHECK(s.sideShort[1] == KeyFunction::None);
    CHECK(s.sideShort[2] == KeyFunction::Roam);
    CHECK(s.sideLong[0] == KeyFunction::Roam);
    CHECK(s.sideLong[2] == KeyFunction::None);
    CHECK(s.roaming.zone == 1);
    CHECK(s.roaming.automatic);
    b[0xDC] = 64; // out of range
    b[0xE7] = 0;
    const auto t = dmm::services::decodeSettings(b);
    CHECK(t.roaming.zone == RoamingSettings::NoZone);
    CHECK_FALSE(t.roaming.automatic);
    // A block too short for the roaming settings leaves them off.
    const auto u = dmm::services::decodeSettings(std::span(b).first(0xC0));
    CHECK(u.roaming.zone == RoamingSettings::NoZone);
    CHECK(u.sideShort[2] == KeyFunction::Roam);
}

TEST_CASE("a roaming zone's repeaters, in the zone's order")
{
    using dmm::services::RoamingSite;
    FakeSpiNand chip;
    chip.put(0x01040000 + 0x1FFF8, {0xFF, 0xFF, 0xFF, 0xFF, 0x55, 0x55, 0xAA, 0xAA});
    // Repeaters 0, 1 and 3 in use; 2 is not.
    chip.put(0x01042000, {0x0B});
    auto repeater = [&](unsigned index, std::vector<std::uint8_t> bcd, std::uint8_t colourCode, const char *name) {
        std::vector<std::uint8_t> r(0x20, 0);
        std::copy(bcd.begin(), bcd.end(), r.begin());
        r[8] = colourCode;
        std::memcpy(&r[0x0A], name, std::strlen(name));
        chip.put(0x01040000 + index * 0x20, r);
    };
    // 438.2000 MHz out, 430.6000 MHz in, 10 Hz steps.
    repeater(0, {0x43, 0x82, 0x00, 0x00, 0x43, 0x06, 0x00, 0x00}, 16, "SITE A");
    repeater(1, {0x43, 0x82, 0x12, 0x50, 0x43, 0x06, 0x12, 0x50}, 3, "SITE \xD8");
    repeater(2, {0x43, 0x82, 0x25, 0x00, 0x43, 0x06, 0x25, 0x00}, 1, "UNUSED");
    repeater(3, {0x00, 0x00, 0x00, 0x00, 0x43, 0x06, 0x37, 0x50}, 1, "NO RX");
    // Zone 1 in use: repeaters 1, 2 (not in use), 3 (no frequency), 0.
    chip.put(0x01042080, {0x02, 0, 0, 0, 0, 0, 0, 0}); // the whole bitmap, as written
    std::vector<std::uint8_t> zone(0x80, 0xFF);
    zone[0] = 1;
    zone[1] = 2;
    zone[2] = 3;
    zone[3] = 0;
    std::memcpy(&zone[0x40], "NETWORK \xC4", 9);
    chip.put(0x01043000 + 0x80, zone);

    SpiNand nand(chip, noDelay);
    D878Uv2Storage storage(nand);
    storage.start();
    D878Uv2Codeplug cp(storage);

    std::array<RoamingSite, 8> sites{};
    REQUIRE(cp.roamingSites(1, sites) == 2);
    CHECK(sites[0].receiveHz == 438'212'500);
    CHECK(sites[0].transmitHz == 430'612'500);
    CHECK(sites[0].colourCode == 3);
    CHECK(sites[1].receiveHz == 438'200'000);
    CHECK(sites[1].transmitHz == 430'600'000);
    CHECK_FALSE(sites[1].colourCode.has_value());
    std::array<char, D878Uv2Codeplug::SiteNameBytes + 1> name{};
    REQUIRE(cp.roamingSiteName(1, 0, name));
    CHECK(std::string(name.data()) == "SITE Ø");
    REQUIRE(cp.roamingSiteName(1, 1, name));
    CHECK(std::string(name.data()) == "SITE A");
    CHECK_FALSE(cp.roamingSiteName(1, 2, name));
    CHECK(cp.roamingSites(0, sites) == 0);  // zone not in use
    CHECK(cp.roamingSites(64, sites) == 0); // no such zone
    std::array<RoamingSite, 1> one{};
    CHECK(cp.roamingSites(1, one) == 1);
    std::array<std::uint8_t, 4> zones{};
    REQUIRE(cp.roamingZones(zones) == 1);
    CHECK(zones[0] == 1);
    std::array<char, D878Uv2Codeplug::ZoneNameBytes + 1> zoneName{};
    REQUIRE(cp.roamingZoneName(1, zoneName));
    CHECK(std::string(zoneName.data()) == "NETWORK Ä");
    CHECK_FALSE(cp.roamingZoneName(0, zoneName));
}
