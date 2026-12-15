// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Tommi Tauriainen

#include "received_call.h"

#include <doctest/doctest.h>

using dmm::app::radio::ReceivedCall;
using dmm::os::Ticks;

namespace {

constexpr std::uint32_t Caller = 2'000'001;
constexpr std::uint32_t Group = 9;
constexpr Ticks Hold = ReceivedCall::HoldMs;

ReceivedCall callStartedAt(Ticks ms)
{
    ReceivedCall c;
    c.start(Caller, Group, ms);
    return c;
}

} // namespace

TEST_CASE("the hold is about two seconds")
{
    CHECK(Hold >= 1500);
    CHECK(Hold <= 2500);
}

TEST_CASE("no call: nothing to hold")
{
    ReceivedCall c;
    CHECK_FALSE(c.active());
    CHECK_FALSE(c.lost(1000));
    CHECK_FALSE(c.held());
    CHECK_FALSE(c.expired(1000 + Hold));
    CHECK_FALSE(c.heard());
}

TEST_CASE("a call whose signal is lost is held, still in progress, until the hold runs out")
{
    ReceivedCall c = callStartedAt(1000);
    CHECK(c.active());
    CHECK_FALSE(c.held());
    CHECK(c.lost(5000));
    CHECK(c.active());
    CHECK(c.held());
    CHECK(c.heldMs(5600) == 600);
    CHECK_FALSE(c.expired(5000));
    CHECK_FALSE(c.expired(5000 + Hold - 1));
    CHECK(c.expired(5000 + Hold));
    CHECK(c.expired(5000 + Hold + 700));
}

TEST_CASE("bursts of the same call within the hold carry it on")
{
    ReceivedCall c = callStartedAt(1000);
    c.lost(5000);
    // Its bursts come back 1.9 s into the hold.
    CHECK(c.same(Caller, Group));
    CHECK(c.heldMs(6900) == 1900);
    CHECK_FALSE(c.expired(6900));
    CHECK(c.heard());
    CHECK(c.active());
    CHECK_FALSE(c.held());
    CHECK(c.heldMs(6900) == 0);
    // Not a new call: same caller and target, the start time kept.
    CHECK(c.source() == Caller);
    CHECK(c.destination() == Group);
    CHECK(c.startedMs() == 1000);
    // The old hold does not end the call later.
    CHECK_FALSE(c.expired(5000 + Hold));
    CHECK_FALSE(c.expired(5000 + 10 * Hold));
    // A burst while not held changes nothing.
    CHECK_FALSE(c.heard());
    CHECK(c.active());
}

TEST_CASE("a call's length runs to the loss of its signal while it is held")
{
    ReceivedCall c = callStartedAt(1000);
    CHECK(c.lengthMs(4000) == 3000);
    c.lost(5000);
    CHECK(c.lengthMs(5000 + Hold) == 4000);
    // Back again: the gap counts as part of the call.
    c.heard();
    CHECK(c.lengthMs(7000) == 6000);
}

TEST_CASE("a second loss during the hold does not lengthen it")
{
    ReceivedCall c = callStartedAt(0);
    CHECK(c.lost(3000));
    CHECK_FALSE(c.lost(3000 + Hold - 100));
    CHECK(c.expired(3000 + Hold));
}

TEST_CASE("a new gap after the call came back starts a fresh hold")
{
    ReceivedCall c = callStartedAt(0);
    c.lost(3000);
    c.heard();
    CHECK(c.lost(8000));
    CHECK_FALSE(c.expired(8000 + Hold - 1));
    CHECK(c.expired(8000 + Hold));
}

TEST_CASE("a different caller or target is not the held call")
{
    ReceivedCall c = callStartedAt(0);
    c.lost(3000);
    CHECK_FALSE(c.same(Caller + 1, Group));
    CHECK_FALSE(c.same(Caller, Group + 1));
    // The new call replaces the held one.
    c.end();
    c.start(Caller + 1, Group, 3500);
    CHECK(c.active());
    CHECK_FALSE(c.held());
    CHECK(c.source() == Caller + 1);
    CHECK(c.startedMs() == 3500);
    CHECK_FALSE(c.expired(3000 + Hold));
}

TEST_CASE("a call that ends, at its terminator or otherwise, is no longer held")
{
    ReceivedCall c = callStartedAt(0);
    c.lost(3000);
    c.end();
    CHECK_FALSE(c.active());
    CHECK_FALSE(c.held());
    CHECK_FALSE(c.expired(3000 + Hold));
    CHECK_FALSE(c.same(Caller, Group));
    CHECK_FALSE(c.lost(4000));
}

TEST_CASE("the hold runs out across the tick counter's wrap")
{
    const Ticks lostAt = 0xFFFF'FFFFu - 500;
    ReceivedCall c = callStartedAt(lostAt - 4000);
    c.lost(lostAt);
    CHECK_FALSE(c.expired(lostAt + Hold - 1));
    CHECK(c.expired(lostAt + Hold));
}
