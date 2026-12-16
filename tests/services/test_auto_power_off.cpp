// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Tommi Tauriainen

#include "dmm/services/auto_power_off.h"

#include <doctest/doctest.h>

using dmm::services::AutoPowerOff;

namespace {

constexpr std::uint32_t Minute = 60'000;

} // namespace

TEST_CASE("auto power-off is due once the set time passes without use")
{
    AutoPowerOff a;
    a.setMinutes(10, 0);
    CHECK(a.minutes() == 10);
    CHECK_FALSE(a.update(10 * Minute - 1, 10 * Minute - 1, false));
    CHECK(a.update(10 * Minute, 10 * Minute, false));
}

TEST_CASE("auto power-off set to 0 is never due")
{
    AutoPowerOff a;
    CHECK_FALSE(a.update(1000 * Minute, 1000 * Minute, false));
    a.setMinutes(-5, 0);
    CHECK(a.minutes() == 0);
    CHECK_FALSE(a.update(1000 * Minute, 1000 * Minute, false));
}

TEST_CASE("a key or knob use restarts the auto power-off time")
{
    AutoPowerOff a;
    a.setMinutes(10, 0);
    // Used at 8 min: 2 min since.
    CHECK_FALSE(a.update(10 * Minute, 2 * Minute, false));
    CHECK(a.update(18 * Minute, 10 * Minute, false));
}

TEST_CASE("no auto power-off while in use; the time counts from the end of the use")
{
    AutoPowerOff a;
    a.setMinutes(10, 0);
    // In use, such as a transmission or a call heard, from 5 to 25 min, no
    // key or knob since the start.
    for (std::uint32_t t = 5 * Minute; t <= 25 * Minute; t += Minute / 2) {
        CHECK_FALSE(a.update(t, t, true));
    }
    CHECK_FALSE(a.update(30 * Minute, 30 * Minute, false));
    CHECK_FALSE(a.update(35 * Minute - 1, 35 * Minute - 1, false));
    CHECK(a.update(35 * Minute, 35 * Minute, false));
}

TEST_CASE("setting the auto power-off time restarts it")
{
    AutoPowerOff a;
    a.setMinutes(10, 0);
    a.setMinutes(10, 20 * Minute);
    CHECK_FALSE(a.update(25 * Minute, 25 * Minute, false));
    CHECK(a.update(30 * Minute, 30 * Minute, false));
}

TEST_CASE("a long auto power-off time does not wrap to a short one")
{
    AutoPowerOff a;
    // 71,583 min in milliseconds overflows 32 bits to about 13 s.
    a.setMinutes(71'583, 0);
    CHECK(a.minutes() == AutoPowerOff::MaxMinutes);
    CHECK_FALSE(a.update(Minute, Minute, false));
    const std::uint32_t max = AutoPowerOff::MaxMinutes * Minute;
    CHECK_FALSE(a.update(max - 1, max - 1, false));
    CHECK(a.update(max, max, false));
}
