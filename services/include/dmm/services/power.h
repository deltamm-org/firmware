// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Tommi Tauriainen

#pragma once

#include "dmm/os/os.h"

#include <cstdint>
#include <string_view>

namespace dmm::services::power {

/// Why the radio must stay fully awake. Each user of the CPU, the display
/// or the transmitter holds its own reason while it needs it; what the
/// receiver hears keeps it awake through battery save's own rules, which
/// do not count the display.
enum class AwakeReason : std::uint8_t
{
    Transmit,
    Call,
    Scan,
    Tone,
    UsbLink,
    Display,
    Count,
};

std::string_view name(AwakeReason reason);

void hold(AwakeReason reason);
void release(AwakeReason reason);
bool isHeld(AwakeReason reason);

/// Bit n set = reason n held.
std::uint32_t heldMask();

/// A moment of use, such as a key press: the idle time starts again.
void activity();

/// Milliseconds since the last release or activity; 0 while any reason is
/// held.
os::Ticks idleForMs();

/// The same with @p ignored not counted, held or released: for example
/// battery save, which ignores the display.
os::Ticks idleForMs(AwakeReason ignored);

} // namespace dmm::services::power
