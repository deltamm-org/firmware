// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Tommi Tauriainen

#pragma once

#include <cstddef>
#include <cstdint>

namespace dmm::services {

/// What the volume knob's steps span: the all-round range, from very quiet to
/// loud, or one of the codeplug's maximum volume levels.
enum class VolumeRange : std::uint8_t
{
    AllRound,
    Indoor, // very quiet
    Level1,
    Level2,
    Level3,
    Level4,
    Level5,
    Level6,
    Level7,
    Level8, // loudest
    Count,
};
inline constexpr std::size_t VolumeRanges = static_cast<std::size_t>(VolumeRange::Count);

} // namespace dmm::services
