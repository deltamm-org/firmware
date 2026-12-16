// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Tommi Tauriainen

#pragma once

#include "dmm/lib/format.h"
#include "dmm/services/band_plan.h"

#include <cstdint>
#include <string_view>

namespace dmm::services {

/// The D878UVII's transmit limits, set by a band code in its radio
/// information page. That 2 KB page is kept twice, at the start of two
/// 128 KB blocks; the copy in use is the first when its block is marked
/// valid as the codeplug's are, else the second. Byte 3 is the band code;
/// the model name, "D878UV2", is at 0x10. A copy without that name is not
/// used: the other one is read instead.
///
/// The band code's transmit ranges are cut to the ranges the board allows
/// at all. Its receive ranges are not used: receiving is limited by the
/// calibration only. An unknown band code, or a page that cannot be read, gives
/// UnknownBandPlan: no transmitting.
class D878Uv2Bands
{
public:
    static constexpr std::uint32_t CopyA = 0x02FA0000;
    static constexpr std::uint32_t CopyB = 0x02FC0000;
    static constexpr std::uint32_t BlockBytes = 0x20000;

    /// @p transmitWithin: the only frequencies the radio may transmit on,
    /// whatever its band code allows.
    explicit D878Uv2Bands(const FrequencyRanges &transmitWithin)
        : m_transmitWithin(transmitWithin)
    {
    }

    /// Reads the band code. Call once.
    bool load(Storage &storage);
    const BandPlan &plan() const { return m_plan; }
    std::string_view source() const { return m_source.view(); }

    /// The transmit ranges band code @p code sets, cut to
    /// @p transmitWithin; UnknownBandPlan for a code not known.
    static BandPlan planFor(std::uint8_t code, const FrequencyRanges &transmitWithin);

private:
    FrequencyRanges m_transmitWithin;
    BandPlan m_plan = UnknownBandPlan;
    lib::StaticString<48> m_source{"not read"};
};

} // namespace dmm::services
