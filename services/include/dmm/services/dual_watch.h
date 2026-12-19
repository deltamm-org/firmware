// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Tommi Tauriainen

#pragma once

#include "dmm/services/battery_saver.h"

#include <cstdint>

namespace dmm::services {

/// Dual watch: one receiver watching two sides in turn, the main side
/// (where PTT transmits) and the other. The receiver looks at a side for
/// LookMs; with nothing there it moves to the other side. A signal worth
/// hearing keeps it on its side, and so does a hold for a while after
/// one. While battery save cycles, each cycle looks at both sides, then
/// lets the receiver sleep on the side it looked at last; the next cycle
/// starts there, which saves a retune.
class DualWatch
{
public:
    static constexpr std::uint32_t LookMs = 80;
    /// Time away from a side within a battery save cycle with a look at
    /// each side and their set-ups. What went on there is taken to go on
    /// over it, as over a sleep; a longer stay elsewhere may have missed a
    /// change.
    static constexpr std::uint32_t CycleAwayMs = CarrierHold::AwayMs;

    enum class Side : std::uint8_t
    {
        Main,
        Other,
    };

    enum class Action : std::uint8_t
    {
        None,
        Switch, // tune the receiver to side(), which has just changed
    };

    /// Watching both sides, or the main side only. Off takes the side back
    /// to the main one; side() says where the receiver must be.
    void setOn(bool on)
    {
        m_on = on;
        if (!on) {
            to(Side::Main);
        }
    }
    bool on() const { return m_on; }
    /// The side the receiver is to be tuned to.
    Side side() const { return m_side; }

    /// The receiver goes to @p side now, at @p nowMs, for a reason of its
    /// own (PTT on the main side, a channel set there): a whole look
    /// follows, and a hold for the side left ends.
    void tuneTo(Side side, std::uint32_t nowMs)
    {
        to(side);
        lookFrom(nowMs);
    }

    /// The receiver listens on the side it is tuned to from @p nowMs: tuned
    /// there, woken, or set up anew. The look lasts LookMs from then.
    void lookFrom(std::uint32_t nowMs)
    {
        m_lookUntil = nowMs + LookMs;
        m_looking = true;
    }

    /// The look at the side tuned to ends now: the receiver moves on at the
    /// next step, unless what is heard there or a hold keeps it.
    void endLook() { m_looking = false; }

    /// The sides swapped with the receiver staying where it is, now on
    /// @p side: its look and a hold go on.
    void relabel(Side side) { m_side = side; }

    /// Battery save put the receiver to sleep: the next cycle starts on the
    /// side it slept on and looks at both sides again.
    void slept() { m_switchedInCycle = false; }

    /// Keeps the receiver on the side it is tuned to until @p ms after
    /// @p nowMs, or longer if a hold already reaches further.
    void holdFor(std::uint32_t nowMs, std::uint32_t ms)
    {
        const std::uint32_t until = nowMs + ms;
        if (!m_held || static_cast<std::int32_t>(until - m_heldUntil) > 0) {
            m_heldUntil = until;
        }
        m_held = true;
    }
    /// A hold keeps the receiver on its side.
    bool held() const { return m_held; }

    /// One step at @p nowMs. @p signal: what is heard on the side tuned to
    /// keeps the receiver there. @p sleepDue: battery save puts the
    /// receiver to sleep at this step unless it is moved.
    Action update(std::uint32_t nowMs, bool signal, bool sleepDue)
    {
        if (m_held && static_cast<std::int32_t>(nowMs - m_heldUntil) >= 0) {
            m_held = false;
        }
        if (!m_on || signal || m_held) {
            return Action::None;
        }
        if (m_looking && static_cast<std::int32_t>(nowMs - m_lookUntil) < 0) {
            return Action::None;
        }
        // Both sides looked at in this cycle: battery save sleeps here.
        if (sleepDue && m_switchedInCycle) {
            return Action::None;
        }
        to(m_side == Side::Main ? Side::Other : Side::Main);
        m_switchedInCycle = true;
        lookFrom(nowMs);
        ++m_switches;
        return Action::Switch;
    }

    /// Moves between the sides since start.
    std::uint32_t switches() const { return m_switches; }

private:
    void to(Side side)
    {
        if (side != m_side) {
            m_held = false;
        }
        m_side = side;
    }

    bool m_on = false;
    Side m_side = Side::Main;
    bool m_looking = false;
    bool m_held = false;
    bool m_switchedInCycle = false;
    std::uint32_t m_lookUntil = 0;
    std::uint32_t m_heldUntil = 0;
    std::uint32_t m_switches = 0;
};

} // namespace dmm::services
