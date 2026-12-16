// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Tommi Tauriainen

#include "dmm/services/d878uv2_bands.h"

#include <array>
#include <span>

namespace dmm::services {

namespace {

constexpr std::uint32_t MHz = 1'000'000;

// The start of the page: the band code at 3, the model name at 0x10.
constexpr std::uint32_t HeadBytes = 0x18;
constexpr std::uint32_t BandCodeAt = 3;
constexpr std::uint32_t ModelAt = 0x10;
constexpr std::string_view Model = "D878UV2";

// What each band code lets the radio transmit on, in whole MHz; up to
// three ranges each, unused ones zero.
constexpr std::uint16_t Codes[][3][2] = {
    {{136, 174}, {400, 480}},             // 0
    {{136, 174}, {400, 480}},             // 1
    {{144, 146}, {430, 440}},             // 2
    {{144, 146}, {430, 440}},             // 3
    {{144, 146}, {434, 438}},             // 4
    {{144, 146}, {434, 437}},             // 5
    {{136, 174}, {446, 447}},             // 6
    {{144, 148}, {420, 450}},             // 7
    {{136, 174}, {400, 470}},             // 8
    {{144, 146}, {430, 432}},             // 9
    {{144, 148}, {430, 450}},             // 10
    {{136, 174}, {400, 520}},             // 11
    {{136, 174}, {400, 490}},             // 12
    {{136, 174}, {403, 470}},             // 13
    {{136, 174}, {220, 225}, {400, 520}}, // 14
    {{144, 148}, {420, 520}},             // 15
    {{144, 147}, {430, 440}},             // 16
    {{136, 174}},                         // 17
};

FrequencyRanges ranges(const std::uint16_t (&mhz)[3][2])
{
    FrequencyRanges out;
    for (const auto &r : mhz) {
        if (r[1] != 0) {
            out.add({r[0] * MHz, r[1] * MHz});
        }
    }
    return out;
}

// The block is marked valid in its last 8 bytes: not superseded in the
// first four, valid in the last four.
bool markedValid(Storage &storage, std::uint32_t block)
{
    std::array<std::uint8_t, 8> m{};
    if (!readable(storage.read(block + D878Uv2Bands::BlockBytes - static_cast<std::uint32_t>(m.size()), m))) {
        return false;
    }
    const bool valid = m[4] == 0x55 && m[5] == 0x55 && m[6] == 0xAA && m[7] == 0xAA;
    const bool superseded = m[0] == 0xAA && m[1] == 0xAA && m[2] == 0x55 && m[3] == 0x55;
    return valid && !superseded;
}

bool namesModel(const std::array<std::uint8_t, HeadBytes> &head)
{
    for (std::size_t i = 0; i < Model.size(); ++i) {
        if (head[ModelAt + i] != static_cast<std::uint8_t>(Model[i])) {
            return false;
        }
    }
    return true;
}

} // namespace

BandPlan D878Uv2Bands::planFor(std::uint8_t code, const FrequencyRanges &transmitWithin)
{
    if (code >= std::size(Codes)) {
        return UnknownBandPlan;
    }
    return {ranges(Codes[code]).within(transmitWithin)};
}

bool D878Uv2Bands::load(Storage &storage)
{
    m_plan = UnknownBandPlan;
    m_source.clear();
    const bool firstValid = markedValid(storage, CopyA);
    const std::uint32_t copies[] = {firstValid ? CopyA : CopyB, firstValid ? CopyB : CopyA};
    bool anyRead = false;
    for (const std::uint32_t copy : copies) {
        std::array<std::uint8_t, HeadBytes> head{};
        // A page the flash's check flags is still used: the model name
        // tells whether it is right.
        if (!readable(storage.read(copy, head))) {
            continue;
        }
        anyRead = true;
        if (!namesModel(head)) {
            continue;
        }
        const std::uint8_t code = head[BandCodeAt];
        m_source << (copy == CopyA ? "copy A" : "copy B") << ", band code " << code;
        if (code >= std::size(Codes)) {
            m_source << ", not known";
            return true;
        }
        m_plan = planFor(code, m_transmitWithin);
        return true;
    }
    m_source << (anyRead ? "no radio information page" : "could not be read");
    return anyRead;
}

} // namespace dmm::services
