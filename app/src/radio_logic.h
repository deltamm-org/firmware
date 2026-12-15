// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Tommi Tauriainen

#pragma once

// Decisions of the radio task that need no hardware, apart so that host
// tests reach them.

#include "dmm/os/os.h"

#include <atomic>
#include <cstdint>

namespace dmm::app::radio::logic {

/// The PTT key as the radio task follows it. The UI task sets the key's
/// latest state; the radio task acts on that state when it looks, never on
/// each press and release, so nothing is replayed and a release cannot be
/// lost.
class PttKey
{
public:
    enum class Action : std::uint8_t
    {
        None,
        Start, // a press not acted on yet, the key still down
        Stop,  // the key is up: no transmission by it goes on
    };

    /// UI task.
    void press()
    {
        // Down before the count: a press the radio task sees counted is
        // down unless already released.
        m_down.store(true);
        m_presses.fetch_add(1);
    }
    void release() { m_down.store(false); }

    /// Radio task: what to do now. A press already released when the task
    /// looks is skipped.
    Action next()
    {
        const std::uint32_t presses = m_presses.load();
        const bool down = m_down.load();
        if (presses != m_taken) {
            m_taken = presses;
            m_held = down;
            return down ? Action::Start : Action::Stop;
        }
        if (m_held && !down) {
            m_held = false;
            return Action::Stop;
        }
        return Action::None;
    }

    /// Radio task: the press last acted on is over (released, or released
    /// and pressed again): a call it asked for must not go on the air.
    bool released() const { return m_held && (!m_down.load() || m_presses.load() != m_taken); }

    /// Radio task: next() has something to do.
    bool changed() const { return m_presses.load() != m_taken || (m_held && !m_down.load()); }

private:
    std::atomic<bool> m_down{false};
    std::atomic<std::uint32_t> m_presses{0};
    // The radio task's own.
    std::uint32_t m_taken = 0;
    bool m_held = false;
};

/// The latest value one task sets for another: a newer one replaces one
/// not taken yet.
template <class T>
class Latest
{
public:
    void set(const T &value)
    {
        m_lock.lock();
        m_value = value;
        m_waiting.store(true);
        m_lock.unlock();
    }

    /// The value set since the last take, if any.
    bool take(T &out)
    {
        if (!m_waiting.load()) {
            return false;
        }
        m_lock.lock();
        out = m_value;
        m_waiting.store(false);
        m_lock.unlock();
        return true;
    }

    bool waiting() const { return m_waiting.load(); }

private:
    os::Mutex m_lock;
    T m_value{};
    std::atomic<bool> m_waiting{false};
};

} // namespace dmm::app::radio::logic
