// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Tommi Tauriainen

#pragma once

#include <cstdint>

namespace dmm::services {

/// Battery save while receiving, on FM and DMR alike: once the radio has
/// been idle for StartAfterMs, the receiver runs in a cycle of the mode's
/// period. It looks for a signal for LookMs, then sleeps for the rest of
/// the period. A signal heard keeps it awake, and so does a hold for a
/// while after one; once neither is left it sleeps a whole sleep at once.
/// Activity or a receiver that is not receiving ends the cycle.
class BatterySaver
{
public:
    static constexpr std::uint32_t StartAfterMs = 5000;
    static constexpr std::uint32_t LookMs = 80;

    enum class Action : std::uint8_t
    {
        None,
        Sleep, // switch the receiver off
        Wake,  // switch it back on
    };

    /// 0 = off; 1 = a 360 ms period (about a DMR voice superframe); 2 = a
    /// 180 ms period, shorter sleeps. Out-of-range modes count as 1.
    void setMode(std::uint8_t mode) { m_mode = mode <= 2 ? mode : 1; }
    std::uint8_t mode() const { return m_mode; }

    static constexpr std::uint32_t periodMs(std::uint8_t mode) { return mode == 2 ? 180 : 360; }
    static constexpr std::uint32_t sleepMs(std::uint8_t mode) { return periodMs(mode) - LookMs; }

    /// Keeps the receiver awake until @p ms after @p nowMs, or longer if a
    /// hold already reaches further. A cycle that runs wakes it at the next
    /// update().
    void holdFor(std::uint32_t nowMs, std::uint32_t ms)
    {
        const std::uint32_t until = nowMs + ms;
        if (!m_held || static_cast<std::int32_t>(until - m_heldUntil) > 0) {
            m_heldUntil = until;
        }
        m_held = true;
    }

    /// One step at @p nowMs. @p idleMs: how long the radio has been idle
    /// (0 while busy). @p receiverOn: the receiver is receiving or asleep
    /// in battery save. @p signal: a signal is heard now.
    Action update(std::uint32_t nowMs, std::uint32_t idleMs, bool receiverOn, bool signal)
    {
        if (m_held && static_cast<std::int32_t>(nowMs - m_heldUntil) >= 0) {
            m_held = false;
        }
        if (m_mode == 0 || !receiverOn || idleMs < StartAfterMs) {
            const bool wasAsleep = m_asleep;
            m_active = false;
            m_asleep = false;
            return wasAsleep && receiverOn ? Action::Wake : Action::None;
        }
        const bool awake = signal || m_held;
        if (!m_active) {
            if (awake) {
                return Action::None;
            }
            m_active = true;
            return sleep(nowMs);
        }
        const bool due = static_cast<std::int32_t>(nowMs - m_until) >= 0;
        if (m_asleep) {
            if (!due && !awake) {
                return Action::None;
            }
            m_asleep = false;
            m_until = nowMs + LookMs;
            return Action::Wake;
        }
        if (!due || awake) {
            return Action::None;
        }
        return sleep(nowMs);
    }

    /// The receiver is awake at @p nowMs after a wake that took a while, a
    /// retune or a command: a running cycle goes on with a whole look from
    /// then.
    void lookFrom(std::uint32_t nowMs)
    {
        if (m_active) {
            m_asleep = false;
            m_until = nowMs + LookMs;
        }
    }

    /// Whether update() at @p nowMs, with @p signal and the radio still
    /// idle, puts the receiver to sleep: a running cycle's look is over and
    /// nothing keeps the receiver awake.
    bool sleepDue(std::uint32_t nowMs, bool signal) const
    {
        const bool held = m_held && static_cast<std::int32_t>(nowMs - m_heldUntil) < 0;
        return m_active && !m_asleep && !signal && !held && static_cast<std::int32_t>(nowMs - m_until) >= 0;
    }

    /// Cycling: the receiver sleeps and looks in turn.
    bool active() const { return m_active; }
    bool asleep() const { return m_asleep; }
    /// A hold keeps the receiver awake.
    bool held() const { return m_held; }
    /// When update() next has something to do while active: the end of a
    /// sleep or of a look.
    std::uint32_t nextChangeMs() const { return m_until; }
    /// Sleeps since start.
    std::uint32_t cycles() const { return m_cycles; }

private:
    Action sleep(std::uint32_t nowMs)
    {
        m_asleep = true;
        m_until = nowMs + sleepMs(m_mode);
        ++m_cycles;
        return Action::Sleep;
    }

    std::uint8_t m_mode = 0;
    bool m_active = false;
    bool m_asleep = false;
    bool m_held = false;
    std::uint32_t m_until = 0;
    std::uint32_t m_heldUntil = 0;
    std::uint32_t m_cycles = 0;
};

/// How long a carrier that opens nothing keeps the receiver awake: a
/// window from when it is first heard, through dropouts shorter than
/// DropoutMs. Gone longer, or gone after its window, a carrier that comes
/// back is a new one.
class CarrierHold
{
public:
    static constexpr std::uint32_t DropoutMs = 500;
    /// A carrier heard after this long with no step is a new one: the
    /// receiver was on another channel for longer than a battery save cycle
    /// with a look at each of two, and their set-ups.
    static constexpr std::uint32_t AwayMs = BatterySaver::periodMs(1) + 3 * BatterySaver::LookMs;

    /// One step at @p nowMs with the carrier @p heard or not and a window
    /// of @p windowMs; true while the carrier holds.
    bool update(std::uint32_t nowMs, bool heard, std::uint32_t windowMs)
    {
        m_started = false;
        const bool unseen = nowMs - m_stepMs >= AwayMs;
        m_stepMs = nowMs;
        if (heard) {
            if (!m_heard || unseen) {
                m_heard = true;
                m_started = true;
                m_sinceMs = nowMs;
            }
            m_atMs = nowMs;
        } else if (m_heard && (nowMs - m_sinceMs >= windowMs || nowMs - m_atMs >= DropoutMs)) {
            m_heard = false;
        }
        return holds(nowMs, windowMs);
    }
    /// Whether the carrier holds at @p nowMs, with no new step: while it is
    /// not known whether it is heard.
    bool holds(std::uint32_t nowMs, std::uint32_t windowMs) const
    {
        return m_heard && nowMs - m_sinceMs < windowMs && nowMs - m_atMs < DropoutMs;
    }
    /// A carrier is on: the last step heard it, or it has been gone for
    /// less than DropoutMs and its window still runs.
    bool present() const { return m_heard; }
    /// The last step found a new carrier.
    bool started() const { return m_started; }
    /// When the carrier on now started.
    std::uint32_t sinceMs() const { return m_sinceMs; }
    /// A carrier is on and was heard less than DropoutMs before @p nowMs.
    bool lately(std::uint32_t nowMs) const { return m_heard && nowMs - m_atMs < DropoutMs; }

    /// Nothing heard; the next carrier is a new one.
    void reset()
    {
        m_heard = false;
        m_started = false;
    }

private:
    bool m_heard = false;
    bool m_started = false;
    std::uint32_t m_stepMs = 0;
    std::uint32_t m_sinceMs = 0;
    std::uint32_t m_atMs = 0;
};

} // namespace dmm::services
