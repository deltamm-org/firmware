// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Tommi Tauriainen

#pragma once

#include "dmm/os/os.h"

#include <cstdint>

namespace dmm::app::radio {

/// The DMR call being received. When its signal is lost the call is held
/// for a while instead of ending: bursts of the same call within the hold
/// carry it on, and it ends once the hold runs out. A held call is still a
/// call in progress.
class ReceivedCall
{
public:
    /// How long a call is held after its signal is lost.
    static constexpr os::Ticks HoldMs = 2000;

    /// A call is in progress, held or not.
    bool active() const { return m_active; }
    /// Its signal is lost and it is held.
    bool held() const { return m_active && m_held; }
    std::uint32_t source() const { return m_source; }
    std::uint32_t destination() const { return m_destination; }
    os::Ticks startedMs() const { return m_startedMs; }

    /// Whether a call from @p source to @p destination is the one in
    /// progress.
    bool same(std::uint32_t source, std::uint32_t destination) const
    {
        return m_active && source == m_source && destination == m_destination;
    }

    /// A new call starts at @p nowMs.
    void start(std::uint32_t source, std::uint32_t destination, os::Ticks nowMs)
    {
        m_active = true;
        m_held = false;
        m_source = source;
        m_destination = destination;
        m_startedMs = nowMs;
    }

    /// How long the call has been held at @p nowMs; 0 while it is not.
    os::Ticks heldMs(os::Ticks nowMs) const { return held() ? nowMs - m_heldSinceMs : 0; }

    /// A burst of the call was heard: a hold ends. True if it was held.
    bool heard()
    {
        const bool was = held();
        m_held = false;
        return was;
    }

    /// The call's signal was lost at @p nowMs: the hold starts. A hold
    /// already running goes on from its own start. True if it started now.
    bool lost(os::Ticks nowMs)
    {
        if (!m_active || m_held) {
            return false;
        }
        m_held = true;
        m_heldSinceMs = nowMs;
        return true;
    }

    /// How long the call has lasted at @p nowMs: while it is held, up to
    /// the loss of its signal.
    os::Ticks lengthMs(os::Ticks nowMs) const { return (held() ? m_heldSinceMs : nowMs) - m_startedMs; }

    /// Whether the hold has run out at @p nowMs: the call is over.
    bool expired(os::Ticks nowMs) const { return held() && heldMs(nowMs) >= HoldMs; }

    /// The call is over.
    void end()
    {
        m_active = false;
        m_held = false;
    }

private:
    bool m_active = false;
    bool m_held = false;
    std::uint32_t m_source = 0;
    std::uint32_t m_destination = 0;
    os::Ticks m_startedMs = 0;
    os::Ticks m_heldSinceMs = 0;
};

} // namespace dmm::app::radio
