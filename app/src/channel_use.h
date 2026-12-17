// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Tommi Tauriainen

#pragma once

#include "dmm/services/codeplug.h"

#include <cstdint>

namespace dmm::app::radio {

/// Whether channel @p next at squelch level @p nextSquelch receives just as
/// @p now at @p nowSquelch does, so that taking it in use leaves receive
/// running: only how it transmits differs (power, transmit tone, an FM
/// channel's transmit frequency, receive only).
bool receivesAlike(const services::Channel &now, std::uint8_t nowSquelch, const services::Channel &next,
    std::uint8_t nextSquelch);

/// Whether a transmission on channel @p now goes on when @p next is taken in
/// use: the user did not choose another channel (@p chosen false), and
/// @p next differs from @p now at most in its squelch type and power. The
/// squelch then applies from the next receive, the power from the next
/// transmission.
bool keepsTransmission(const services::Channel &now, const services::Channel &next, bool chosen);

/// Whether a call on the air, or one being set up, on channel @p now goes on
/// when @p next is asked for: @p now is a channel in use (@p inUse, not a
/// frequency set from the console), no new roaming zone is waiting
/// (@p newZoneWaiting false), and keepsTransmission() holds.
bool callGoesOn(bool inUse, bool newZoneWaiting, const services::Channel &now, const services::Channel &next,
    bool chosen);

} // namespace dmm::app::radio
