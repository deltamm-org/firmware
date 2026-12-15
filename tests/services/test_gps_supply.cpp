// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Henri Lavikainen

#include "dmm/services/gps_supply.h"

#include <doctest/doctest.h>

using namespace dmm::services;
using Action = GpsSupply::Action;

namespace {

constexpr std::uint32_t S = 1000;

// Steps @p supply every 50 ms from @p from up to @p to and returns the
// first action other than None and its time.
struct Step
{
    Action action;
    std::uint32_t at;
};

Step until(GpsSupply &supply, std::uint32_t from, std::uint32_t to)
{
    for (std::uint32_t t = from; t <= to; t += 50) {
        const Action a = supply.update(t);
        if (a != Action::None) {
            return {a, t};
        }
    }
    return {Action::None, to};
}

// Switches the receiver on from a supply that went off at 0 and is now
// running with the link open; returns the time the link opened.
std::uint32_t running(GpsSupply &supply)
{
    supply.setWanted(true);
    const Step on = until(supply, 0, 20 * S);
    REQUIRE(on.action == Action::SwitchOn);
    supply.switched(true, on.at);
    const Step link = until(supply, on.at, on.at + S);
    REQUIRE(link.action == Action::OpenLink);
    return link.at;
}

} // namespace

TEST_CASE("gps supply: the supply stays off long enough before it is switched on")
{
    GpsSupply supply(0);
    supply.setWanted(true);
    const Step on = until(supply, 0, 20 * S);
    CHECK(on.action == Action::SwitchOn);
    CHECK(on.at == GpsSupply::MinOffMs);
}

TEST_CASE("gps supply: the link opens only after the supply is reported on")
{
    GpsSupply supply(0);
    supply.setWanted(true);
    const Step on = until(supply, 0, 20 * S);
    REQUIRE(on.action == Action::SwitchOn);
    CHECK_FALSE(supply.linkOpen());
    // The switch takes a while to be carried out: nothing happens meanwhile.
    CHECK(until(supply, on.at, on.at + 5 * S).action == Action::None);
    CHECK_FALSE(supply.linkOpen());
    supply.switched(true, on.at + 5 * S);
    const Step link = until(supply, on.at + 5 * S, on.at + 6 * S);
    CHECK(link.action == Action::OpenLink);
    CHECK(link.at >= on.at + 5 * S + GpsSupply::SettleMs);
    CHECK(supply.linkOpen());
}

TEST_CASE("gps supply: a receiver that keeps sending is left alone")
{
    GpsSupply supply(0);
    const std::uint32_t open = running(supply);
    for (std::uint32_t t = open; t < open + 600 * S; t += S) {
        supply.data(t);
        supply.position();
        CHECK(supply.update(t) == Action::None);
    }
}

TEST_CASE("gps supply: a receiver that keeps sending, even with no fix or no position sentences, is left alone")
{
    GpsSupply supply(0);
    const std::uint32_t open = running(supply);
    for (std::uint32_t t = open; t < open + 3'600 * S; t += S) {
        supply.data(t);
        CHECK(supply.update(t) == Action::None);
    }
    CHECK(supply.restarts() == 0);
}

TEST_CASE("gps supply: a silent receiver gets its supply switched off and on")
{
    GpsSupply supply(0);
    const std::uint32_t open = running(supply);
    supply.data(open + 30 * S);
    supply.position();
    // Silent from here.
    const Step restart = until(supply, open + 30 * S, open + 60 * S);
    CHECK(restart.action == Action::Restart);
    CHECK(restart.at == open + 30 * S + GpsSupply::SilentMs);
    CHECK_FALSE(supply.linkOpen());
    CHECK(supply.restarts() == 1);
    // Not on again before the supply was reported off and stayed off.
    CHECK(until(supply, restart.at, restart.at + 20 * S).action == Action::None);
    const std::uint32_t off = restart.at + 20 * S;
    supply.switched(false, off);
    const Step on = until(supply, off, off + 20 * S);
    CHECK(on.action == Action::SwitchOn);
    CHECK(on.at == off + GpsSupply::MinOffMs);
    supply.switched(true, on.at);
    const Step link = until(supply, on.at, on.at + S);
    CHECK(link.action == Action::OpenLink);
    // It sends positions again: the count starts over.
    supply.data(link.at + S);
    supply.position();
    CHECK(supply.restarts() == 0);
}

TEST_CASE("gps supply: a receiver that never answers is restarted a limited number of times")
{
    GpsSupply supply(0);
    std::uint32_t t = running(supply);
    unsigned restarts = 0;
    bool gaveUp = false;
    for (; t < 3'600 * S; t += 50) {
        const Action a = supply.update(t);
        if (a == Action::Restart) {
            ++restarts;
            supply.switched(false, t);
        } else if (a == Action::SwitchOn) {
            supply.switched(true, t);
        } else if (a == Action::GiveUp) {
            CHECK_FALSE(gaveUp);
            gaveUp = true;
        }
    }
    CHECK(restarts == GpsSupply::MaxRestarts);
    CHECK(gaveUp);
    // Left on with the link open, for a receiver that comes back by itself.
    CHECK(supply.linkOpen());
}

TEST_CASE("gps supply: a receiver that sends text but no positions is not restarted for ever")
{
    GpsSupply supply(0);
    std::uint32_t t = running(supply);
    unsigned restarts = 0;
    std::uint32_t openedAt = t;
    for (; t < 3'600 * S; t += 50) {
        // Start-up text in its first second, then nothing.
        if (supply.linkOpen() && t - openedAt < S) {
            supply.data(t);
        }
        const Action a = supply.update(t);
        if (a == Action::Restart) {
            ++restarts;
            supply.switched(false, t);
        } else if (a == Action::SwitchOn) {
            supply.switched(true, t);
        } else if (a == Action::OpenLink) {
            openedAt = t;
        }
    }
    CHECK(restarts == GpsSupply::MaxRestarts);
}

TEST_CASE("gps supply: switching the GPS on again allows new restarts")
{
    GpsSupply supply(0);
    std::uint32_t t = running(supply);
    for (; t < 600 * S; t += 50) {
        const Action a = supply.update(t);
        if (a == Action::Restart) {
            supply.switched(false, t);
        } else if (a == Action::SwitchOn) {
            supply.switched(true, t);
        }
    }
    REQUIRE(supply.restarts() == GpsSupply::MaxRestarts);
    supply.setWanted(false);
    const Step off = until(supply, t, t + S);
    CHECK(off.action == Action::SwitchOff);
    supply.switched(false, off.at);
    supply.setWanted(true);
    CHECK(supply.restarts() == 0);
}

TEST_CASE("gps supply: switching off closes the link first and needs no restart")
{
    GpsSupply supply(0);
    const std::uint32_t open = running(supply);
    supply.data(open + S);
    supply.setWanted(false);
    const Step off = until(supply, open + S, open + 2 * S);
    CHECK(off.action == Action::SwitchOff);
    CHECK_FALSE(supply.linkOpen());
    supply.switched(false, off.at);
    // Silence while off is no reason to restart.
    CHECK(until(supply, off.at, off.at + 60 * S).action == Action::None);
}

TEST_CASE("gps supply: switched off before the supply came on")
{
    GpsSupply supply(0);
    supply.setWanted(true);
    const Step on = until(supply, 0, 20 * S);
    REQUIRE(on.action == Action::SwitchOn);
    supply.setWanted(false);
    const Step off = until(supply, on.at, on.at + S);
    CHECK(off.action == Action::SwitchOff);
    // The reports come in the order asked: on, then off.
    supply.switched(true, on.at + 2 * S);
    CHECK(until(supply, on.at + 2 * S, on.at + 3 * S).action == Action::None);
    CHECK_FALSE(supply.linkOpen());
    supply.switched(false, on.at + 3 * S);
    CHECK(until(supply, on.at + 3 * S, on.at + 60 * S).action == Action::None);
}

TEST_CASE("gps supply: a request that could not be sent is sent again")
{
    GpsSupply supply(0);
    supply.setWanted(true);
    const Step on = until(supply, 0, 20 * S);
    REQUIRE(on.action == Action::SwitchOn);
    supply.notSent();
    const Step again = until(supply, on.at + 50, on.at + S);
    CHECK(again.action == Action::SwitchOn);
    CHECK(again.at == on.at + 50);
}

TEST_CASE("gps supply: an off that could not be sent after an on still unanswered is sent again")
{
    GpsSupply supply(0);
    supply.setWanted(true);
    const Step on = until(supply, 0, 20 * S);
    REQUIRE(on.action == Action::SwitchOn);
    supply.setWanted(false);
    const Step off = until(supply, on.at, on.at + S);
    REQUIRE(off.action == Action::SwitchOff);
    supply.notSent();
    // Even if the on is never reported, the off is asked for again.
    const Step again = until(supply, off.at + 50, off.at + S);
    CHECK(again.action == Action::SwitchOff);
    CHECK(again.at == off.at + 50);
}

TEST_CASE("gps supply: a switch never reported is asked for again")
{
    GpsSupply supply(0);
    supply.setWanted(true);
    const Step on = until(supply, 0, 20 * S);
    REQUIRE(on.action == Action::SwitchOn);
    const Step again = until(supply, on.at + 50, on.at + 60 * S);
    CHECK(again.action == Action::SwitchOn);
    CHECK(again.at == on.at + GpsSupply::AnswerTimeoutMs);
}

TEST_CASE("gps supply: times work across the clock's wrap")
{
    const std::uint32_t start = 0xFFFF'FFFFu - 2 * S;
    GpsSupply supply(start);
    supply.setWanted(true);
    std::uint32_t t = start;
    Action a = Action::None;
    for (int i = 0; i < 400 && a == Action::None; ++i, t += 50) {
        a = supply.update(t);
    }
    CHECK(a == Action::SwitchOn);
    CHECK(t - 50 - start == GpsSupply::MinOffMs);
}
