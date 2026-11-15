// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Tommi Tauriainen

#pragma once

#include <cstdint>

namespace dmm::app::ui {

/// Decides when the ui task carries out what its messages asked for.
/// Handling a message only notes what is out of date: parts of the screen,
/// and the channel the radio is to use. They are carried out once, for the
/// latest state, when the messages already waiting have been handled.
///
/// After each drawing the task stays off the display for as long as the
/// drawing took, so a stream of input never keeps it drawing more than
/// half the time, and the lower-priority tasks still get to run. The
/// channel goes to the radio without that pause.
class UiPacer
{
public:
    /// What is out of date, as bits.
    enum Part : std::uint8_t
    {
        Whole = 1,    // the whole screen
        List = 2,     // the list on the zone and roaming screens
        Menu = 4,     // the menu's rows or value choices
        Log = 8,      // the rows of the log screen
        Notice = 16,  // the notice over the screen
        Channel = 32, // the channel in use, for the radio
        Text = 64,    // the text being written
    };
    static constexpr std::uint8_t Drawing = Whole | List | Menu | Log | Notice | Text;
    /// The longest pause kept after a drawing, however long it took.
    static constexpr std::uint32_t MaxPauseMs = 250;
    /// While messages keep coming, what was asked for is carried out at
    /// the latest this long after the first ask.
    static constexpr std::uint32_t MaxHoldMs = 250;

    /// @p parts are out of date from @p nowMs.
    void want(std::uint8_t parts, std::uint32_t nowMs)
    {
        if (m_wanted == 0) {
            m_since = nowMs;
        }
        m_wanted = static_cast<std::uint8_t>(m_wanted | parts);
    }

    std::uint8_t wanted() const { return m_wanted; }

    /// How long the task may wait for a message: @p idleMs while nothing
    /// is wanted; none while the channel is; else until the pause after
    /// the last drawing is over.
    std::uint32_t waitMs(std::uint32_t nowMs, std::uint32_t idleMs) const
    {
        if (m_wanted == 0) {
            return idleMs;
        }
        if ((m_wanted & Channel) != 0) {
            return 0;
        }
        const std::uint32_t since = nowMs - m_lastEnd;
        const std::uint32_t left = since < m_pause ? m_pause - since : 0;
        return left < idleMs ? left : idleMs;
    }

    /// True when the channel is to go to the radio now: no message came in
    /// the last wait (@p quiet), or it has been held for MaxHoldMs.
    bool channelDue(std::uint32_t nowMs, bool quiet) const
    {
        return (m_wanted & Channel) != 0 && (quiet || nowMs - m_since >= MaxHoldMs);
    }

    /// True when the parts of the screen asked for are to be drawn now:
    /// the pause is over, and @p quiet or held for MaxHoldMs.
    bool drawingDue(std::uint32_t nowMs, bool quiet) const
    {
        if ((m_wanted & Drawing) == 0 || nowMs - m_lastEnd < m_pause) {
            return false;
        }
        return quiet || nowMs - m_since >= MaxHoldMs;
    }

    /// True if the channel was wanted; it no longer is.
    bool takeChannel()
    {
        const bool was = (m_wanted & Channel) != 0;
        m_wanted = static_cast<std::uint8_t>(m_wanted & ~Channel);
        return was;
    }

    /// The parts of the screen asked for; they no longer are.
    std::uint8_t takeDrawing()
    {
        const std::uint8_t parts = m_wanted & Drawing;
        m_wanted = static_cast<std::uint8_t>(m_wanted & ~Drawing);
        return parts;
    }

    /// A drawing ran from @p startMs to @p endMs.
    void drawn(std::uint32_t startMs, std::uint32_t endMs)
    {
        const std::uint32_t took = endMs - startMs;
        m_pause = took < MaxPauseMs ? took : MaxPauseMs;
        m_lastEnd = endMs;
    }

private:
    std::uint8_t m_wanted = 0;
    std::uint32_t m_since = 0;
    std::uint32_t m_lastEnd = 0;
    std::uint32_t m_pause = 0;
};

} // namespace dmm::app::ui
