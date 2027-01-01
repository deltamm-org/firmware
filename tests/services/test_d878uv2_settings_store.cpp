// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Henri Lavikainen

#include "../drivers/fake_spi_nand.h"
#include "dmm/lib/crc32.h"
#include "dmm/services/channel_selector.h"
#include "dmm/services/d878uv2_codeplug.h"
#include "dmm/services/d878uv2_preferences.h"
#include "dmm/services/d878uv2_settings_store.h"
#include "dmm/services/d878uv2_storage.h"

#include <doctest/doctest.h>

#include <array>
#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <utility>
#include <vector>

using dmm::drivers::storage::SpiNand;
using dmm::services::Channel;
using dmm::services::ChannelSelector;
using dmm::services::CodeplugSettings;
using dmm::services::D878Uv2Codeplug;
using dmm::services::D878Uv2CodeplugWriter;
using dmm::services::D878Uv2SettingsStore;
using dmm::services::D878Uv2Storage;
using dmm::services::PowerLevel;
using dmm::services::RadioPreferences;
using dmm::services::SaveResult;
using dmm::services::SquelchMode;
using dmm::services::d878uv2::PreferencesRecordBytes;
using Record = std::array<std::uint8_t, PreferencesRecordBytes>;

namespace {

void noDelay(unsigned) {}

constexpr std::uint32_t BlockBytes = 0x20000;
constexpr std::uint32_t Settings = 0x02500000;
constexpr std::uint32_t ZoneSelections = Settings + 0x100;
constexpr std::uint32_t SettingsExtension = Settings + 0x1400;
constexpr std::uint32_t Channels = 0x00800000;
constexpr std::uint32_t Preferences = 0x0081E000;
constexpr std::uint32_t ZoneChannels = 0x01000000;

// A codeplug with general settings and five channels in zone 0; the store writes
// through the codeplug writer, as on the radio.
struct Radio
{
    FakeSpiNand chip;
    SpiNand nand{chip, noDelay};
    D878Uv2Storage storage{nand};
    D878Uv2Codeplug codeplug{storage};
    D878Uv2Codeplug writerCodeplug{storage};
    D878Uv2CodeplugWriter writer{storage, writerCodeplug};
    // The addresses of each write's pieces.
    std::vector<std::vector<std::uint32_t>> writes;
    SaveResult answer = SaveResult::Saved;
    std::function<SaveResult(std::span<const D878Uv2SettingsStore::Piece>)> writeFn =
        [this](std::span<const D878Uv2SettingsStore::Piece> pieces) {
            if (answer != SaveResult::Saved) {
                return answer;
            }
            std::vector<std::uint32_t> addresses;
            bool ok = true;
            for (const auto &p : pieces) {
                addresses.push_back(p.address);
                ok = ok && writer.write(p.address, p.data);
            }
            ok = ok && writer.finish();
            if (!ok) {
                writer.abandon();
            }
            writes.push_back(addresses);
            codeplug.forgetCopies();
            return ok ? SaveResult::Saved : SaveResult::Failed;
        };
    D878Uv2SettingsStore store{codeplug, writeFn};

    Radio()
    {
        auto markValid = [&](std::uint32_t block) {
            chip.put(block + BlockBytes - 8, {0xFF, 0xFF, 0xFF, 0xFF, 0x55, 0x55, 0xAA, 0xAA});
        };
        markValid(Settings);
        std::vector<std::uint8_t> s(0x200, 0);
        s[0x09] = 1;
        s[0x0A] = 1;
        s[0x26] = 3; // brightness 4
        s[0x30] = 24;
        s[0xBE] = 0x40; // a bit the store leaves alone
        s[0xDC] = 0;
        chip.put(Settings, s);
        chip.put(Settings + 0x1400, std::vector<std::uint8_t>(0x40, 0));
        markValid(Channels);
        std::vector<std::uint8_t> ch(5 * 0x40, 0);
        for (int i = 0; i < 5; ++i) {
            ch[i * 0x40 + 0] = 0x43; // 433.50000 MHz
            ch[i * 0x40 + 1] = 0x35;
            ch[i * 0x40 + 8] = 0x01 | 0x40; // digital, low power, a bit to keep
            ch[i * 0x40 + 9] = 1;           // receive CTCSS
            ch[i * 0x40 + 0x0B] = 9;
            ch[i * 0x40 + 0x19] = 0x80; // carrier squelch, a bit to keep
            ch[i * 0x40 + 0x1A] = 0x02; // transmit permit: a different colour code
        }
        chip.put(Channels, ch);
        // Zone 0 lists the five channels.
        markValid(ZoneChannels);
        chip.put(ZoneChannels, {0, 0, 1, 0, 2, 0, 3, 0, 4, 0, 0xFF, 0xFF});
        storage.start();
    }

    std::uint8_t byte(std::uint32_t address)
    {
        std::uint8_t b = 0;
        REQUIRE(dmm::services::readable(codeplug.read(address, std::span(&b, 1))));
        return b;
    }

    std::array<std::uint8_t, 0x40> channelBytes(std::uint16_t index)
    {
        std::array<std::uint8_t, 0x40> b{};
        REQUIRE(dmm::services::readable(codeplug.read(Channels + index * 0x40u, b)));
        return b;
    }
};

// Redoes @p r's checksum after a change.
void seal(Record &r)
{
    const std::uint32_t crc = dmm::lib::crc32(r.data(), r.size() - 4);
    for (std::size_t i = 0; i < 4; ++i) {
        r[r.size() - 4 + i] = static_cast<std::uint8_t>(crc >> (8 * i));
    }
}

Record encoded(const RadioPreferences &p)
{
    Record r{};
    dmm::services::d878uv2::encodePreferences(p, r);
    return r;
}

} // namespace

TEST_CASE("settings store: kept settings are written after a quiet time, in their places")
{
    Radio r;
    CodeplugSettings s = *r.codeplug.settings();
    s.squelchA = 4;
    s.backlightLevel = 2;
    s.backlightS = 60;
    s.gps = true;
    s.gpsSystems = 7;
    s.timeZoneMinutes = 180;
    s.batterySave = 1;
    s.maxVolume = 0;
    s.keyLock.knob = true;
    s.keyLock.autoLockMs = 30'000;
    s.roaming.zone = 2;
    s.roaming.automatic = true;
    s.sideBMain = true;
    s.dualWatch = true;
    r.store.keepSettings(s, 1000);
    CHECK(r.store.pending());
    CHECK(r.store.flush(1000 + D878Uv2SettingsStore::QuietMs - 1) == SaveResult::Unchanged);
    CHECK(r.writes.empty());
    CHECK(r.store.flush(1000 + D878Uv2SettingsStore::QuietMs) == SaveResult::Saved);
    CHECK_FALSE(r.store.pending());
    REQUIRE(r.writes.size() == 1);
    CHECK(r.writes[0] == std::vector<std::uint32_t>{Settings, SettingsExtension});

    const CodeplugSettings t = *r.codeplug.settings();
    CHECK(t.squelchA == 4);
    CHECK(t.squelchB == 1);
    CHECK(t.backlightLevel == 2);
    CHECK(t.backlightS == 60);
    CHECK(t.gps);
    CHECK(t.gpsSystems == 7);
    CHECK(t.timeZoneMinutes == 180);
    CHECK(t.batterySave == 1);
    CHECK(t.maxVolume == 0);
    CHECK(t.keyLock.knob);
    CHECK(t.keyLock.autoLockMs == 30'000);
    CHECK(t.roaming.zone == 2);
    CHECK(t.roaming.automatic);
    CHECK(t.sideBMain);
    CHECK(t.dualWatch);
    CHECK((r.byte(Settings + 0xBE) & 0x40) != 0);
}

TEST_CASE("settings store: a change restarts the quiet time; an unchanged value writes nothing")
{
    Radio r;
    CodeplugSettings s = *r.codeplug.settings();
    r.store.keepSettings(s, 0);
    s.squelchB = 5;
    r.store.keepSettings(s, 2000);
    CHECK(r.store.flush(D878Uv2SettingsStore::QuietMs) == SaveResult::Unchanged);
    CHECK(r.store.pending());
    CHECK(r.store.flush(2000 + D878Uv2SettingsStore::QuietMs) == SaveResult::Saved);
    CHECK(r.writes.size() == 1);

    r.store.keepSettings(*r.codeplug.settings(), 10'000);
    CHECK(r.store.flush(10'000 + D878Uv2SettingsStore::QuietMs) == SaveResult::Unchanged);
    CHECK(r.writes.size() == 1);
    CHECK_FALSE(r.store.pending());
}

TEST_CASE("settings store: zone, channel and preferences go out in one write, in address order")
{
    Radio r;
    const RadioPreferences p{};
    CodeplugSettings s = *r.codeplug.settings();
    s.squelchA = 2;
    // Kept in another order than the addresses.
    r.store.keepZone(true, 3, 5, 0);
    r.store.keepSettings(s, 0);
    r.store.keepPreferences(p, 0);
    r.store.keepChannel(1, {PowerLevel::High, SquelchMode::Tone}, 0);
    r.store.keepZone(false, 4, 2, 0);
    CHECK(r.store.flush(D878Uv2SettingsStore::QuietMs) == SaveResult::Saved);
    REQUIRE(r.writes.size() == 1);
    CHECK(r.writes[0] ==
        std::vector<std::uint32_t>{Channels + 0x40, Preferences, Settings, ZoneSelections + 4 * 2,
            ZoneSelections + 0x200 + 3 * 2});

    const CodeplugSettings t = *r.codeplug.settings();
    CHECK(t.zoneA == 4);
    CHECK(t.zoneB == 3);
    CHECK(t.squelchA == 2);
    CHECK(r.codeplug.zoneSelection(3, true) == 5);
    CHECK(r.codeplug.zoneSelection(4, false) == 2);
    const auto c = r.codeplug.channel(1);
    REQUIRE(c.has_value());
    CHECK(c->power == PowerLevel::High);
    CHECK(c->squelchMode == SquelchMode::Tone);
    CHECK((r.byte(Channels + 0x48) & 0x40) != 0);
    CHECK((r.byte(Channels + 0x59) & 0x80) != 0);
    CHECK(r.byte(Channels + 0x5A) == 0x02);
    CHECK(c->transmitPermit == dmm::services::TransmitPermit::OtherColourCode);
    CHECK(r.codeplug.channel(0)->power == PowerLevel::Low);
    CHECK(r.codeplug.preferences().has_value());
}

TEST_CASE("settings store: changes on several channels are kept and written together")
{
    Radio r;
    r.store.keepChannel(0, {PowerLevel::Mid, SquelchMode::Carrier}, 0);
    r.store.keepChannel(1, {PowerLevel::Turbo, SquelchMode::Tone}, 10);
    r.store.keepChannel(0, {PowerLevel::High, SquelchMode::Carrier}, 20);
    CHECK(r.writes.empty());
    CHECK(r.store.flush(20 + D878Uv2SettingsStore::QuietMs) == SaveResult::Saved);
    REQUIRE(r.writes.size() == 1);
    CHECK(r.writes[0] == std::vector<std::uint32_t>{Channels, Channels + 0x40});
    CHECK(r.codeplug.channel(0)->power == PowerLevel::High);
    CHECK(r.codeplug.channel(1)->power == PowerLevel::Turbo);
    CHECK(r.codeplug.channel(1)->squelchMode == SquelchMode::Tone);
}

TEST_CASE("settings store: a channel's values stay kept through a refused write and a channel change")
{
    Radio r;
    r.store.keepChannel(0, {PowerLevel::High, SquelchMode::Carrier}, 0);
    r.answer = SaveResult::Busy;
    CHECK(r.store.flush(D878Uv2SettingsStore::QuietMs) == SaveResult::Busy);
    r.store.keepChannel(1, {PowerLevel::Turbo, SquelchMode::Tone}, 4000);
    CHECK(r.store.flush(4000 + D878Uv2SettingsStore::QuietMs) == SaveResult::Busy);
    CHECK(r.store.pending());
    r.answer = SaveResult::Saved;
    CHECK(r.store.flush(4000 + 2 * D878Uv2SettingsStore::QuietMs) == SaveResult::Saved);
    REQUIRE(r.writes.size() == 1);
    CHECK(r.writes[0] == std::vector<std::uint32_t>{Channels, Channels + 0x40});
    CHECK(r.codeplug.channel(0)->power == PowerLevel::High);
    CHECK(r.codeplug.channel(1)->power == PowerLevel::Turbo);
    CHECK(r.codeplug.channel(1)->squelchMode == SquelchMode::Tone);
}

TEST_CASE("settings store: a channel's values stay kept through a failed write and a channel change")
{
    Radio r;
    r.store.keepChannel(0, {PowerLevel::High, SquelchMode::Carrier}, 0);
    r.answer = SaveResult::Failed;
    CHECK(r.store.flush(D878Uv2SettingsStore::QuietMs) == SaveResult::Failed);
    r.store.keepChannel(1, {PowerLevel::Turbo, SquelchMode::Carrier}, 4000);
    r.answer = SaveResult::Saved;
    CHECK(r.store.flush(4000 + D878Uv2SettingsStore::QuietMs) == SaveResult::Saved);
    REQUIRE(r.writes.size() == 1);
    CHECK(r.writes[0] == std::vector<std::uint32_t>{Channels, Channels + 0x40});
    CHECK(r.codeplug.channel(0)->power == PowerLevel::High);
    CHECK(r.codeplug.channel(1)->power == PowerLevel::Turbo);
}

TEST_CASE("settings store: a channel past the kept ones writes them at once")
{
    Radio r;
    static_assert(D878Uv2SettingsStore::MaxKeptChannels == 4);
    for (std::uint16_t i = 0; i < 4; ++i) {
        r.store.keepChannel(i, {PowerLevel::High, SquelchMode::Carrier}, i);
    }
    CHECK(r.writes.empty());
    r.store.keepChannel(4, {PowerLevel::Turbo, SquelchMode::Carrier}, 10);
    REQUIRE(r.writes.size() == 1);
    CHECK(r.writes[0].size() == 4);
    CHECK(r.store.pending());
    CHECK(r.store.flush(10 + D878Uv2SettingsStore::QuietMs) == SaveResult::Saved);
    for (std::uint16_t i = 0; i < 4; ++i) {
        CHECK(r.codeplug.channel(i)->power == PowerLevel::High);
    }
    CHECK(r.codeplug.channel(4)->power == PowerLevel::Turbo);
}

TEST_CASE("settings store: while the writer refuses, the kept channels stay and a further one is not kept")
{
    Radio r;
    for (std::uint16_t i = 0; i < 4; ++i) {
        r.store.keepChannel(i, {PowerLevel::High, SquelchMode::Carrier}, 0);
    }
    r.answer = SaveResult::Busy;
    r.store.keepChannel(4, {PowerLevel::Turbo, SquelchMode::Carrier}, 10);
    r.store.keepChannel(2, {PowerLevel::Mid, SquelchMode::Carrier}, 20);
    r.answer = SaveResult::Saved;
    CHECK(r.store.flush(20 + D878Uv2SettingsStore::QuietMs) == SaveResult::Saved);
    REQUIRE(r.writes.size() == 1);
    CHECK(r.writes[0].size() == 4);
    CHECK(r.codeplug.channel(2)->power == PowerLevel::Mid);
    CHECK(r.codeplug.channel(3)->power == PowerLevel::High);
    CHECK(r.codeplug.channel(4)->power == PowerLevel::Low);
}

TEST_CASE("settings store: a write refused while the PC programs is tried again later")
{
    Radio r;
    CodeplugSettings s = *r.codeplug.settings();
    s.squelchA = 5;
    r.store.keepSettings(s, 0);
    r.answer = SaveResult::Busy;
    for (unsigned i = 1; i <= D878Uv2SettingsStore::MaxFailures + 2; ++i) {
        CHECK(r.store.flush(i * D878Uv2SettingsStore::QuietMs) == SaveResult::Busy);
    }
    CHECK(r.store.pending());
    r.answer = SaveResult::Saved;
    const std::uint32_t last = (D878Uv2SettingsStore::MaxFailures + 2) * D878Uv2SettingsStore::QuietMs;
    CHECK(r.store.flush(last + 1) == SaveResult::Unchanged);
    CHECK(r.store.flush(last + D878Uv2SettingsStore::QuietMs) == SaveResult::Saved);
    CHECK(r.codeplug.settings()->squelchA == 5);
}

TEST_CASE("settings store: failed writes are retried, then dropped")
{
    Radio r;
    CodeplugSettings s = *r.codeplug.settings();
    s.squelchA = 5;
    r.store.keepSettings(s, 0);
    r.answer = SaveResult::Failed;
    std::uint32_t now = 0;
    for (unsigned i = 0; i < D878Uv2SettingsStore::MaxFailures; ++i) {
        now += D878Uv2SettingsStore::QuietMs;
        CHECK(r.store.flush(now) == SaveResult::Failed);
    }
    CHECK_FALSE(r.store.pending());
    r.answer = SaveResult::Saved;
    CHECK(r.store.flush(now + D878Uv2SettingsStore::QuietMs) == SaveResult::Unchanged);
    CHECK(r.codeplug.settings()->squelchA == 1);
}

TEST_CASE("settings store: kept channel values until written")
{
    Radio r;
    CHECK_FALSE(r.store.keptChannel(1).has_value());
    r.store.keepChannel(1, {PowerLevel::High, SquelchMode::Tone}, 0);
    REQUIRE(r.store.keptChannel(1).has_value());
    CHECK(r.store.keptChannel(1)->power == PowerLevel::High);
    CHECK(r.store.keptChannel(1)->squelchMode == SquelchMode::Tone);
    CHECK_FALSE(r.store.keptChannel(0).has_value());
    r.answer = SaveResult::Busy;
    CHECK(r.store.flush(D878Uv2SettingsStore::QuietMs) == SaveResult::Busy);
    CHECK(r.store.keptChannel(1)->power == PowerLevel::High);
    r.answer = SaveResult::Saved;
    CHECK(r.store.flush(2 * D878Uv2SettingsStore::QuietMs) == SaveResult::Saved);
    CHECK_FALSE(r.store.keptChannel(1).has_value());
    CHECK(r.codeplug.channel(1)->power == PowerLevel::High);
}

TEST_CASE("settings store: every squelch mode is written as the codeplug holds it and read back")
{
    struct Case
    {
        SquelchMode mode;
        std::uint8_t stored;
    };
    constexpr Case Cases[] = {{SquelchMode::Carrier, 0}, {SquelchMode::Tone, 1}, {SquelchMode::Signalling, 2},
        {SquelchMode::ToneAndSignalling, 3}, {SquelchMode::ToneOrSignalling, 4}};
    for (const Case &c : Cases) {
        CAPTURE(c.stored);
        Radio r;
        // Another mode than the one written, and the bits around it.
        r.chip.put(Channels + 0x40 + 0x19, {static_cast<std::uint8_t>(0x80 | ((c.stored + 1) % 5) << 4 | 0x05)});
        const auto before = r.channelBytes(1);
        r.store.keepChannel(1, {std::nullopt, c.mode}, 0);
        CHECK(r.store.flush(D878Uv2SettingsStore::QuietMs) == SaveResult::Saved);
        auto expected = before;
        expected[0x19] = static_cast<std::uint8_t>(0x80 | c.stored << 4 | 0x05);
        CHECK(r.channelBytes(1) == expected);
        CHECK(r.codeplug.channel(1)->squelchMode == c.mode);
    }
}

TEST_CASE("settings store: a power change leaves the channel's squelch mode and other bytes as they are")
{
    // Each stored mode, the unused ones too, and a tone mode on a channel
    // with no receive tone.
    for (std::uint8_t stored = 0; stored < 8; ++stored) {
        for (const std::uint8_t receiveTone : {std::uint8_t{1}, std::uint8_t{0}}) {
            CAPTURE(stored);
            CAPTURE(receiveTone);
            Radio r;
            r.chip.put(Channels + 0x40 + 9, {receiveTone});
            r.chip.put(Channels + 0x40 + 0x19, {static_cast<std::uint8_t>(0x80 | stored << 4 | 0x05)});
            const auto before = r.channelBytes(1);
            r.store.keepChannel(1, {PowerLevel::Turbo, std::nullopt}, 0);
            CHECK(r.store.flush(D878Uv2SettingsStore::QuietMs) == SaveResult::Saved);
            auto expected = before;
            expected[8] = static_cast<std::uint8_t>(expected[8] | 3 << 2);
            CHECK(r.channelBytes(1) == expected);
            CHECK(r.codeplug.channel(1)->power == PowerLevel::Turbo);
        }
    }
}

TEST_CASE("settings store: a channel's Latin-1 name is written back as it was")
{
    Radio r;
    r.chip.put(Channels + 0x40 + 0x23, {'S', 0xE4, 0xE4, ' ', 0xC5, 0});
    const auto before = r.channelBytes(1);
    REQUIRE(std::string(r.codeplug.channel(1)->name) == "Sää Å");
    r.store.keepChannel(1, {PowerLevel::Turbo, std::nullopt}, 0);
    CHECK(r.store.flush(D878Uv2SettingsStore::QuietMs) == SaveResult::Saved);
    auto expected = before;
    expected[8] = static_cast<std::uint8_t>(expected[8] | 3 << 2);
    CHECK(r.channelBytes(1) == expected);
    CHECK(std::string(r.codeplug.channel(1)->name) == "Sää Å");
}

TEST_CASE("settings store: a squelch mode change leaves the channel's power as it is")
{
    Radio r;
    r.chip.put(Channels + 0x40 + 8, {0x01 | 0x40 | 2 << 2}); // high power
    const auto before = r.channelBytes(1);
    r.store.keepChannel(1, {std::nullopt, SquelchMode::Tone}, 0);
    CHECK(r.store.flush(D878Uv2SettingsStore::QuietMs) == SaveResult::Saved);
    auto expected = before;
    expected[0x19] = 0x80 | 1 << 4;
    CHECK(r.channelBytes(1) == expected);
    CHECK(r.codeplug.channel(1)->power == PowerLevel::High);
}

namespace {

// A general setting held outside the radio's range: the bytes put in the
// codeplug, the byte to look at, a change of that setting on the radio and
// the byte the change gives.
struct OutOfRange
{
    const char *name;
    std::vector<std::pair<std::uint32_t, std::uint8_t>> put;
    std::uint32_t address;
    std::function<void(CodeplugSettings &)> change;
    std::uint8_t written;
};

std::vector<OutOfRange> outOfRangeCases()
{
    return {
        {"squelch A", {{Settings + 0x09, 9}}, Settings + 0x09, [](CodeplugSettings &s) { s.squelchA = 4; }, 4},
        {"squelch B", {{Settings + 0x0A, 9}}, Settings + 0x0A, [](CodeplugSettings &s) { s.squelchB = 0; }, 0},
        {"auto key lock", {{Settings + 0x02, 2}, {Settings + 0x37, 3}}, Settings + 0x02,
            [](CodeplugSettings &s) { s.keyLock.autoLockMs = 0; }, 0},
        {"menu exit time", {{Settings + 0x02, 1}, {Settings + 0x37, 15}}, Settings + 0x37,
            [](CodeplugSettings &s) { s.keyLock.autoLockMs = 10'000; }, 1},
        {"battery save", {{Settings + 0x0B, 5}}, Settings + 0x0B, [](CodeplugSettings &s) { s.batterySave = 2; }, 2},
        {"maximum volume", {{Settings + 0x3B, 12}}, Settings + 0x3B, [](CodeplugSettings &s) { s.maxVolume = 4; }, 4},
        {"brightness", {{Settings + 0x26, 7}}, Settings + 0x26, [](CodeplugSettings &s) { s.backlightLevel = 2; }, 1},
        {"backlight time", {{Settings + 0x27, 20}}, Settings + 0x27, [](CodeplugSettings &s) { s.backlightS = 60; }, 7},
        {"GPS", {{Settings + 0x28, 2}}, Settings + 0x28, [](CodeplugSettings &s) { s.gps = false; }, 0},
        {"time zone", {{Settings + 0x30, 60}}, Settings + 0x30, [](CodeplugSettings &s) { s.timeZoneMinutes = 60; },
            26},
        {"roaming zone", {{Settings + 0xDC, 0x80}}, Settings + 0xDC, [](CodeplugSettings &s) { s.roaming.zone = 3; },
            3},
        {"auto roaming", {{Settings + 0xE7, 2}}, Settings + 0xE7,
            [](CodeplugSettings &s) { s.roaming.automatic = true; }, 1},
        {"main side", {{Settings + 0x2C, 2}}, Settings + 0x2C, [](CodeplugSettings &s) { s.sideBMain = false; }, 0},
        {"dual watch", {{Settings + 0x2D, 3}}, Settings + 0x2D, [](CodeplugSettings &s) { s.dualWatch = false; }, 0},
        {"GPS systems", {{SettingsExtension + 0x35, 9}}, SettingsExtension + 0x35,
            [](CodeplugSettings &s) { s.gpsSystems = 7; }, 6},
    };
}

} // namespace

TEST_CASE("settings store: a general setting outside the radio's range stays as it is when another one changes")
{
    for (const OutOfRange &c : outOfRangeCases()) {
        INFO(std::string(c.name));
        Radio r;
        for (const auto &[address, value] : c.put) {
            r.chip.put(address, {value});
        }
        const std::uint8_t before = r.byte(c.address);
        CodeplugSettings s = *r.codeplug.settings();
        s.keyLock.knob = true;
        r.store.keepSettings(s, 0);
        CHECK(r.store.flush(D878Uv2SettingsStore::QuietMs) == SaveResult::Saved);
        CHECK(r.codeplug.settings()->keyLock.knob);
        CHECK(r.byte(c.address) == before);
        for (const auto &[address, value] : c.put) {
            CHECK(r.byte(address) == value);
        }
    }
}

TEST_CASE("settings store: a general setting outside the radio's range is written in range when it changes")
{
    for (const OutOfRange &c : outOfRangeCases()) {
        INFO(std::string(c.name));
        Radio r;
        for (const auto &[address, value] : c.put) {
            r.chip.put(address, {value});
        }
        CodeplugSettings s = *r.codeplug.settings();
        c.change(s);
        r.store.keepSettings(s, 0);
        CHECK(r.store.flush(D878Uv2SettingsStore::QuietMs) == SaveResult::Saved);
        CHECK(r.byte(c.address) == c.written);
    }
}

TEST_CASE("settings store: a GPS systems change leaves the rest of the extended settings as they are")
{
    Radio r;
    std::vector<std::uint8_t> e(0x44);
    for (std::size_t i = 0; i < e.size(); ++i) {
        e[i] = static_cast<std::uint8_t>(0xA5 ^ i);
    }
    e[0x35] = 1;
    e[0x43] = 9; // a microphone level outside the radio's range
    r.chip.put(SettingsExtension, e);
    CodeplugSettings s = *r.codeplug.settings();
    s.gpsSystems = 5;
    r.store.keepSettings(s, 0);
    CHECK(r.store.flush(D878Uv2SettingsStore::QuietMs) == SaveResult::Saved);
    REQUIRE(r.writes.size() == 1);
    CHECK(r.writes[0] == std::vector<std::uint32_t>{SettingsExtension});
    e[0x35] = 4;
    for (std::size_t i = 0; i < e.size(); ++i) {
        CAPTURE(i);
        CHECK(r.byte(SettingsExtension + static_cast<std::uint32_t>(i)) == e[i]);
    }
}

TEST_CASE("settings store: GPS systems not read at start-up are written only once chosen on the radio")
{
    Radio r;
    r.chip.put(SettingsExtension + 0x35, {4});
    CodeplugSettings s = *r.codeplug.settings();
    CHECK(s.gpsSystemsRead);
    // As if the extended settings could not be read: the default systems.
    s.gpsSystemsRead = false;
    s.gpsSystems = CodeplugSettings{}.gpsSystems;
    s.squelchA = 4;
    r.store.keepSettings(s, 0);
    CHECK(r.store.flush(D878Uv2SettingsStore::QuietMs) == SaveResult::Saved);
    REQUIRE(r.writes.size() == 1);
    CHECK(r.writes[0] == std::vector<std::uint32_t>{Settings});
    CHECK(r.byte(SettingsExtension + 0x35) == 4);
    CHECK(r.codeplug.settings()->squelchA == 4);

    // Chosen in the menu.
    s.gpsSystemsRead = true;
    r.store.keepSettings(s, 10'000);
    CHECK(r.store.flush(10'000 + D878Uv2SettingsStore::QuietMs) == SaveResult::Saved);
    CHECK(r.byte(SettingsExtension + 0x35) == 2);
}

TEST_CASE("settings store: a channel's unused squelch mode stays as it is unless changed")
{
    for (std::uint8_t stored = 5; stored < 8; ++stored) {
        CAPTURE(stored);
        Radio r;
        const auto mode = static_cast<std::uint8_t>(0x80 | stored << 4 | 0x05);
        r.chip.put(Channels + 0x40 + 0x19, {mode});
        REQUIRE(r.codeplug.channel(1)->squelchMode == SquelchMode::Tone);
        // The mode chosen again as it reads, then the power changed.
        r.store.keepChannel(1, {std::nullopt, SquelchMode::Tone}, 0);
        CHECK(r.store.flush(D878Uv2SettingsStore::QuietMs) == SaveResult::Unchanged);
        r.store.keepChannel(1, {PowerLevel::High, SquelchMode::Tone}, 10'000);
        CHECK(r.store.flush(10'000 + D878Uv2SettingsStore::QuietMs) == SaveResult::Saved);
        CHECK(r.byte(Channels + 0x59) == mode);
        CHECK(r.codeplug.channel(1)->power == PowerLevel::High);

        r.store.keepChannel(1, {std::nullopt, SquelchMode::Carrier}, 20'000);
        CHECK(r.store.flush(20'000 + D878Uv2SettingsStore::QuietMs) == SaveResult::Saved);
        CHECK(r.byte(Channels + 0x59) == 0x85);
    }
}

TEST_CASE("settings store: a channel's power and squelch mode changed one after the other are both kept")
{
    Radio r;
    r.store.keepChannel(1, {PowerLevel::Mid, std::nullopt}, 0);
    CHECK_FALSE(r.store.keptChannel(1)->squelchMode.has_value());
    r.store.keepChannel(1, {std::nullopt, SquelchMode::ToneOrSignalling}, 10);
    CHECK(r.store.keptChannel(1)->power == PowerLevel::Mid);
    CHECK(r.store.keptChannel(1)->squelchMode == SquelchMode::ToneOrSignalling);
    CHECK(r.store.flush(10 + D878Uv2SettingsStore::QuietMs) == SaveResult::Saved);
    REQUIRE(r.writes.size() == 1);
    CHECK(r.codeplug.channel(1)->power == PowerLevel::Mid);
    CHECK(r.codeplug.channel(1)->squelchMode == SquelchMode::ToneOrSignalling);
}

namespace {

// The channel selector as the ui sets it up: each channel it loads takes
// the store's kept values; a change is made on the channel and kept.
struct Working
{
    Radio &r;
    std::function<void(std::uint16_t, Channel &)> take = [this](std::uint16_t index, Channel &c) {
        if (const auto kept = r.store.keptChannel(index)) {
            c.power = kept->power.value_or(c.power);
            c.squelchMode = kept->squelchMode.value_or(c.squelchMode);
        }
    };
    ChannelSelector sel{r.codeplug};

    explicit Working(Radio &radio)
        : r(radio)
    {
        sel.setAdjust(take);
        REQUIRE(sel.load());
    }

    void change(PowerLevel power, SquelchMode squelch, std::uint32_t nowMs)
    {
        sel.setPower(power);
        sel.setSquelchMode(squelch);
        r.store.keepChannel(sel.channelIndex(), {power, squelch}, nowMs);
    }
};

} // namespace

TEST_CASE("settings store: back on a channel changed while writes are refused, its kept values are in use")
{
    Radio r;
    Working w(r);
    REQUIRE(w.sel.channelIndex() == 0);
    w.change(PowerLevel::High, SquelchMode::Tone, 0);
    r.answer = SaveResult::Busy;
    CHECK(r.store.flush(D878Uv2SettingsStore::QuietMs) == SaveResult::Busy);
    REQUIRE(w.sel.step(1));
    w.change(PowerLevel::Turbo, SquelchMode::Tone, 4000);
    CHECK(r.store.flush(4000 + D878Uv2SettingsStore::QuietMs) == SaveResult::Busy);
    REQUIRE(w.sel.step(-1));
    CHECK(w.sel.current()->power == PowerLevel::High);
    CHECK(w.sel.current()->squelchMode == SquelchMode::Tone);
    CHECK(r.codeplug.channel(0)->power == PowerLevel::Low);
    REQUIRE(w.sel.step(1));
    CHECK(w.sel.current()->power == PowerLevel::Turbo);

    r.answer = SaveResult::Saved;
    CHECK(r.store.flush(4000 + 2 * D878Uv2SettingsStore::QuietMs) == SaveResult::Saved);
    REQUIRE(w.sel.step(-1));
    CHECK(w.sel.current()->power == PowerLevel::High);
    CHECK(w.sel.current()->squelchMode == SquelchMode::Tone);
}

TEST_CASE("settings store: back on a channel within the quiet time, its kept values are in use")
{
    Radio r;
    Working w(r);
    w.change(PowerLevel::Mid, SquelchMode::Tone, 0);
    REQUIRE(w.sel.step(1));
    w.change(PowerLevel::High, SquelchMode::Carrier, 500);
    REQUIRE(w.sel.step(-1));
    CHECK(r.writes.empty());
    CHECK(w.sel.current()->power == PowerLevel::Mid);
    CHECK(w.sel.current()->squelchMode == SquelchMode::Tone);
    REQUIRE(w.sel.step(1));
    CHECK(w.sel.current()->power == PowerLevel::High);
    CHECK(w.sel.current()->squelchMode == SquelchMode::Carrier);
}

TEST_CASE("preferences record: round trip, and none in an erased codeplug")
{
    Radio r;
    CHECK_FALSE(r.codeplug.preferences().has_value());
    const Record e = encoded(RadioPreferences{});
    CHECK(e[0] == 'D');
    CHECK(e[3] == 'R');
    CHECK(e[4] == 1);
    CHECK(e[5] <= dmm::services::d878uv2::PreferencesFieldBytes);
    CHECK(e[e.size() - 5] == 0xFF);
    CHECK(dmm::services::d878uv2::decodePreferences(e).has_value());
}

TEST_CASE("preferences record: a damaged record, or another mark or version, counts as none")
{
    const RadioPreferences p{};
    Record r = encoded(p);
    r[6] ^= 1;
    CHECK_FALSE(dmm::services::d878uv2::decodePreferences(r).has_value());

    r = encoded(p);
    r[0] = 'X';
    seal(r);
    CHECK_FALSE(dmm::services::d878uv2::decodePreferences(r).has_value());

    r = encoded(p);
    r[4] = 2;
    seal(r);
    CHECK_FALSE(dmm::services::d878uv2::decodePreferences(r).has_value());

    r = encoded(p);
    r[5] = static_cast<std::uint8_t>(dmm::services::d878uv2::PreferencesFieldBytes + 1);
    seal(r);
    CHECK_FALSE(dmm::services::d878uv2::decodePreferences(r).has_value());
}

TEST_CASE("preferences record: a record from a later version with more field bytes is read")
{
    Record r = encoded(RadioPreferences{});
    r[5] = 20;
    r[6] = 0x12;
    seal(r);
    CHECK(dmm::services::d878uv2::decodePreferences(r).has_value());
}

TEST_CASE("preferences record: the home screen layout round trip")
{
    using dmm::services::HomeLayout;
    RadioPreferences p;
    p.home.top = HomeLayout::Top::Number;
    p.home.clock = false;
    p.home.big = HomeLayout::Big::Zone;
    p.home.middle = HomeLayout::Middle::Signal;
    p.home.beside = HomeLayout::Beside::Volume;
    p.home.bottom = HomeLayout::Bottom::Position;
    const auto q = dmm::services::d878uv2::decodePreferences(encoded(p));
    REQUIRE(q.has_value());
    CHECK(q->home == p.home);

    p.home.beside = HomeLayout::Beside::None;
    const auto none = dmm::services::d878uv2::decodePreferences(encoded(p));
    REQUIRE(none.has_value());
    CHECK(none->home.beside == HomeLayout::Beside::None);
}

TEST_CASE("preferences record: the menu's help text round trip, shown by default")
{
    RadioPreferences p;
    CHECK(p.menuHelp);
    p.menuHelp = false;
    const auto q = dmm::services::d878uv2::decodePreferences(encoded(p));
    REQUIRE(q.has_value());
    CHECK(!q->menuHelp);

    // A record from before the field (the home screen's six bytes only)
    // shows it.
    Record r = encoded(p);
    r[5] = 6;
    seal(r);
    const auto old = dmm::services::d878uv2::decodePreferences(r);
    REQUIRE(old.has_value());
    CHECK(old->menuHelp);
    CHECK(old->home == p.home);
}

TEST_CASE("preferences record: Up and Down's use round trip, zones by default")
{
    using dmm::services::HomeUpDown;
    RadioPreferences p;
    CHECK(p.upDown == HomeUpDown::Zone);
    for (const HomeUpDown u : {HomeUpDown::Channel, HomeUpDown::Off, HomeUpDown::Zone}) {
        p.upDown = u;
        const auto q = dmm::services::d878uv2::decodePreferences(encoded(p));
        REQUIRE(q.has_value());
        CHECK(q->upDown == u);
    }

    // A record from before the field (up to the help text) and a value
    // out of range give zones.
    p.upDown = HomeUpDown::Off;
    p.menuHelp = false;
    Record r = encoded(p);
    r[5] = 7;
    seal(r);
    auto old = dmm::services::d878uv2::decodePreferences(r);
    REQUIRE(old.has_value());
    CHECK(old->upDown == HomeUpDown::Zone);
    CHECK(!old->menuHelp);
    r = encoded(p);
    r[13] = static_cast<std::uint8_t>(HomeUpDown::Count);
    seal(r);
    old = dmm::services::d878uv2::decodePreferences(r);
    REQUIRE(old.has_value());
    CHECK(old->upDown == HomeUpDown::Zone);
}

TEST_CASE("preferences record: a record without the home screen bytes gives the default layout")
{
    using dmm::services::HomeLayout;
    RadioPreferences p;
    p.home.big = HomeLayout::Big::Contact;
    p.home.clock = false;
    // A record from before the layout: no field bytes.
    Record r = encoded(p);
    r[5] = 0;
    seal(r);
    auto q = dmm::services::d878uv2::decodePreferences(r);
    REQUIRE(q.has_value());
    CHECK(q->home == HomeLayout{});

    // Values out of range read as their defaults, one by one.
    r = encoded(p);
    r[6] = static_cast<std::uint8_t>(HomeLayout::Top::Count);
    r[7] = 2;
    r[8] = 0xFF;
    seal(r);
    q = dmm::services::d878uv2::decodePreferences(r);
    REQUIRE(q.has_value());
    CHECK(q->home.top == HomeLayout{}.top);
    CHECK(q->home.clock == HomeLayout{}.clock);
    CHECK(q->home.big == HomeLayout{}.big);
    CHECK(q->home.middle == p.home.middle);
}

TEST_CASE("preferences record: the speaker amplifier round trip, for sound only by default")
{
    RadioPreferences p;
    CHECK_FALSE(p.keepAmplifier);
    p.keepAmplifier = true;
    const auto q = dmm::services::d878uv2::decodePreferences(encoded(p));
    REQUIRE(q.has_value());
    CHECK(q->keepAmplifier);

    // A record from before the field (up to Up and Down's use) and a value
    // out of range leave it off.
    Record r = encoded(p);
    r[5] = 8;
    seal(r);
    auto old = dmm::services::d878uv2::decodePreferences(r);
    REQUIRE(old.has_value());
    CHECK_FALSE(old->keepAmplifier);
    r = encoded(p);
    r[14] = 2;
    seal(r);
    old = dmm::services::d878uv2::decodePreferences(r);
    REQUIRE(old.has_value());
    CHECK_FALSE(old->keepAmplifier);
}

TEST_CASE("preferences record: the all-round volume round trip, on by default")
{
    RadioPreferences p;
    CHECK(p.allRoundVolume);
    p.allRoundVolume = false;
    const auto q = dmm::services::d878uv2::decodePreferences(encoded(p));
    REQUIRE(q.has_value());
    CHECK_FALSE(q->allRoundVolume);

    // A record from before the field (up to the speaker amplifier) has it on.
    Record r = encoded(p);
    r[5] = 9;
    seal(r);
    const auto old = dmm::services::d878uv2::decodePreferences(r);
    REQUIRE(old.has_value());
    CHECK(old->allRoundVolume);
}

TEST_CASE("preferences record: the microphone gains, or none to follow the codeplug")
{
    RadioPreferences p;
    auto q = dmm::services::d878uv2::decodePreferences(encoded(p));
    REQUIRE(q.has_value());
    CHECK_FALSE(q->dmrMicGainDb.has_value());
    CHECK_FALSE(q->fmMicGainDb.has_value());

    p.dmrMicGainDb = 0;
    p.fmMicGainDb = 24;
    Record r = encoded(p);
    q = dmm::services::d878uv2::decodePreferences(r);
    REQUIRE(q.has_value());
    CHECK(q->dmrMicGainDb == std::optional<std::uint8_t>(0));
    CHECK(q->fmMicGainDb == std::optional<std::uint8_t>(24));

    // A record from before the fields: the codeplug's levels, the fields
    // before them kept.
    p.home.big = dmm::services::HomeLayout::Big::Zone;
    r = encoded(p);
    r[5] = 10;
    seal(r);
    q = dmm::services::d878uv2::decodePreferences(r);
    REQUIRE(q.has_value());
    CHECK_FALSE(q->dmrMicGainDb.has_value());
    CHECK_FALSE(q->fmMicGainDb.has_value());
    CHECK(q->home.big == dmm::services::HomeLayout::Big::Zone);

    // Out of range: beyond each one's top.
    p.dmrMicGainDb = 30;
    r = encoded(p);
    r[6 + 10] = 31;
    r[6 + 11] = 25;
    seal(r);
    q = dmm::services::d878uv2::decodePreferences(r);
    REQUIRE(q.has_value());
    CHECK_FALSE(q->dmrMicGainDb.has_value());
    CHECK_FALSE(q->fmMicGainDb.has_value());
}
