// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Tommi Tauriainen

#include "dmm/services/battery_saver.h"

#include <doctest/doctest.h>

using dmm::services::BatterySaver;
using dmm::services::CarrierHold;
using Action = BatterySaver::Action;

TEST_CASE("battery save starts after five idle seconds and cycles sleep and look in a fixed period")
{
    BatterySaver s;
    s.setMode(1);
    CHECK(s.update(1000, 4999, true, false) == Action::None);
    CHECK_FALSE(s.active());

    CHECK(s.update(2000, 5000, true, false) == Action::Sleep);
    CHECK(s.asleep());
    CHECK(s.nextChangeMs() == 2280);
    CHECK(s.update(2279, 5279, true, false) == Action::None);
    CHECK(s.update(2280, 5280, true, false) == Action::Wake);
    CHECK_FALSE(s.asleep());
    CHECK(s.nextChangeMs() == 2360);
    CHECK(s.update(2359, 5359, true, false) == Action::None);
    CHECK(s.update(2360, 5360, true, false) == Action::Sleep);
    CHECK(s.cycles() == 2);
}

TEST_CASE("mode 2 has a 180 ms period; out-of-range modes count as 1")
{
    CHECK(BatterySaver::periodMs(1) == 360);
    CHECK(BatterySaver::periodMs(2) == 180);
    CHECK(BatterySaver::sleepMs(2) == 100);
    BatterySaver s;
    s.setMode(2);
    CHECK(s.update(0, 6000, true, false) == Action::Sleep);
    CHECK(s.nextChangeMs() == 100);
    s.setMode(9);
    CHECK(s.mode() == 1);
}

TEST_CASE("a signal keeps the receiver awake past its look, then it sleeps at once")
{
    BatterySaver s;
    s.setMode(1);
    REQUIRE(s.update(0, 6000, true, false) == Action::Sleep);
    REQUIRE(s.update(280, 6280, true, false) == Action::Wake);
    CHECK(s.update(300, 6300, true, true) == Action::None);
    CHECK(s.update(900, 6900, true, true) == Action::None); // look long over
    CHECK_FALSE(s.asleep());
    CHECK(s.update(910, 6910, true, false) == Action::Sleep);
    CHECK(s.nextChangeMs() == 1190);
}

TEST_CASE("a hold keeps the receiver awake for its time, and wakes a sleeping one")
{
    BatterySaver s;
    s.setMode(1);
    REQUIRE(s.update(0, 6000, true, false) == Action::Sleep);
    REQUIRE(s.update(280, 6280, true, false) == Action::Wake);
    s.holdFor(300, 2200);
    CHECK(s.held());
    s.holdFor(310, 100); // a shorter one does not cut it
    CHECK(s.update(2499, 8499, true, false) == Action::None);
    CHECK(s.update(2500, 8500, true, false) == Action::Sleep);
    CHECK_FALSE(s.held());

    s.holdFor(2600, 500);
    CHECK(s.update(2600, 8600, true, false) == Action::Wake);
    CHECK(s.update(3099, 9099, true, false) == Action::None);
    CHECK(s.update(3100, 9100, true, false) == Action::Sleep);
}

TEST_CASE("a look can start after a slow wake")
{
    BatterySaver s;
    s.setMode(1);
    REQUIRE(s.update(0, 6000, true, false) == Action::Sleep);
    REQUIRE(s.update(280, 6280, true, false) == Action::Wake);
    s.lookFrom(292);
    CHECK(s.nextChangeMs() == 372);
    CHECK(s.update(371, 6371, true, false) == Action::None);
    CHECK(s.update(372, 6372, true, false) == Action::Sleep);
}

TEST_CASE("a retune or a command in the cycle gives a whole look")
{
    BatterySaver s;
    s.setMode(1);
    s.lookFrom(0); // no cycle yet: nothing
    CHECK_FALSE(s.active());
    REQUIRE(s.update(0, 6000, true, false) == Action::Sleep);
    s.lookFrom(100); // woken in the middle of a sleep
    CHECK(s.active());
    CHECK_FALSE(s.asleep());
    CHECK(s.update(179, 6179, true, false) == Action::None);
    CHECK(s.update(180, 6180, true, false) == Action::Sleep);
    s.lookFrom(200); // and again; the cycle goes on
    CHECK(s.update(279, 6279, true, false) == Action::None);
    CHECK(s.update(280, 6280, true, false) == Action::Sleep);
}

TEST_CASE("a signal heard wakes a sleeping receiver early")
{
    BatterySaver s;
    s.setMode(1);
    REQUIRE(s.update(0, 6000, true, false) == Action::Sleep);
    CHECK(s.update(100, 6100, true, true) == Action::Wake);
    CHECK(s.update(500, 6500, true, true) == Action::None); // kept awake
    CHECK(s.update(510, 6510, true, false) == Action::Sleep);
}

TEST_CASE("a hold outside the cycle only delays its start")
{
    BatterySaver s;
    s.holdFor(0, 1000); // mode 0: nothing to do
    CHECK(s.update(10, 6010, true, false) == Action::None);
    s.setMode(1);
    CHECK(s.update(500, 6500, true, false) == Action::None);
    CHECK_FALSE(s.active());
    CHECK(s.update(1000, 7000, true, false) == Action::Sleep);
}

TEST_CASE("a carrier holds for its window from its start, through short dropouts")
{
    CarrierHold h;
    CHECK_FALSE(h.update(0, false, 720));
    CHECK(h.update(100, true, 720));
    CHECK(h.update(400, false, 720)); // a dropout
    CHECK(h.update(700, true, 720));
    CHECK(h.update(819, true, 720));
    CHECK_FALSE(h.update(820, true, 720));  // its window is over
    CHECK_FALSE(h.update(1300, true, 720)); // still the same carrier
    CHECK_FALSE(h.update(1310, false, 720));
    CHECK(h.update(1320, true, 720)); // gone after its window: a new one

    CarrierHold g;
    CHECK(g.update(0, true, 2200));
    CHECK(g.update(499, false, 2200));
    CHECK_FALSE(g.update(500, false, 2200)); // gone too long
    CHECK(g.update(600, true, 2200));        // a new one
    g.reset();
    CHECK(g.update(700, true, 2200)); // after a reset, new again
    for (std::uint32_t t = 1000; t < 2900; t += 300) {
        CHECK(g.update(t, true, 2200));
    }
    CHECK(g.update(2899, true, 2200));
    CHECK_FALSE(g.update(2900, true, 2200));
}

TEST_CASE("a carrier's hold can be read without a step while it is not known")
{
    // Looked at in turn with another channel: back after 160 ms, the
    // carrier still on is the same one, past its window.
    CarrierHold h;
    CHECK(h.update(0, true, 720));
    CHECK(h.holds(100, 720));
    CHECK(h.present());
    CHECK(h.update(350, true, 720));
    CHECK(h.update(700, true, 720));
    CHECK_FALSE(h.holds(860, 720)); // away; its window is over
    CHECK(h.present());
    CHECK_FALSE(h.update(880, true, 720)); // heard again: not a new one
    CHECK_FALSE(h.update(1000, false, 720));
    CHECK_FALSE(h.present()); // gone after its window
    CHECK(h.update(1010, true, 720));
    CHECK(h.started());
    // Not read for longer than a dropout: gone, also without a step.
    CHECK_FALSE(h.holds(1600, 720));
    // Heard again after that time away with no step: a new carrier, with
    // its own window, which another call may carry.
    CHECK(h.present());
    CHECK(h.update(3000, true, 720));
    CHECK(h.started());
    CHECK(h.update(3100, true, 720));
    CHECK_FALSE(h.started());
    CHECK(h.update(3400, true, 720));
    CHECK_FALSE(h.update(3720, true, 720));
    CHECK(h.sinceMs() == 3000);
    // Heard lately while steps went on elsewhere.
    CHECK(h.lately(4000));
    CHECK_FALSE(h.lately(4300));
    // A battery save cycle away is not long enough for a new one.
    CHECK_FALSE(h.update(4300, true, 720));
    CHECK_FALSE(h.started());
}

TEST_CASE("the cycle does not start on a signal or within a hold")
{
    BatterySaver s;
    s.setMode(1);
    CHECK(s.update(0, 6000, true, true) == Action::None);
    CHECK_FALSE(s.active());
    s.holdFor(10, 1000);
    CHECK(s.update(500, 6500, true, false) == Action::None);
    CHECK_FALSE(s.active());
    CHECK(s.update(1010, 7010, true, false) == Action::Sleep);
}

TEST_CASE("activity, a busy radio or a stopped receiver ends battery save")
{
    BatterySaver s;
    s.setMode(1);
    REQUIRE(s.update(0, 6000, true, false) == Action::Sleep);
    CHECK(s.update(50, 0, true, false) == Action::Wake); // a key
    CHECK_FALSE(s.active());
    CHECK(s.update(60, 10, true, false) == Action::None);

    REQUIRE(s.update(5000, 5000, true, false) == Action::Sleep);
    CHECK(s.update(5010, 5010, false, false) == Action::None); // receiver idle or transmitting
    CHECK_FALSE(s.active());
    CHECK_FALSE(s.asleep());

    REQUIRE(s.update(9000, 9000, true, false) == Action::Sleep);
    s.setMode(0);
    CHECK(s.update(9010, 9010, true, false) == Action::Wake);
    CHECK(s.update(9020, 9020, true, false) == Action::None);
}

TEST_CASE("battery save copes with the millisecond counter wrapping")
{
    BatterySaver s;
    s.setMode(1);
    REQUIRE(s.update(0xFFFF'FFF0u, 6000, true, false) == Action::Sleep);
    CHECK(s.update(0x0000'0010u, 6032, true, false) == Action::None);
    CHECK(s.update(0x0000'0108u, 6280, true, false) == Action::Wake);
    CHECK(s.update(0x0000'0158u, 6360, true, false) == Action::Sleep);

    // A hold set just before the wrap and ending after it.
    BatterySaver h;
    h.setMode(1);
    h.holdFor(0xFFFF'FFF0u, 0x40);
    CHECK(h.update(0xFFFF'FFF8u, 6000, true, false) == Action::None);
    CHECK(h.update(0x0000'002Fu, 6063, true, false) == Action::None);
    CHECK(h.update(0x0000'0030u, 6064, true, false) == Action::Sleep);
}
