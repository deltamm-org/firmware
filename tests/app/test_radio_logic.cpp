// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Tommi Tauriainen

#include "radio_logic.h"

#include <doctest/doctest.h>

using dmm::app::radio::logic::Latest;
using dmm::app::radio::logic::PttKey;
using Action = PttKey::Action;

TEST_CASE("PTT: a press is acted on once, its release stops it")
{
    PttKey key;
    CHECK(key.next() == Action::None);
    key.press();
    CHECK(key.changed());
    CHECK(key.next() == Action::Start);
    CHECK_FALSE(key.changed());
    CHECK_FALSE(key.released());
    // Held: no new start, also when the first was refused.
    CHECK(key.next() == Action::None);
    key.release();
    CHECK(key.changed());
    CHECK(key.released());
    CHECK(key.next() == Action::Stop);
    CHECK(key.next() == Action::None);
    CHECK_FALSE(key.released());
}

TEST_CASE("PTT: taps released before the radio looks never start a transmission")
{
    PttKey key;
    for (int i = 0; i < 5; ++i) {
        key.press();
        key.release();
    }
    CHECK(key.changed());
    CHECK(key.next() == Action::Stop);
    CHECK(key.next() == Action::None);
}

TEST_CASE("PTT: a release is never lost behind later presses")
{
    PttKey key;
    key.press();
    CHECK(key.next() == Action::Start);
    // Many taps while the radio is busy; the key ends up.
    for (int i = 0; i < 20; ++i) {
        key.release();
        key.press();
    }
    key.release();
    CHECK(key.next() == Action::Stop);
    CHECK(key.next() == Action::None);
}

TEST_CASE("PTT: a press taken, then released and pressed again, is over")
{
    PttKey key;
    key.press();
    CHECK(key.next() == Action::Start);
    key.release();
    key.press();
    // The call being set up for the first press must not go out.
    CHECK(key.released());
    // The new press, still down, is a new start.
    CHECK(key.next() == Action::Start);
    CHECK_FALSE(key.released());
}

TEST_CASE("Latest: only the newest value is taken, once")
{
    Latest<int> latest;
    int v = 0;
    CHECK_FALSE(latest.waiting());
    CHECK_FALSE(latest.take(v));
    for (int i = 1; i <= 12; ++i) {
        latest.set(i);
    }
    CHECK(latest.waiting());
    CHECK(latest.take(v));
    CHECK(v == 12);
    CHECK_FALSE(latest.waiting());
    CHECK_FALSE(latest.take(v));
}
