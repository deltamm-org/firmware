// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Tommi Tauriainen

#include "dmm/services/power.h"

#include <cstddef>

namespace dmm::services::power {

namespace {

constexpr auto Reasons = static_cast<std::size_t>(AwakeReason::Count);

os::Mutex stateLock;
std::uint32_t held = 0;
os::Ticks lastActivity = 0;
os::Ticks lastRelease[Reasons] = {};
// Reasons released at least once; the others have no release time.
std::uint32_t released = 0;

constexpr std::uint32_t bit(AwakeReason reason)
{
    return 1u << static_cast<unsigned>(reason);
}

// Under stateLock. Idle since the last activity or the last release of a
// reason that counts; 0 while one is held.
os::Ticks idleCounting(std::uint32_t counted)
{
    if ((held & counted) != 0) {
        return 0;
    }
    const os::Ticks now = os::nowMs();
    os::Ticks idle = now - lastActivity;
    for (std::size_t i = 0; i < Reasons; ++i) {
        if ((counted & released & (1u << i)) != 0 && now - lastRelease[i] < idle) {
            idle = now - lastRelease[i];
        }
    }
    return idle;
}

} // namespace

std::string_view name(AwakeReason reason)
{
    switch (reason) {
    case AwakeReason::Transmit:
        return "transmit";
    case AwakeReason::Call:
        return "call";
    case AwakeReason::Scan:
        return "scan";
    case AwakeReason::Tone:
        return "tone";
    case AwakeReason::UsbLink:
        return "usb";
    case AwakeReason::Display:
        return "display";
    case AwakeReason::Count:
        break;
    }
    return "?";
}

void hold(AwakeReason reason)
{
    stateLock.lock();
    held |= bit(reason);
    stateLock.unlock();
}

void release(AwakeReason reason)
{
    stateLock.lock();
    if ((held & bit(reason)) != 0) {
        held &= ~bit(reason);
        lastRelease[static_cast<std::size_t>(reason)] = os::nowMs();
        released |= bit(reason);
    }
    stateLock.unlock();
}

bool isHeld(AwakeReason reason)
{
    return (heldMask() & bit(reason)) != 0;
}

std::uint32_t heldMask()
{
    stateLock.lock();
    const std::uint32_t mask = held;
    stateLock.unlock();
    return mask;
}

void activity()
{
    stateLock.lock();
    lastActivity = os::nowMs();
    stateLock.unlock();
}

os::Ticks idleForMs()
{
    stateLock.lock();
    const os::Ticks idle = idleCounting(~0u);
    stateLock.unlock();
    return idle;
}

os::Ticks idleForMs(AwakeReason ignored)
{
    stateLock.lock();
    const os::Ticks idle = idleCounting(~bit(ignored));
    stateLock.unlock();
    return idle;
}

} // namespace dmm::services::power
