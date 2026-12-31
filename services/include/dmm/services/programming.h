// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Henri Lavikainen

#pragma once

#include "dmm/lib/fn_ref.h"
#include "dmm/os/os.h"

#include <concepts>
#include <cstdint>
#include <span>

namespace dmm::services {

/// What a PC is writing to the radio.
enum class PcWrite : std::uint8_t
{
    None,
    Contacts, // the contact list
    Codeplug,
};

/// The radio's own PC programming protocol, served on the data port next
/// to DeltaMM's protocol; the board names it (dmm/board/parts.h).
///
/// - feed(bytes, now, write): takes received bytes, replies through
///   @p write. Outside program mode it only watches for the command that
///   enters it.
/// - active(now): in program mode, where every byte on the port is this
///   protocol's.
/// - writing(): what the PC is writing, from its first data until program
///   mode ends; the radio is to stay on meanwhile.
/// - takeCodeplugChanged(): true once after the PC wrote the codeplug; the
///   radio then starts again to use it.
template <typename T>
concept Programming = requires(T &p, std::span<const std::uint8_t> bytes, os::Ticks now,
    lib::FnRef<void(std::span<const std::uint8_t>)> write) {
    p.feed(bytes, now, write);
    { p.active(now) } -> std::same_as<bool>;
    { p.writing() } -> std::same_as<PcWrite>;
    { p.takeCodeplugChanged() } -> std::same_as<bool>;
};

} // namespace dmm::services
