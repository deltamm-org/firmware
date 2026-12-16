// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Tommi Tauriainen

#pragma once

#include <cstdint>

namespace dmm::services {

/// Auto power-off: due once the radio has gone unused for the set time.
/// While it is in use, such as a key held, a transmission or a call heard,
/// the time does not run; it counts from the end of that use.
class AutoPowerOff
{
public:
    /// The longest time that can be set: one week.
    static constexpr std::uint32_t MaxMinutes = 7 * 24 * 60;

    /// 0 = never; longer than MaxMinutes counts as MaxMinutes. The time
    /// starts again at @p nowMs.
    void setMinutes(int minutes, std::uint32_t nowMs)
    {
        const std::uint32_t m = minutes <= 0 ? 0 : static_cast<std::uint32_t>(minutes);
        m_minutes = m < MaxMinutes ? m : MaxMinutes;
        m_lastUseMs = nowMs;
    }
    std::uint32_t minutes() const { return m_minutes; }

    /// One step at @p nowMs. @p idleMs: time since a key, the knob or the PC
    /// was last used; @p inUse: the radio is in use now. True once the time
    /// is up.
    bool update(std::uint32_t nowMs, std::uint32_t idleMs, bool inUse)
    {
        if (inUse) {
            m_lastUseMs = nowMs;
        }
        const std::uint32_t sinceUse = nowMs - m_lastUseMs;
        const std::uint32_t unused = idleMs < sinceUse ? idleMs : sinceUse;
        return m_minutes != 0 && unused >= m_minutes * 60'000u;
    }

private:
    std::uint32_t m_minutes = 0;
    std::uint32_t m_lastUseMs = 0;
};

} // namespace dmm::services
