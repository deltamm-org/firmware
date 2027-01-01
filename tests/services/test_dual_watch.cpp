// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Tommi Tauriainen

#include "dmm/services/battery_saver.h"
#include "dmm/services/dual_watch.h"

#include <doctest/doctest.h>

#include <vector>

using dmm::services::BatterySaver;
using dmm::services::DualWatch;
using Side = DualWatch::Side;
using Action = DualWatch::Action;

TEST_CASE("dual watch off stays on the main side")
{
    DualWatch w;
    w.lookFrom(0);
    CHECK(w.update(1000, false, false) == Action::None);
    CHECK(w.side() == Side::Main);
}

TEST_CASE("without battery save the sides take turns, one look each")
{
    DualWatch w;
    w.setOn(true);
    w.lookFrom(0);
    CHECK(w.update(79, false, false) == Action::None);
    CHECK(w.update(80, false, false) == Action::Switch);
    CHECK(w.side() == Side::Other);
    CHECK(w.update(159, false, false) == Action::None);
    CHECK(w.update(160, false, false) == Action::Switch);
    CHECK(w.side() == Side::Main);
    CHECK(w.switches() == 2);
}

TEST_CASE("a look ended early moves on at the next step, unless a signal or a hold keeps the side")
{
    DualWatch w;
    w.setOn(true);
    w.lookFrom(0);
    w.endLook();
    CHECK(w.update(10, true, false) == Action::None);
    w.holdFor(10, 100);
    CHECK(w.update(20, false, false) == Action::None);
    CHECK(w.update(110, false, false) == Action::Switch);
    CHECK(w.side() == Side::Other);
    w.endLook();
    CHECK(w.update(111, false, false) == Action::Switch);
    CHECK(w.side() == Side::Main);
}

TEST_CASE("a signal keeps the side, then a hold, then the turns go on")
{
    DualWatch w;
    w.setOn(true);
    w.lookFrom(0);
    REQUIRE(w.update(80, false, false) == Action::Switch);
    CHECK(w.update(200, true, false) == Action::None);
    CHECK(w.update(5000, true, false) == Action::None);
    w.holdFor(5000, 2200);
    CHECK(w.held());
    CHECK(w.update(7199, false, false) == Action::None);
    CHECK(w.side() == Side::Other);
    CHECK(w.update(7200, false, false) == Action::Switch);
    CHECK(w.side() == Side::Main);
    CHECK_FALSE(w.held());
}

TEST_CASE("a hold reaches as far as the longest one asked for")
{
    DualWatch w;
    w.setOn(true);
    w.lookFrom(0);
    w.holdFor(0, 2200);
    w.holdFor(100, 500);
    CHECK(w.update(2199, false, false) == Action::None);
    CHECK(w.update(2200, false, false) == Action::Switch);
}

TEST_CASE("moving to a side for a reason of its own ends the hold and starts a whole look")
{
    DualWatch w;
    w.setOn(true);
    w.lookFrom(0);
    REQUIRE(w.update(80, false, false) == Action::Switch);
    w.holdFor(100, 2200);
    w.tuneTo(Side::Main, 150);
    CHECK(w.side() == Side::Main);
    CHECK_FALSE(w.held());
    CHECK(w.update(229, false, false) == Action::None);
    CHECK(w.update(230, false, false) == Action::Switch);
}

TEST_CASE("sides swapped where the receiver is keep its look and hold")
{
    DualWatch w;
    w.setOn(true);
    w.lookFrom(0);
    REQUIRE(w.update(80, false, false) == Action::Switch);
    REQUIRE(w.side() == Side::Other);
    w.holdFor(100, 2200);
    w.relabel(Side::Main);
    CHECK(w.side() == Side::Main);
    CHECK(w.held());
    CHECK(w.update(2299, false, false) == Action::None);
    CHECK(w.update(2300, false, false) == Action::Switch);
    CHECK(w.side() == Side::Other);
}

TEST_CASE("switching dual watch off takes the receiver back to the main side")
{
    DualWatch w;
    w.setOn(true);
    w.lookFrom(0);
    REQUIRE(w.update(80, false, false) == Action::Switch);
    w.setOn(false);
    CHECK(w.side() == Side::Main);
    CHECK(w.update(1000, false, false) == Action::None);
}

TEST_CASE("with battery save each cycle looks at both sides, then sleeps on the second")
{
    DualWatch w;
    w.setOn(true);
    w.lookFrom(0);
    // The first look ends: battery save would sleep, but the other side
    // has not been looked at in this cycle.
    CHECK(w.update(80, false, true) == Action::Switch);
    CHECK(w.side() == Side::Other);
    // Its look ends: both looked at, battery save sleeps here.
    CHECK(w.update(160, false, true) == Action::None);
    w.slept();
    // The next cycle starts on the side it slept on.
    w.lookFrom(440);
    CHECK(w.side() == Side::Other);
    CHECK(w.update(520, false, true) == Action::Switch);
    CHECK(w.side() == Side::Main);
    CHECK(w.update(600, false, true) == Action::None);
}

TEST_CASE("a side battery save keeps awake for its own reasons still gets left after a look")
{
    DualWatch w;
    w.setOn(true);
    w.lookFrom(0);
    REQUIRE(w.update(80, false, true) == Action::Switch);
    // Battery save stays awake (no sleep due): the turns go on.
    CHECK(w.update(160, false, false) == Action::Switch);
    CHECK(w.update(240, false, false) == Action::Switch);
    // Then a sleep comes due after both were looked at.
    CHECK(w.update(320, false, true) == Action::None);
}

TEST_CASE("battery save tells when its look ends with nothing to keep the receiver awake")
{
    BatterySaver s;
    s.setMode(1);
    CHECK_FALSE(s.sleepDue(0, false)); // not cycling yet
    REQUIRE(s.update(0, 6000, true, false) == BatterySaver::Action::Sleep);
    CHECK_FALSE(s.sleepDue(300, false)); // asleep
    REQUIRE(s.update(280, 6280, true, false) == BatterySaver::Action::Wake);
    CHECK_FALSE(s.sleepDue(359, false));
    CHECK(s.sleepDue(360, false));
    CHECK_FALSE(s.sleepDue(360, true));
    s.holdFor(360, 100);
    CHECK_FALSE(s.sleepDue(459, false));
    CHECK(s.sleepDue(460, false));
}

TEST_CASE("dual watch and battery save together: both sides looked at, then one sleep, in turn")
{
    // As the radio task runs them: dual watch first, then battery save
    // unless the receiver moved.
    BatterySaver s;
    s.setMode(1);
    DualWatch w;
    w.setOn(true);
    REQUIRE(s.update(0, 6000, true, false) == BatterySaver::Action::Sleep);
    w.slept();
    std::vector<int> looks; // the side of each look, 0 main, 1 other
    std::uint32_t idle = 6000;
    for (std::uint32_t t = 1; t < 2000; ++t, ++idle) {
        if (!s.asleep() && w.update(t, false, s.sleepDue(t, false)) == Action::Switch) {
            s.lookFrom(t);
            looks.push_back(w.side() == Side::Main ? 0 : 1);
            continue;
        }
        switch (s.update(t, idle, true, false)) {
        case BatterySaver::Action::Sleep:
            w.slept();
            break;
        case BatterySaver::Action::Wake:
            w.lookFrom(t);
            looks.push_back(w.side() == Side::Main ? 0 : 1);
            break;
        case BatterySaver::Action::None:
            break;
        }
    }
    // Wake on main, other, sleep; wake on other, main, sleep; ...
    REQUIRE(looks.size() >= 8);
    const std::vector<int> expected = {0, 1, 1, 0, 0, 1, 1, 0};
    CHECK(std::vector<int>(looks.begin(), looks.begin() + 8) == expected);
    // A cycle is a sleep and two looks.
    CHECK(s.cycles() >= 4);
}
