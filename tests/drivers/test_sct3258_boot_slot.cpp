// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Henri Lavikainen

#include "dmm/drivers/baseband/sct3258_boot_slot.h"

#include <doctest/doctest.h>

#include <array>
#include <cstring>

using namespace dmm::drivers::baseband;

namespace {

constexpr std::array<std::uint8_t, Sct3258BootSlot::Capacity> program()
{
    std::array<std::uint8_t, Sct3258BootSlot::Capacity> p{};
    for (std::size_t i = 0; i < p.size(); ++i) {
        p[i] = static_cast<std::uint8_t>(i * 7 + 3);
    }
    return p;
}

constexpr std::array<std::uint8_t, Sct3258BootSlot::Capacity> Program = program();

} // namespace

TEST_CASE("an empty boot slot holds no program")
{
    constexpr Sct3258BootSlot slot = makeSct3258BootSlot();
    CHECK(std::memcmp(slot.magic, "DMM-SCT3258-BOOT", 16) == 0);
    CHECK(slot.version == 1);
    CHECK(slot.capacity == 2048);
    CHECK(slot.length == 0);
    CHECK(slot.crc == 0);
    CHECK(sct3258BootProgram(slot).empty());
}

TEST_CASE("a filled boot slot gives its program while the CRC matches")
{
    Sct3258BootSlot slot = makeSct3258BootSlot(Program);
    CHECK(slot.length == 2048);
    CHECK(slot.crc == dmm::lib::crc32(Program.data(), Program.size()));
    const auto found = sct3258BootProgram(slot);
    REQUIRE(found.size() == 2048);
    CHECK(found.data() == slot.data);
    CHECK(std::memcmp(found.data(), Program.data(), Program.size()) == 0);

    slot.data[100] ^= 1;
    CHECK(sct3258BootProgram(slot).empty());
    slot.data[100] ^= 1;
    slot.length = 2047;
    CHECK(sct3258BootProgram(slot).empty());
    slot.length = 2048;
    slot.capacity = 4096;
    CHECK(sct3258BootProgram(slot).empty());
    slot.capacity = 2048;
    CHECK(sct3258BootProgram(slot).size() == 2048);
}
