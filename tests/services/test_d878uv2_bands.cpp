// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Tommi Tauriainen

#include "dmm/services/d878uv2_bands.h"

#include <doctest/doctest.h>

#include <initializer_list>
#include <map>

using dmm::services::BandPlan;
using dmm::services::D878Uv2Bands;
using dmm::services::FrequencyRanges;
using dmm::services::Storage;
using dmm::services::StorageInfo;
using dmm::services::StorageResult;

namespace {

constexpr std::uint32_t MHz = 1'000'000;
constexpr FrequencyRanges Amateur{{144 * MHz, 148 * MHz}, {420 * MHz, 450 * MHz}};

// Unwritten bytes read 0xFF, as on an erased chip.
class SparseStorage final : public Storage
{
public:
    std::map<std::uint32_t, std::uint8_t> bytes;
    StorageResult result = StorageResult::Ok;

    StorageInfo info() override { return {true, 0, 0, 0, 0}; }
    StorageResult read(std::uint32_t address, std::span<std::uint8_t> data, bool) override
    {
        for (std::size_t i = 0; i < data.size(); ++i) {
            const auto it = bytes.find(address + static_cast<std::uint32_t>(i));
            data[i] = it != bytes.end() ? it->second : 0xFF;
        }
        return result;
    }

    void put(std::uint32_t address, std::initializer_list<std::uint8_t> values)
    {
        for (const std::uint8_t v : values) {
            bytes[address++] = v;
        }
    }
    // A radio information copy with band code @p code.
    void page(std::uint32_t copy, std::uint8_t code)
    {
        put(copy, {0, 0, 0, code});
        put(copy + 0x10, {'D', '8', '7', '8', 'U', 'V', '2'});
    }
    void markValid(std::uint32_t block) { put(block + 0x1FFF8, {0xFF, 0xFF, 0xFF, 0xFF, 0x55, 0x55, 0xAA, 0xAA}); }
};

} // namespace

TEST_CASE("frequency ranges: contains both ends; within keeps only the overlap")
{
    const FrequencyRanges r{{136 * MHz, 174 * MHz}, {400 * MHz, 480 * MHz}};
    CHECK(r.contains(136 * MHz));
    CHECK(r.contains(174 * MHz));
    CHECK_FALSE(r.contains(174 * MHz + 1));
    CHECK_FALSE(r.contains(300 * MHz));
    const FrequencyRanges cut = r.within(Amateur);
    REQUIRE(cut.view().size() == 2);
    CHECK(cut.view()[0].lowHz == 144 * MHz);
    CHECK(cut.view()[0].highHz == 148 * MHz);
    CHECK(cut.view()[1].lowHz == 420 * MHz);
    CHECK(cut.view()[1].highHz == 450 * MHz);
    CHECK(FrequencyRanges{{220 * MHz, 225 * MHz}}.within(Amateur).empty());
}

TEST_CASE("band codes: each region's own transmit limits, within the amateur bands")
{
    // 144-146 and 430-440 MHz.
    const BandPlan two = D878Uv2Bands::planFor(2, Amateur);
    CHECK(two.canTransmit(145'500'000));
    CHECK(two.canTransmit(439'000'000));
    CHECK_FALSE(two.canTransmit(147'000'000));
    CHECK_FALSE(two.canTransmit(445'000'000));
    // 144-148 and 420-450 MHz.
    const BandPlan seven = D878Uv2Bands::planFor(7, Amateur);
    CHECK(seven.canTransmit(147'000'000));
    CHECK(seven.canTransmit(425'000'000));
    CHECK(seven.canTransmit(445'000'000));
    CHECK_FALSE(seven.canTransmit(155'000'000));
    // 144-146 and 434-438 MHz.
    const BandPlan four = D878Uv2Bands::planFor(4, Amateur);
    CHECK(four.canTransmit(436'000'000));
    CHECK_FALSE(four.canTransmit(432'000'000));
    // 144-146 and 434-437 MHz.
    const BandPlan five = D878Uv2Bands::planFor(5, Amateur);
    CHECK(five.canTransmit(437'000'000));
    CHECK_FALSE(five.canTransmit(438'000'000));
    // 136-174 MHz only, cut to 144-148.
    const BandPlan seventeen = D878Uv2Bands::planFor(17, Amateur);
    CHECK(seventeen.canTransmit(145'000'000));
    CHECK_FALSE(seventeen.canTransmit(435'000'000));
}

TEST_CASE("band codes: wide transmit ranges are cut to the amateur bands")
{
    const BandPlan open = D878Uv2Bands::planFor(0, Amateur);
    CHECK_FALSE(open.canTransmit(155'000'000));
    CHECK_FALSE(open.canTransmit(470'000'000));
    CHECK(open.canTransmit(147'000'000));
    CHECK(open.canTransmit(421'000'000));
    const BandPlan withTwoTwenty = D878Uv2Bands::planFor(14, Amateur);
    CHECK_FALSE(withTwoTwenty.canTransmit(223'000'000));
    CHECK(withTwoTwenty.canTransmit(146'000'000));
}

TEST_CASE("band codes: an unknown code never transmits")
{
    const BandPlan unknown = D878Uv2Bands::planFor(18, Amateur);
    CHECK_FALSE(unknown.canTransmit(145'500'000));
    CHECK_FALSE(unknown.canTransmit(433'500'000));
}

TEST_CASE("radio information: the copy marked valid gives the band code")
{
    SparseStorage s;
    s.page(D878Uv2Bands::CopyA, 2);
    s.page(D878Uv2Bands::CopyB, 7);
    s.markValid(D878Uv2Bands::CopyA);
    D878Uv2Bands bands{Amateur};
    REQUIRE(bands.load(s));
    CHECK(bands.source() == "copy A, band code 2");
    CHECK_FALSE(bands.plan().canTransmit(147'000'000));
    CHECK(bands.plan().canTransmit(145'000'000));

    SparseStorage b;
    b.page(D878Uv2Bands::CopyA, 2);
    b.page(D878Uv2Bands::CopyB, 7);
    b.markValid(D878Uv2Bands::CopyB);
    REQUIRE(bands.load(b));
    CHECK(bands.source() == "copy B, band code 7");
    CHECK(bands.plan().canTransmit(147'000'000));
}

TEST_CASE("radio information: a copy marked valid and then superseded is not used")
{
    SparseStorage s;
    s.page(D878Uv2Bands::CopyA, 7);
    s.page(D878Uv2Bands::CopyB, 2);
    s.markValid(D878Uv2Bands::CopyA);
    s.put(D878Uv2Bands::CopyA + 0x1FFF8, {0xAA, 0xAA, 0x55, 0x55});
    s.markValid(D878Uv2Bands::CopyB);
    D878Uv2Bands bands{Amateur};
    REQUIRE(bands.load(s));
    CHECK(bands.source() == "copy B, band code 2");
    CHECK_FALSE(bands.plan().canTransmit(147'000'000));
}

TEST_CASE("radio information: with neither copy marked valid, the second is read first")
{
    SparseStorage s;
    s.page(D878Uv2Bands::CopyA, 7);
    s.page(D878Uv2Bands::CopyB, 2);
    s.put(D878Uv2Bands::CopyA + 0x1FFF8, {0xAA, 0xAA, 0x55, 0x55, 0x55, 0x55, 0xAA, 0xAA});
    D878Uv2Bands bands{Amateur};
    REQUIRE(bands.load(s));
    CHECK(bands.source() == "copy B, band code 2");
    CHECK_FALSE(bands.plan().canTransmit(147'000'000));

    // A second copy without the model name gives way to the first.
    SparseStorage firstOnly;
    firstOnly.page(D878Uv2Bands::CopyA, 2);
    REQUIRE(bands.load(firstOnly));
    CHECK(bands.source() == "copy A, band code 2");
    CHECK(bands.plan().canTransmit(145'000'000));
}

TEST_CASE("radio information: a valid copy without the model name gives way to the other")
{
    SparseStorage s;
    s.put(D878Uv2Bands::CopyA, {0, 0, 0, 0});
    s.page(D878Uv2Bands::CopyB, 2);
    s.markValid(D878Uv2Bands::CopyA);
    D878Uv2Bands bands{Amateur};
    REQUIRE(bands.load(s));
    CHECK(bands.source() == "copy B, band code 2");
    CHECK(bands.plan().canTransmit(145'000'000));
}

TEST_CASE("radio information: missing, unknown or unreadable, the radio never transmits")
{
    D878Uv2Bands bands{Amateur};
    SparseStorage blank;
    CHECK(bands.load(blank));
    CHECK(bands.source() == "no radio information page");
    CHECK_FALSE(bands.plan().canTransmit(145'000'000));

    SparseStorage unknown;
    unknown.page(D878Uv2Bands::CopyA, 0x40);
    unknown.markValid(D878Uv2Bands::CopyA);
    CHECK(bands.load(unknown));
    CHECK(bands.source() == "copy A, band code 64, not known");
    CHECK_FALSE(bands.plan().canTransmit(145'000'000));

    // The first code past the last one known.
    SparseStorage past;
    past.page(D878Uv2Bands::CopyA, 18);
    past.markValid(D878Uv2Bands::CopyA);
    CHECK(bands.load(past));
    CHECK(bands.source() == "copy A, band code 18, not known");
    CHECK_FALSE(bands.plan().canTransmit(145'000'000));

    // A known plan read before is not kept.
    SparseStorage good;
    good.page(D878Uv2Bands::CopyA, 2);
    good.markValid(D878Uv2Bands::CopyA);
    REQUIRE(bands.load(good));
    SparseStorage failing;
    failing.page(D878Uv2Bands::CopyA, 2);
    failing.markValid(D878Uv2Bands::CopyA);
    failing.result = StorageResult::Timeout;
    CHECK_FALSE(bands.load(failing));
    CHECK(bands.source() == "could not be read");
    CHECK_FALSE(bands.plan().canTransmit(145'000'000));
}
