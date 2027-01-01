// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Henri Lavikainen

#include "standby.h"

#include <doctest/doctest.h>

#include <algorithm>
#include <cstring>
#include <iterator>
#include <map>
#include <string>
#include <vector>

using dmm::app::ui::bottomText;
using dmm::app::ui::StandbyScreen;
using dmm::app::ui::StandbyState;
using dmm::services::Channel;
using dmm::services::ChannelMode;
using dmm::services::ChannelSelector;
using dmm::services::CodeplugSettings;
using dmm::services::CodeplugSource;
using dmm::services::HomeLayout;

namespace {

// Zone 0 "Local": an FM simplex channel, an FM repeater channel and a DMR
// channel, in that order.
class FakeCodeplug final : public CodeplugSource
{
public:
    FakeCodeplug()
    {
        add(10, "S20", 145'500'000, 145'500'000, ChannelMode::Analog);
        add(11, "RPT", 145'600'000, 145'000'000, ChannelMode::Analog);
        add(12, "DMR", 434'500'000, 432'900'000, ChannelMode::Digital);
    }

    std::optional<CodeplugSettings> settings() override { return CodeplugSettings{}; }
    std::optional<dmm::services::RadioPreferences> preferences() override { return std::nullopt; }
    std::optional<Channel> channel(std::uint16_t index) override
    {
        const auto it = m_channels.find(index);
        return it == m_channels.end() ? std::nullopt : std::optional<Channel>(it->second);
    }
    std::optional<Channel> vfo(bool) override { return std::nullopt; }
    bool zoneInUse(std::uint8_t zone) override { return zone == 0; }
    std::size_t zonesInUse(std::span<std::uint8_t> out) override
    {
        out[0] = 0;
        return 1;
    }
    bool zoneName(std::uint8_t, std::span<char, ZoneNameBytes + 1> name) override
    {
        std::strncpy(name.data(), "Local", ZoneNameBytes);
        name[ZoneNameBytes] = '\0';
        return true;
    }
    std::size_t zoneChannels(std::uint8_t, std::span<std::uint16_t> out) override
    {
        for (std::size_t i = 0; i < m_zone.size(); ++i) {
            out[i] = m_zone[i];
        }
        return m_zone.size();
    }
    bool contactName(std::uint32_t, bool, std::span<char, ContactNameBytes + 1>) override { return false; }
    std::size_t receiveGroups(std::uint8_t, std::span<std::uint32_t>) override { return 0; }
    bool dmrUser(std::uint32_t, DmrUser &) override { return false; }
    std::size_t roamingSites(std::uint8_t, std::span<dmm::services::RoamingSite>) override { return 0; }
    bool roamingSiteName(std::uint8_t, std::size_t, std::span<char, SiteNameBytes + 1>) override { return false; }
    std::size_t roamingZones(std::span<std::uint8_t>) override { return 0; }
    bool roamingZoneName(std::uint8_t, std::span<char, ZoneNameBytes + 1>) override { return false; }
    std::uint16_t zoneSelection(std::uint8_t, bool) override { return 0; }

private:
    void add(std::uint16_t index, const char *name, std::uint32_t rxHz, std::uint32_t txHz, ChannelMode mode)
    {
        Channel c;
        c.receiveHz = rxHz;
        c.transmitHz = txHz;
        c.mode = mode;
        std::strncpy(c.name, name, Channel::NameBytes);
        m_channels[index] = c;
        m_zone.push_back(index);
    }

    std::map<std::uint16_t, Channel> m_channels;
    std::vector<std::uint16_t> m_zone;
};

std::string bottom(const ChannelSelector &sel, const StandbyState &s)
{
    return std::string(bottomText(sel, s, 40).view());
}

// The screen's pixels, with how often each was painted since cleared.
class PixelDisplay final : public dmm::services::Display
{
public:
    static constexpr int W = 160;
    static constexpr int H = 128;

    void start() override {}
    int width() const override { return W; }
    int height() const override { return H; }
    void fillRect(int x, int y, int w, int h, dmm::services::Color c) override
    {
        for (int j = y; j < y + h; ++j) {
            for (int i = x; i < x + w; ++i) {
                paint(i, j, c);
            }
        }
    }
    void drawBitmap(int x, int y, int w, int h, const std::uint8_t *rows, int stride, dmm::services::Color fg,
        dmm::services::Color bg) override
    {
        for (int j = 0; j < h; ++j) {
            for (int i = 0; i < w; ++i) {
                const bool set = (rows[j * stride + i / 8] & (0x80 >> (i % 8))) != 0;
                paint(x + i, y + j, set ? fg : bg);
            }
        }
    }
    void setBacklight(int) override {}
    void setPanelOn(bool) override {}

    void clearCounts() { std::fill(std::begin(m_count), std::end(m_count), 0); }
    dmm::services::Color at(int x, int y) const { return m_pixel[y * W + x]; }
    int count(int x, int y) const { return m_count[y * W + x]; }

private:
    void paint(int x, int y, dmm::services::Color c)
    {
        if (x >= 0 && x < W && y >= 0 && y < H) {
            m_pixel[y * W + x] = c;
            ++m_count[y * W + x];
        }
    }

    dmm::services::Color m_pixel[W * H] = {};
    int m_count[W * H] = {};
};

} // namespace

TEST_CASE("the bottom row's details: an FM simplex channel shows the zone and its place, as DMR does")
{
    FakeCodeplug cp;
    ChannelSelector sel(cp);
    REQUIRE(sel.load());
    StandbyState s;
    REQUIRE(sel.current().has_value());
    REQUIRE(std::string(sel.current()->name) == "S20");
    CHECK(bottom(sel, s) == "Local  1/3");

    // With the zone large, the channel's name instead.
    s.layout.big = HomeLayout::Big::Zone;
    CHECK(bottom(sel, s) == "S20  1/3");
    s.layout.big = HomeLayout::Big::Channel;

    // A repeater channel shows its offset, a DMR channel the zone.
    REQUIRE(sel.step(1));
    CHECK(bottom(sel, s) == "-0.600");
    REQUIRE(sel.step(1));
    CHECK(bottom(sel, s) == "Local  3/3");

    // Other bottom rows are not details.
    REQUIRE(sel.step(1));
    s.layout.bottom = HomeLayout::Bottom::None;
    CHECK(bottom(sel, s).empty());
}

TEST_CASE("a receive-only channel says so on the bottom row, alone when the row shows nothing else")
{
    FakeCodeplug cp;
    ChannelSelector sel(cp);
    auto receiveOnly = [](std::uint16_t, Channel &c) { c.receiveOnly = true; };
    sel.setAdjust(receiveOnly);
    REQUIRE(sel.load());
    StandbyState s;
    CHECK(bottom(sel, s) == "Local  1/3  RX ONLY");
    s.layout.bottom = HomeLayout::Bottom::None;
    CHECK(bottom(sel, s) == "RX ONLY");
}

TEST_CASE("dual watch shows the other side in the bottom row, the side heard lit, each pixel painted once")
{
    namespace p = dmm::app::ui::palette;
    FakeCodeplug cp;
    ChannelSelector sel(cp);
    REQUIRE(sel.load());
    StandbyState s;
    s.watch.on = true;
    s.watch.mainSide = 'A';
    s.watch.otherSide = 'B';
    s.watch.name = "RPT";
    s.watch.hz = 145'600'000;
    // The rows: the top line from y 11, the bottom row from 98 to the key
    // bar at 117; the letters' boxes start 4 pixels in.
    constexpr int TopBoxY = 11 + 2;
    constexpr int BottomBoxY = 98 + 3;
    StandbyScreen screen;
    PixelDisplay d;

    // Nothing heard: both letters on grey.
    screen.draw(d, sel, s);
    CHECK(d.at(4, TopBoxY) == p::Rule);
    CHECK(d.at(4, BottomBoxY) == p::Rule);

    // The other side heard: its letter lit, the main side's not.
    s.receiving = true;
    s.watch.heard = true;
    d.clearCounts();
    screen.draw(d, sel, s);
    CHECK(d.at(4, BottomBoxY) == p::Receive);
    CHECK(d.at(4, TopBoxY) == p::Rule);
    // The rows with the letters are painted once over, so they do not
    // flicker as they change.
    for (int y = 98; y < 117; ++y) {
        for (int x = 0; x < PixelDisplay::W; ++x) {
            CAPTURE(x);
            CAPTURE(y);
            REQUIRE(d.count(x, y) == 1);
        }
    }
    for (int y = 11; y < 30; ++y) {
        for (int x = 0; x < 96; ++x) {
            CAPTURE(x);
            CAPTURE(y);
            REQUIRE(d.count(x, y) == 1);
        }
    }

    // The main side heard.
    s.watch.heard = false;
    screen.draw(d, sel, s);
    CHECK(d.at(4, TopBoxY) == p::Receive);
    CHECK(d.at(4, BottomBoxY) == p::Rule);

    // Without dual watch, neither letter.
    s.watch.on = false;
    screen.draw(d, sel, s);
    CHECK(d.at(4, TopBoxY) == p::Ground);
}

TEST_CASE("dual watch's row names the other side and says when it is not received; RX ONLY goes to the top")
{
    namespace p = dmm::app::ui::palette;
    FakeCodeplug cp;
    ChannelSelector sel(cp);
    auto receiveOnly = [](std::uint16_t, Channel &c) { c.receiveOnly = true; };
    sel.setAdjust(receiveOnly);
    REQUIRE(sel.load());
    ChannelSelector plain(cp);
    REQUIRE(plain.load());
    StandbyState s;
    s.watch.on = true;
    s.watch.hz = 145'600'000;
    StandbyScreen screen;
    PixelDisplay d;
    // Pixels in a band of rows: the top line is 11-30, the other side's
    // row 98-117.
    auto count = [&d](int y0, int y1, dmm::services::Color c) {
        int n = 0;
        for (int y = y0; y < y1; ++y) {
            for (int x = 0; x < PixelDisplay::W; ++x) {
                n += d.at(x, y) == c ? 1 : 0;
            }
        }
        return n;
    };
    auto warns = [&count](int y0, int y1) { return count(y0, y1, p::Warn); };
    screen.draw(d, plain, s);
    const int topText = count(11, 30, p::Dim);
    // The main side is receive only: the top line says so instead.
    screen.draw(d, sel, s);
    CHECK(count(11, 30, p::Dim) != topText);
    CHECK(warns(98, 117) == 0);
    // The other side not received.
    s.watch.refused = true;
    screen.draw(d, sel, s);
    CHECK(warns(98, 117) > 0);
    // While a frequency is typed, the row gives the keys' hint instead.
    s.entry = "1456";
    screen.draw(d, sel, s);
    CHECK(warns(98, 117) == 0);
    CHECK(warns(11, 30) == 0);
    // A roaming main side's state, without the frequency in the middle row,
    // is on the top line, where Not heard takes the line's normal colour:
    // it is also what a repeater not yet heard shows.
    s.entry = {};
    s.watch.refused = false;
    s.roaming = true;
    s.roamPosition = 2;
    s.roamNotHeard = true;
    screen.draw(d, plain, s);
    CHECK(warns(11, 30) == 0);
    s.layout.middle = dmm::services::HomeLayout::Middle::Signal;
    screen.draw(d, plain, s);
    CHECK(warns(11, 30) == 0);
    CHECK(warns(98, 117) == 0);
    // Transmitting, the main side's letter is lit for it.
    s.transmitting = true;
    screen.draw(d, plain, s);
    CHECK(count(11, 30, p::Transmit) > 0);
}

TEST_CASE("a repeater not heard leaves its frequency, slot and colour code on show")
{
    FakeCodeplug cp;
    ChannelSelector sel(cp);
    REQUIRE(sel.load());
    REQUIRE(sel.step(1));
    REQUIRE(sel.step(1));
    REQUIRE(std::string(sel.current()->name) == "DMR");
    StandbyState s;
    s.roaming = true;
    s.roamHz = 434'600'000;
    s.roamColourCode = 3;
    s.roamPosition = 2;
    StandbyScreen screen;
    PixelDisplay heard;
    screen.draw(heard, sel, s);
    s.roamNotHeard = true;
    PixelDisplay notHeard;
    screen.draw(notHeard, sel, s);
    // Only the bottom row, from 98 on, differs: it says Not heard.
    CHECK(bottom(sel, s) == "Not heard");
    int above = 0;
    int below = 0;
    for (int y = 0; y < PixelDisplay::H; ++y) {
        for (int x = 0; x < PixelDisplay::W; ++x) {
            if (heard.at(x, y) != notHeard.at(x, y)) {
                ++(y < 98 ? above : below);
            }
        }
    }
    CHECK(above == 0);
    CHECK(below > 0);
}
