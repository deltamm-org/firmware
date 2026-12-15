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

} // namespace dmm::app::radio
