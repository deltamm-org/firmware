// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Tommi Tauriainen

#include "dmm/services/channel_selector.h"

#include <doctest/doctest.h>

#include <cstring>
#include <map>
#include <string>
#include <vector>

using dmm::services::Channel;
using dmm::services::ChannelSelector;
using dmm::services::CodeplugSettings;
using dmm::services::CodeplugSource;

namespace {

class FakeCodeplug final : public CodeplugSource
{
public:
    std::optional<CodeplugSettings> settings() override { return s; }
    std::optional<dmm::services::RadioPreferences> preferences() override { return std::nullopt; }
    std::optional<Channel> channel(std::uint16_t index) override
    {
        const auto it = channels.find(index);
        if (it == channels.end()) {
            return std::nullopt;
        }
        return it->second;
    }
    std::optional<Channel> vfo(bool sideB) override { return sideB ? vfoB : vfoA; }
    bool zoneInUse(std::uint8_t zone) override { return zones.count(zone) != 0; }
    std::size_t zonesInUse(std::span<std::uint8_t> out) override
    {
        std::size_t n = 0;
        for (const auto &z : zones) {
            out[n++] = z.first;
        }
        return n;
    }
    bool zoneName(std::uint8_t zone, std::span<char, ZoneNameBytes + 1> name) override
    {
        std::strncpy(name.data(), names[zone].c_str(), ZoneNameBytes);
        name[ZoneNameBytes] = '\0';
        return true;
    }
    std::size_t zoneChannels(std::uint8_t zone, std::span<std::uint16_t> out) override
    {
        const auto &list = zones[zone];
        for (std::size_t i = 0; i < list.size(); ++i) {
            out[i] = list[i];
        }
        return list.size();
    }
    bool contactName(std::uint32_t, bool, std::span<char, ContactNameBytes + 1>) override { return false; }
    std::size_t receiveGroups(std::uint8_t, std::span<std::uint32_t>) override { return 0; }
    bool dmrUser(std::uint32_t, DmrUser &) override { return false; }
    std::size_t roamingSites(std::uint8_t, std::span<dmm::services::RoamingSite>) override { return 0; }
    bool roamingSiteName(std::uint8_t, std::size_t, std::span<char, SiteNameBytes + 1>) override { return false; }
    std::size_t roamingZones(std::span<std::uint8_t>) override { return 0; }
    bool roamingZoneName(std::uint8_t, std::span<char, ZoneNameBytes + 1>) override { return false; }
    std::uint16_t zoneSelection(std::uint8_t zone, bool sideB) override
    {
        const auto it = (sideB ? selectionB : selectionA).find(zone);
        return it == (sideB ? selectionB : selectionA).end() ? NoChannel : it->second;
    }

    void addChannel(std::uint16_t index, std::uint32_t hz, const char *name)
    {
        Channel c;
        c.receiveHz = c.transmitHz = hz;
        std::strncpy(c.name, name, Channel::NameBytes);
        channels[index] = c;
    }

    CodeplugSettings s;
    std::map<std::uint16_t, Channel> channels;
    std::map<std::uint8_t, std::vector<std::uint16_t>> zones;
    std::map<std::uint8_t, std::string> names;
    std::map<std::uint8_t, std::uint16_t> selectionA, selectionB;
    std::optional<Channel> vfoA, vfoB;
};

// Zone 0 "Local" holds channels 10, 11, 12; zone 3 "Far" holds 20.
FakeCodeplug sample()
{
    FakeCodeplug cp;
    cp.addChannel(10, 145'500'000, "S20");
    cp.addChannel(11, 145'600'000, "RPT");
    cp.addChannel(12, 433'500'000, "UHF");
    cp.addChannel(20, 438'000'000, "FAR");
    cp.zones[0] = {10, 11, 12};
    cp.zones[3] = {20};
    cp.names[0] = "Local";
    cp.names[3] = "Far";
    cp.selectionA[0] = 1;
    return cp;
}

std::string name(const ChannelSelector &sel)
{
    return sel.current() ? sel.current()->name : "";
}

} // namespace

TEST_CASE("starts on the main side's zone and its last channel")
{
    FakeCodeplug cp = sample();
    ChannelSelector sel(cp);
    REQUIRE(sel.load());
    CHECK_FALSE(sel.vfoMode());
    CHECK(std::string(sel.zoneName()) == "Local");
    CHECK(name(sel) == "RPT");
    CHECK(sel.position() == 2);
    CHECK(sel.zoneSize() == 3);
}

TEST_CASE("the other side's selector starts on that side's zone and channel")
{
    FakeCodeplug cp = sample();
    cp.s.zoneB = 3;
    ChannelSelector other(cp, ChannelSelector::Role::Other);
    REQUIRE(other.load());
    CHECK(other.sideB());
    CHECK(std::string(other.zoneName()) == "Far");
    CHECK(name(other) == "FAR");

    // With side B main, the other side is A.
    cp.s.sideBMain = true;
    cp.selectionA[0] = 2;
    ChannelSelector a(cp, ChannelSelector::Role::Other);
    REQUIRE(a.load());
    CHECK_FALSE(a.sideB());
    CHECK(name(a) == "UHF");
    ChannelSelector b(cp);
    REQUIRE(b.load());
    CHECK(b.sideB());
    CHECK(name(b) == "FAR");
}

TEST_CASE("settings taken from the other side's selector keep the side and its channel")
{
    FakeCodeplug cp = sample();
    ChannelSelector main(cp);
    ChannelSelector other(cp, ChannelSelector::Role::Other);
    REQUIRE(main.load());
    REQUIRE(other.load());
    main.setSquelch(5);
    other.takeSettings(main.settings());
    CHECK(other.settings().squelchA == 5);
    CHECK(other.sideB());
    CHECK(other.squelch() == other.settings().squelchB);
    CHECK(name(other) == "S20");
}

TEST_CASE("the channel in use has its codeplug index, none in VFO mode")
{
    FakeCodeplug cp = sample();
    ChannelSelector sel(cp);
    REQUIRE(sel.load());
    CHECK_FALSE(sel.sideB());
    CHECK(sel.channelIndex() == 11);
    REQUIRE(sel.step(1));
    CHECK(sel.channelIndex() == 12);
    sel.tune(145'000'000);
    CHECK(sel.channelIndex() == CodeplugSource::NoChannel);
}

TEST_CASE("the last selection is a position in the zone's list")
{
    FakeCodeplug cp = sample();
    cp.zones[0] = {12, 0, 10, 11};
    cp.addChannel(0, 145'000'000, "ZERO");
    cp.selectionA[0] = 0;
    ChannelSelector sel(cp);
    REQUIRE(sel.load());
    CHECK(name(sel) == "UHF");

    cp.selectionA[0] = 9;
    ChannelSelector beyond(cp);
    REQUIRE(beyond.load());
    CHECK(name(beyond) == "UHF");
}

TEST_CASE("channels step and wrap within the zone, skipping unreadable ones")
{
    FakeCodeplug cp = sample();
    ChannelSelector sel(cp);
    REQUIRE(sel.load());
    REQUIRE(sel.step(1));
    CHECK(name(sel) == "UHF");
    REQUIRE(sel.step(1));
    CHECK(name(sel) == "S20"); // wrapped
    REQUIRE(sel.step(-1));
    CHECK(name(sel) == "UHF");
    REQUIRE(sel.step(-2));
    CHECK(name(sel) == "S20");
    cp.channels.erase(11); // now unreadable
    REQUIRE(sel.step(1));
    CHECK(name(sel) == "UHF");
}

TEST_CASE("zones step to the next one in use, both ways")
{
    FakeCodeplug cp = sample();
    ChannelSelector sel(cp);
    REQUIRE(sel.load());
    REQUIRE(sel.stepZone(1));
    CHECK(sel.zone() == 3);
    CHECK(name(sel) == "FAR");
    REQUIRE(sel.stepZone(1));
    CHECK(sel.zone() == 0); // wrapped round
    REQUIRE(sel.stepZone(-1));
    CHECK(sel.zone() == 3);
    CHECK_FALSE(sel.selectZone(1));
    CHECK(sel.zone() == 3);
    std::uint8_t used[8];
    REQUIRE(sel.zones(used) == 2);
    CHECK(used[1] == 3);
    char label[ChannelSelector::NameBytes];
    sel.zoneLabel(3, label);
    CHECK(std::string(label) == "Far");
}

TEST_CASE("a zone with no readable channel is not taken")
{
    FakeCodeplug cp = sample();
    cp.zones[5] = {100, 101}; // channels no longer in the codeplug
    cp.zones[6] = {};
    ChannelSelector sel(cp);
    REQUIRE(sel.load());
    sel.setPower(dmm::services::PowerLevel::Turbo);
    for (const std::uint8_t zone : {std::uint8_t{5}, std::uint8_t{6}}) {
        CHECK_FALSE(sel.selectZone(zone));
        CHECK(sel.zone() == 0);
        CHECK(std::string(sel.zoneName()) == "Local");
        CHECK(sel.zoneSize() == 3);
        CHECK(sel.position() == 2);
        CHECK(sel.channelIndex() == 11);
        CHECK(name(sel) == "RPT");
        CHECK(sel.current()->power == dmm::services::PowerLevel::Turbo); // not loaded again
    }
    REQUIRE(sel.step(1)); // on in the zone still in use
    CHECK(name(sel) == "UHF");
    REQUIRE(sel.stepZone(2)); // to zone 3 and round, past the others
    CHECK(sel.zone() == 0);
}

TEST_CASE("the VFO stays in use when no memory channel can be read")
{
    FakeCodeplug cp = sample();
    cp.vfoA = Channel{};
    cp.zones[5] = {100, 101};
    ChannelSelector sel(cp);
    REQUIRE(sel.load());
    sel.tune(145'450'000);
    CHECK_FALSE(sel.selectZone(5));
    CHECK(sel.zone() == 0);
    CHECK(sel.vfoMode());
    REQUIRE(sel.selectZone(3)); // for the way back
    CHECK(sel.vfoMode());
    CHECK(sel.current()->receiveHz == 145'450'000);
    cp.channels.erase(20);
    CHECK_FALSE(sel.memoryMode());
    CHECK(sel.vfoMode());
    REQUIRE(sel.current());
    CHECK(sel.current()->receiveHz == 145'450'000);
    cp.addChannel(20, 438'000'000, "FAR");
    REQUIRE(sel.memoryMode());
    CHECK_FALSE(sel.vfoMode());
    CHECK(name(sel) == "FAR");

    FakeCodeplug none;
    none.vfoA = Channel{};
    none.zones[0] = {100};
    ChannelSelector vfoOnly(none);
    CHECK_FALSE(vfoOnly.load());
    CHECK(vfoOnly.vfoMode());
    CHECK_FALSE(vfoOnly.memoryMode());
    CHECK(vfoOnly.vfoMode());
    CHECK(vfoOnly.current());
}

TEST_CASE("channels that can no longer be read leave the one in use")
{
    FakeCodeplug cp = sample();
    ChannelSelector sel(cp);
    REQUIRE(sel.load());
    cp.channels.clear();
    CHECK_FALSE(sel.step(1));
    CHECK_FALSE(sel.step(-2));
    CHECK(name(sel) == "RPT");
    CHECK(sel.position() == 2);
}

TEST_CASE("an unused starting zone falls back to the next zone in use")
{
    FakeCodeplug cp = sample();
    cp.s.zoneA = 1;
    ChannelSelector sel(cp);
    REQUIRE(sel.load());
    CHECK(sel.zone() == 3);

    cp.zones[2] = {100}; // a channel no longer in the codeplug
    cp.zones[1] = {10};
    cp.s.zoneA = 2;
    ChannelSelector unreadable(cp);
    REQUIRE(unreadable.load());
    CHECK(unreadable.zone() == 3);
}

TEST_CASE("the VFO keeps the VFO record's offset and returns to the memory channel")
{
    FakeCodeplug cp = sample();
    Channel v;
    v.receiveHz = 145'000'000;
    v.transmitHz = 144'400'000;
    v.wide = true;
    cp.vfoA = v;
    ChannelSelector sel(cp);
    REQUIRE(sel.load());
    sel.tune(145'450'000);
    CHECK(sel.vfoMode());
    REQUIRE(sel.current());
    CHECK(sel.current()->receiveHz == 145'450'000);
    CHECK(sel.current()->transmitHz == 144'850'000);
    CHECK(sel.current()->wide);
    REQUIRE(sel.memoryMode());
    CHECK(name(sel) == "RPT");
}

TEST_CASE("a codeplug set to the VFO starts there, and no zones means VFO only")
{
    FakeCodeplug cp = sample();
    cp.s.vfoA = true;
    Channel v;
    v.receiveHz = v.transmitHz = 433'000'000;
    cp.vfoA = v;
    ChannelSelector sel(cp);
    sel.load();
    CHECK(sel.vfoMode());
    CHECK(sel.current()->receiveHz == 433'000'000);

    FakeCodeplug empty;
    empty.vfoA = v;
    ChannelSelector none(empty);
    CHECK_FALSE(none.load());
    CHECK(none.vfoMode());
    CHECK_FALSE(none.step(1));
}

TEST_CASE("squelch, power and squelch mode can be changed for the session")
{
    FakeCodeplug cp = sample();
    ChannelSelector sel(cp);
    REQUIRE(sel.load());
    CHECK(sel.squelch() == 3);
    sel.setSquelch(1);
    CHECK(sel.squelch() == 1);
    sel.setSquelch(9);
    CHECK(sel.squelch() == 5);
    sel.setPower(dmm::services::PowerLevel::Turbo);
    CHECK(sel.current()->power == dmm::services::PowerLevel::Turbo);
    REQUIRE(sel.step(1)); // a new channel brings its own power back
    CHECK(sel.current()->power == dmm::services::PowerLevel::Low);
    sel.setSquelchMode(dmm::services::SquelchMode::Tone);
    CHECK(sel.current()->squelchMode == dmm::services::SquelchMode::Tone);
    REQUIRE(sel.step(-1));
    CHECK(sel.current()->squelchMode == dmm::services::SquelchMode::Carrier);
}

TEST_CASE("each memory channel loaded goes through the adjust, the VFO not")
{
    FakeCodeplug cp = sample();
    cp.vfoA = Channel{};
    std::vector<std::uint16_t> seen;
    auto adjust = [&seen](std::uint16_t index, Channel &c) {
        seen.push_back(index);
        if (index == 11) {
            c.power = dmm::services::PowerLevel::High;
        }
    };
    ChannelSelector sel(cp);
    sel.setAdjust(adjust);
    REQUIRE(sel.load());
    CHECK(sel.current()->power == dmm::services::PowerLevel::High);
    REQUIRE(sel.step(1));
    CHECK(sel.current()->power == dmm::services::PowerLevel::Low);
    REQUIRE(sel.step(-1));
    CHECK(sel.current()->power == dmm::services::PowerLevel::High);
    sel.tune(145'000'000);
    REQUIRE(sel.memoryMode());
    CHECK(sel.current()->power == dmm::services::PowerLevel::High);
    CHECK(seen == std::vector<std::uint16_t>{11, 12, 11, 11});
}
