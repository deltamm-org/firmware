// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Tommi Tauriainen

#pragma once

#include "dmm/app/app.h"
#include "dmm/services/band_plan.h"

#include <cstdint>
#include <optional>

namespace dmm::app::system {

/// Starts the system task: power, watchdog, battery, auto power-off.
void start(Platform &platform);

/// A key or knob was used: restarts the auto power-off countdown and
/// battery save's idle time.
void noteActivity();

/// The radio is in use, such as a key still held or data from the PC:
/// restarts the auto power-off countdown only, so battery save is left as
/// it is (a key held or stuck down does not keep the receiver awake).
void noteUse();

/// How long since noteActivity() or noteUse() was last called.
os::Ticks idleForMs();

/// Minutes without use before the radio switches itself off; 0 = never.
/// Longer than services::AutoPowerOff::MaxMinutes counts as that.
void setAutoPowerOffMinutes(int minutes);

/// True once the radio has switched itself off (auto power-off, an empty
/// battery) and waits for the power knob: keys, the knobs and PTT are
/// ignored from then on. Any task may ask.
bool switchedOff();

/// Stops feeding the watchdog, so it restarts the radio (console test).
void stopFeedingWatchdog();

/// Logs the battery state now.
void reportBattery();

/// UTC seconds since 1970-01-01 from the real-time clock, or nothing while
/// the time is unknown or there is no clock. From any task.
std::optional<std::uint32_t> utcNow();

/// Sets the clock to @p utc; the system task applies it within a few
/// milliseconds and logs it, naming @p source (a string literal).
void setClock(std::uint32_t utc, const char *source);

/// Logs the clock's state now.
void reportClock();

/// The radio's calibration once it has been read and looks valid, else
/// nullptr. Read-only after that, from any task.
const board::Calibration *calibration();

/// Where the radio may transmit, from its own settings; until they are
/// read, or when they cannot be, services::UnknownBandPlan. From any task.
const services::BandPlan &bandPlan();

} // namespace dmm::app::system
