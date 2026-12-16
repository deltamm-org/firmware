// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Tommi Tauriainen

#pragma once

#include "dmm/services/storage.h"

#include <array>
#include <concepts>
#include <cstddef>
#include <cstdint>
#include <initializer_list>
#include <span>
#include <string_view>

namespace dmm::services {

/// Frequencies from lowHz to highHz, both included.
struct FrequencyRange
{
    std::uint32_t lowHz = 0;
    std::uint32_t highHz = 0;

    constexpr bool contains(std::uint32_t hz) const { return hz >= lowHz && hz <= highHz; }
};

/// A few frequency ranges.
class FrequencyRanges
{
public:
    static constexpr std::size_t MaxRanges = 4;

    constexpr FrequencyRanges() = default;
    /// Keeps the first MaxRanges of @p ranges.
    constexpr FrequencyRanges(std::initializer_list<FrequencyRange> ranges)
    {
        for (const FrequencyRange &r : ranges) {
            add(r);
        }
    }

    /// Adds @p range; false when there is no room or it is empty.
    constexpr bool add(FrequencyRange range)
    {
        if (m_count == MaxRanges || range.lowHz > range.highHz) {
            return false;
        }
        m_ranges[m_count++] = range;
        return true;
    }

    constexpr bool contains(std::uint32_t hz) const
    {
        for (std::size_t i = 0; i < m_count; ++i) {
            if (m_ranges[i].contains(hz)) {
                return true;
            }
        }
        return false;
    }

    /// What of these ranges lies within @p limits too; when that needs more
    /// than MaxRanges, only the first MaxRanges of it.
    constexpr FrequencyRanges within(const FrequencyRanges &limits) const
    {
        FrequencyRanges out;
        for (const FrequencyRange &a : view()) {
            for (const FrequencyRange &b : limits.view()) {
                out.add({a.lowHz > b.lowHz ? a.lowHz : b.lowHz, a.highHz < b.highHz ? a.highHz : b.highHz});
            }
        }
        return out;
    }

    constexpr bool empty() const { return m_count == 0; }
    constexpr std::span<const FrequencyRange> view() const { return {m_ranges.data(), m_count}; }

private:
    std::array<FrequencyRange, MaxRanges> m_ranges{};
    std::size_t m_count = 0;
};

/// Where the radio may transmit. Receiving is not limited by it.
struct BandPlan
{
    FrequencyRanges transmit;

    constexpr bool canTransmit(std::uint32_t hz) const { return transmit.contains(hz); }
};

/// The plan while the radio's own is not known: transmit nowhere.
inline constexpr BandPlan UnknownBandPlan{};

/// The radio's own transmit limits, kept in its storage. The board names the
/// type (dmm/board/parts.h).
///
/// - load(storage): reads them; false when storage could not be read.
///   Called once, before any other task reads the plan.
/// - plan(): the limits read, or UnknownBandPlan when they could not be
///   read or are not understood. Read-only once load() returned.
/// - source(): where the limits came from, for the log.
template <class T>
concept BandLimits = requires(T &bands, const T &read, Storage &storage) {
    { bands.load(storage) } -> std::same_as<bool>;
    { read.plan() } -> std::same_as<const BandPlan &>;
    { read.source() } -> std::same_as<std::string_view>;
};

} // namespace dmm::services
