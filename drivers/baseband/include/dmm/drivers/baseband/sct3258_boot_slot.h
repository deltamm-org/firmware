// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Henri Lavikainen

#pragma once

#include "dmm/lib/crc32.h"

#include <cstddef>
#include <cstdint>
#include <span>

namespace dmm::drivers::baseband {

/// The place in a firmware image that holds the SCT3258's 2 KB boot
/// program. An image can carry the slot empty and have it filled after
/// linking. Layout (little-endian): docs/sct3258-boot-slot.md.
struct Sct3258BootSlot
{
    static constexpr std::size_t MagicSize = 16;
    static constexpr std::uint32_t FormatVersion = 1;
    static constexpr std::uint32_t Capacity = 2048;

    std::uint8_t magic[MagicSize];
    std::uint32_t version;
    std::uint32_t capacity;
    /// 0 when empty, Capacity when filled.
    std::uint32_t length;
    /// CRC-32 (zlib) of data; 0 when empty.
    std::uint32_t crc;
    std::uint8_t data[Capacity];
};

static_assert(sizeof(Sct3258BootSlot) == 2080 && alignof(Sct3258BootSlot) == 4);
static_assert(offsetof(Sct3258BootSlot, version) == 16 && offsetof(Sct3258BootSlot, length) == 24 &&
    offsetof(Sct3258BootSlot, crc) == 28 && offsetof(Sct3258BootSlot, data) == 32);

/// "DMM-SCT3258-BOOT", without a terminating NUL.
inline constexpr std::uint8_t Sct3258BootSlotMagic[Sct3258BootSlot::MagicSize] = {
    'D', 'M', 'M', '-', 'S', 'C', 'T', '3', '2', '5', '8', '-', 'B', 'O', 'O', 'T'};

/// An empty slot.
constexpr Sct3258BootSlot makeSct3258BootSlot()
{
    Sct3258BootSlot slot{};
    for (std::size_t i = 0; i < Sct3258BootSlot::MagicSize; ++i) {
        slot.magic[i] = Sct3258BootSlotMagic[i];
    }
    slot.version = Sct3258BootSlot::FormatVersion;
    slot.capacity = Sct3258BootSlot::Capacity;
    return slot;
}

/// A slot filled with @p program.
constexpr Sct3258BootSlot makeSct3258BootSlot(std::span<const std::uint8_t, Sct3258BootSlot::Capacity> program)
{
    Sct3258BootSlot slot = makeSct3258BootSlot();
    for (std::size_t i = 0; i < Sct3258BootSlot::Capacity; ++i) {
        slot.data[i] = program[i];
    }
    slot.length = Sct3258BootSlot::Capacity;
    slot.crc = lib::crc32(slot.data, Sct3258BootSlot::Capacity);
    return slot;
}

/// The boot program in @p slot, or empty unless the slot is filled and
/// its CRC matches.
constexpr std::span<const std::uint8_t> sct3258BootProgram(const Sct3258BootSlot &slot)
{
    if (slot.capacity != Sct3258BootSlot::Capacity || slot.length != slot.capacity || lib::crc32(slot.data, Sct3258BootSlot::Capacity) != slot.crc) {
        return {};
    }
    return {slot.data, Sct3258BootSlot::Capacity};
}

} // namespace dmm::drivers::baseband
