// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Henri Lavikainen

#include "../drivers/fake_spi_nand.h"
#include "dmm/services/d878uv2_codeplug.h"
#include "dmm/services/d878uv2_storage.h"

#include <doctest/doctest.h>

#include <array>
#include <cstdint>
#include <vector>

using dmm::drivers::storage::SpiNand;
using dmm::services::D878Uv2Codeplug;
using dmm::services::D878Uv2CodeplugWriter;
using dmm::services::D878Uv2Storage;
using dmm::services::readable;

namespace {

void noDelay(unsigned) {}

constexpr std::uint32_t Block = 0x02500000;
constexpr std::uint32_t BlockBytes = 0x20000;

// Old codeplug byte at an address: a pattern from the address.
std::uint8_t oldByte(std::uint32_t address)
{
    return static_cast<std::uint8_t>(address * 7 + 3);
}

// A flash whose block pair at @p block holds @p patternBytes of the old
// pattern in its first copy, marked valid, and a superseded second copy.
struct Radio
{
    FakeSpiNand chip;
    SpiNand nand{chip, noDelay};
    D878Uv2Storage storage{nand};
    D878Uv2Codeplug codeplug{storage};
    D878Uv2CodeplugWriter writer{storage, codeplug};

    explicit Radio(std::uint32_t block = Block, std::size_t patternBytes = BlockBytes - 8)
    {
        std::vector<std::uint8_t> bytes(patternBytes);
        for (std::uint32_t i = 0; i < bytes.size(); ++i) {
            bytes[i] = oldByte(block + i);
        }
        chip.put(block, bytes);
        chip.put(block + BlockBytes - 8, {0xFF, 0xFF, 0xFF, 0xFF, 0x55, 0x55, 0xAA, 0xAA});
        chip.put(block + 2 * BlockBytes - 8, {0xAA, 0xAA, 0x55, 0x55, 0x55, 0x55, 0xAA, 0xAA});
        storage.start();
    }

    std::vector<std::uint8_t> read(std::uint32_t address, std::size_t n)
    {
        std::vector<std::uint8_t> out(n);
        REQUIRE(readable(codeplug.read(address, out)));
        return out;
    }
};

std::vector<std::uint8_t> filled(std::size_t n, std::uint8_t value)
{
    return std::vector<std::uint8_t>(n, value);
}

std::vector<std::uint8_t> oldBytes(std::uint32_t address, std::size_t n)
{
    std::vector<std::uint8_t> out(n);
    for (std::size_t i = 0; i < n; ++i) {
        out[i] = oldByte(address + static_cast<std::uint32_t>(i));
    }
    return out;
}

} // namespace

TEST_CASE("codeplug writer: new data on top of the old, in the block's other copy")
{
    Radio r;
    CHECK(r.writer.write(Block + 0x100, filled(16, 0x11)));
    CHECK(r.writer.write(Block + 0x1010, filled(16, 0x22)));
    CHECK(r.writer.write(Block + 0x10000, filled(40, 0x33)));
    CHECK(r.writer.wrote());
    CHECK(r.writer.finish());

    CHECK(r.read(Block + 0x100, 16) == filled(16, 0x11));
    CHECK(r.read(Block + 0x1010, 16) == filled(16, 0x22));
    CHECK(r.read(Block + 0x10000, 40) == filled(40, 0x33));
    CHECK(r.read(Block, 0x100) == oldBytes(Block, 0x100));
    CHECK(r.read(Block + 0x1020, 0x200) == oldBytes(Block + 0x1020, 0x200));
    CHECK(r.read(Block + 0x1F000, 0xFF8) == oldBytes(Block + 0x1F000, 0xFF8));
    CHECK(r.chip.erases == 1);
    // The second copy is now valid, the first superseded.
    std::array<std::uint8_t, 8> m{};
    REQUIRE(readable(r.storage.read(Block + 2 * BlockBytes - 8, m)));
    CHECK(m == std::array<std::uint8_t, 8>{0xFF, 0xFF, 0xFF, 0xFF, 0x55, 0x55, 0xAA, 0xAA});
    REQUIRE(readable(r.storage.read(Block + BlockBytes - 8, m)));
    CHECK(m == std::array<std::uint8_t, 8>{0xAA, 0xAA, 0x55, 0x55, 0x55, 0x55, 0xAA, 0xAA});
    // Whole pages programmed once: the new copy reads clean.
    std::vector<std::uint8_t> page(2048);
    CHECK(r.storage.read(Block + BlockBytes + 0x800, page) == dmm::services::StorageResult::Ok);

    // A second write goes back to the first copy.
    CHECK(r.writer.write(Block + 0x100, filled(16, 0x44)));
    CHECK(r.writer.finish());
    CHECK(r.read(Block + 0x100, 16) == filled(16, 0x44));
    CHECK(r.read(Block + 0x1010, 16) == filled(16, 0x22));
    CHECK(r.read(Block + 0x200, 16) == oldBytes(Block + 0x200, 16));
}

TEST_CASE("codeplug writer: an unfinished write leaves the old codeplug")
{
    Radio r;
    CHECK(r.writer.write(Block + 0x100, filled(16, 0x11)));
    CHECK(r.writer.write(Block + 0x9000, filled(16, 0x11)));
    // Power lost here: a fresh reader sees the old data.
    D878Uv2Codeplug fresh(r.storage);
    std::vector<std::uint8_t> out(16);
    REQUIRE(readable(fresh.read(Block + 0x100, out)));
    CHECK(out == oldBytes(Block + 0x100, 16));
}

TEST_CASE("codeplug writer: a write into the next block finishes the one before")
{
    Radio r;
    CHECK(r.writer.write(Block + 0x100, filled(16, 0x11)));
    CHECK(r.writer.write(Block + 2 * BlockBytes + 0x40, filled(16, 0x55)));
    CHECK(r.read(Block + 0x100, 16) == filled(16, 0x11));
    CHECK(r.writer.finish());
    CHECK(r.read(Block + 2 * BlockBytes + 0x40, 16) == filled(16, 0x55));
    CHECK(r.chip.erases == 2);
}

TEST_CASE("codeplug writer: only the codeplug's own blocks, in rising order")
{
    Radio r;
    // The calibration, the radio data, below the codeplug, a second copy,
    // the markers.
    CHECK_FALSE(r.writer.write(0x02F60000, filled(16, 0)));
    CHECK_FALSE(r.writer.write(0x02FA0000, filled(16, 0)));
    CHECK_FALSE(r.writer.write(0x00000000, filled(16, 0)));
    CHECK_FALSE(r.writer.write(Block + BlockBytes, filled(16, 0)));
    CHECK_FALSE(r.writer.write(Block + BlockBytes - 8, filled(8, 0)));
    CHECK_FALSE(r.writer.write(Block + BlockBytes - 16, filled(16, 0)));
    // Past the contact ID table and callsign limits.
    CHECK_FALSE(r.writer.write(0x04880000, filled(16, 0)));
    CHECK(r.chip.erases == 0);
    CHECK(r.writer.write(Block + 0x5000, filled(16, 0x11)));
    CHECK_FALSE(r.writer.write(Block + 0x100, filled(16, 0x22)));
    CHECK(r.writer.finish());
    CHECK(r.read(Block + 0x100, 16) == oldBytes(Block + 0x100, 16));
}

TEST_CASE("codeplug writer: a flash failure stops it, the old codeplug stays")
{
    Radio r;
    // The erase of the second copy fails.
    r.chip.failErases[(Block + BlockBytes) / 2048] = true;
    CHECK_FALSE(r.writer.write(Block + 0x100, filled(16, 0x11)));
    CHECK_FALSE(r.writer.write(Block + 0x200, filled(16, 0x11)));
    CHECK_FALSE(r.writer.finish());
    CHECK(r.read(Block + 0x100, 16) == oldBytes(Block + 0x100, 16));
}

TEST_CASE("codeplug writer: a block's copy pauses every few pages")
{
    Radio r;
    // Pages programmed (program executes) at each pause.
    std::vector<std::size_t> at;
    const auto programs = [&r] {
        std::size_t n = 0;
        for (const std::uint8_t op : r.chip.opcodes) {
            n += op == 0x10 ? 1 : 0;
        }
        return n;
    };
    const auto pause = [&] { at.push_back(programs()); };
    D878Uv2CodeplugWriter writer{r.storage, r.codeplug, pause};

    // A write near the end: the pages before it are copied on the way.
    CHECK(writer.write(Block + 0x1F000, filled(16, 0x11)));
    CHECK(at.size() == 62 / D878Uv2CodeplugWriter::PagesPerPause);
    CHECK(writer.finish());
    // 64 pages, then the old copy marked superseded.
    CHECK(programs() == 65);
    CHECK(at.size() == 64 / D878Uv2CodeplugWriter::PagesPerPause);
    std::size_t before = 0;
    for (const std::size_t n : at) {
        CHECK(n - before == D878Uv2CodeplugWriter::PagesPerPause);
        before = n;
    }
    CHECK(r.read(Block + 0x1F000, 16) == filled(16, 0x11));
}

TEST_CASE("codeplug writer: a block that is done is not opened again before finish")
{
    Radio r;
    constexpr std::uint32_t Next = Block + 2 * BlockBytes;
    CHECK(r.writer.write(Block + 0x100, filled(16, 0x11)));
    // A reader of another task's, which keeps to the copies it found.
    D878Uv2Codeplug other(r.storage);
    std::vector<std::uint8_t> out(16);
    REQUIRE(readable(other.read(Block + 0x200, out)));

    // Done by the next codeplug block, or by a contact list one.
    SUBCASE("codeplug")
    {
        CHECK(r.writer.write(Next + 0x40, filled(16, 0x55)));
    }
    SUBCASE("contact list")
    {
        CHECK(r.writer.write(0x05500000, filled(16, 0x55)));
    }
    CHECK_FALSE(r.writer.write(Block + 0x3000, filled(16, 0x22)));
    REQUIRE(readable(other.read(Block + 0x200, out)));
    CHECK(out == oldBytes(Block + 0x200, 16));

    CHECK(r.writer.write(Next + 0x80, filled(16, 0x66)));
    CHECK(r.writer.finish());
    CHECK(r.read(Block + 0x100, 16) == filled(16, 0x11));
    CHECK(r.read(Next + 0x80, 16) == filled(16, 0x66));
    // The next write may.
    CHECK(r.writer.write(Block + 0x3000, filled(16, 0x22)));
    CHECK(r.writer.finish());
    CHECK(r.read(Block + 0x3000, 16) == filled(16, 0x22));
}

TEST_CASE("codeplug writer: a block below the open one is refused")
{
    Radio r;
    constexpr std::uint32_t Below = Block - 2 * BlockBytes;
    CHECK(r.writer.write(Block + 0x100, filled(16, 0x11)));
    const int erases = r.chip.erases;
    CHECK_FALSE(r.writer.write(Below + 0x100, filled(16, 0x22)));
    CHECK(r.chip.erases == erases);
    CHECK(r.writer.write(Block + 0x3000, filled(16, 0x33)));
    CHECK(r.writer.finish());
    CHECK(r.read(Block + 0x100, 16) == filled(16, 0x11));
    CHECK(r.read(Block + 0x3000, 16) == filled(16, 0x33));
}

TEST_CASE("codeplug writer: an erase that fails is tried again")
{
    Radio r;
    r.chip.failNextErases[(Block + BlockBytes) / 2048] = 2;
    CHECK(r.writer.write(Block + 0x100, filled(16, 0x11)));
    CHECK(r.writer.finish());
    CHECK(r.read(Block + 0x100, 16) == filled(16, 0x11));
}

namespace {

// The contact ID table, the user IDs, the number of users and the user
// records: first and last banks.
constexpr std::uint32_t Ids = 0x04000000;
constexpr std::uint32_t LastIds = 0x047C0000;
constexpr std::uint32_t Contacts = 0x04800000;
constexpr std::uint32_t Count = 0x04840000;
constexpr std::uint32_t Records = 0x05500000;
constexpr std::uint32_t LastRecords = 0x0D1C0000;

constexpr std::array<std::uint8_t, 8> ValidMarks{0xFF, 0xFF, 0xFF, 0xFF, 0x55, 0x55, 0xAA, 0xAA};
constexpr std::array<std::uint8_t, 8> SupersededMarks{0xAA, 0xAA, 0x55, 0x55, 0x55, 0x55, 0xAA, 0xAA};

// A radio with a list in four blocks, all of byte 0xA1, the valid copy
// being the first one for some and the second one for others.
struct ListRadio : Radio
{
    static constexpr std::uint32_t Blocks[] = {Ids, Contacts, Count, Records};

    ListRadio()
        : Radio(Block, 0x200)
    {
        for (const std::uint32_t block : Blocks) {
            const bool firstValid = block == Ids || block == Count;
            for (const bool first : {true, false}) {
                const std::uint32_t copy = first ? block : block + BlockBytes;
                const auto &marks = first == firstValid ? ValidMarks : SupersededMarks;
                chip.put(copy, filled(0x3000, first == firstValid ? 0xA1 : 0xEE));
                chip.put(copy + BlockBytes - 8, {marks.begin(), marks.end()});
            }
        }
    }

    bool send(std::uint8_t value)
    {
        bool ok = true;
        for (const std::uint32_t block : Blocks) {
            for (std::uint32_t at = 0; at < 0x1000; at += 16) {
                ok = ok && writer.write(block + at, filled(16, value));
            }
        }
        return ok;
    }

    std::array<std::uint8_t, 8> marks(std::uint32_t copy)
    {
        std::array<std::uint8_t, 8> m{};
        REQUIRE(readable(storage.read(copy + BlockBytes - 8, m)));
        return m;
    }

    // How a radio just switched on reads @p block: the value all through
    // its first 0x1000 bytes, or 0 if they are not all the same.
    std::uint8_t valueAfterRestart(std::uint32_t block)
    {
        D878Uv2Storage freshStorage(nand);
        freshStorage.start();
        D878Uv2Codeplug fresh(freshStorage);
        std::vector<std::uint8_t> out(0x1000);
        REQUIRE(readable(fresh.read(block, out)));
        return out == filled(0x1000, out[0]) ? out[0] : 0;
    }

    int validCopies(std::uint32_t block) { return (marks(block) == ValidMarks) + (marks(block + BlockBytes) == ValidMarks); }
};

} // namespace

TEST_CASE("contact list: only what is sent is kept, and all blocks take over in commit")
{
    ListRadio r;
    REQUIRE(r.send(0xB2));
    CHECK(r.writer.finish());
    CHECK(r.writer.waiting() == 4);
    CHECK_FALSE(r.writer.wrote());
    for (const std::uint32_t block : ListRadio::Blocks) {
        CHECK(r.valueAfterRestart(block) == 0xA1);
        CHECK(r.read(block, 16) == filled(16, 0xA1));
    }
    CHECK(r.writer.commit());
    CHECK(r.writer.waiting() == 0);
    for (const std::uint32_t block : ListRadio::Blocks) {
        CHECK(r.valueAfterRestart(block) == 0xB2);
        CHECK(r.read(block, 16) == filled(16, 0xB2));
        // The old list went on for longer; nothing of it is left behind.
        CHECK(r.read(block + 0x1000, 0x2000) == filled(0x2000, 0xFF));
        CHECK(r.validCopies(block) == 1);
    }
    CHECK(r.chip.erases == 4);
    // The new data reads clean: each page was programmed once.
    std::vector<std::uint8_t> page(2048);
    CHECK(r.storage.read(Ids + BlockBytes, page) == dmm::services::StorageResult::Ok);
    // Nothing left to do.
    CHECK(r.writer.commit());
    CHECK(r.chip.erases == 4);

    // The next list goes to the copies the last one left.
    REQUIRE(r.send(0xC3));
    CHECK(r.writer.finish());
    CHECK(r.writer.commit());
    for (const std::uint32_t block : ListRadio::Blocks) {
        CHECK(r.valueAfterRestart(block) == 0xC3);
        CHECK(r.validCopies(block) == 1);
    }
}

TEST_CASE("contact list: every bank there is, and nothing past them")
{
    ListRadio r;
    std::vector<std::uint32_t> blocks;
    for (std::uint32_t b = Ids; b <= LastIds; b += 2 * BlockBytes) {
        blocks.push_back(b);
    }
    blocks.push_back(Contacts);
    blocks.push_back(Count);
    for (std::uint32_t b = Records; b <= LastRecords; b += 2 * BlockBytes) {
        blocks.push_back(b);
    }
    REQUIRE(blocks.size() == 32 + 2 + 500);
    const auto mark = [](std::uint32_t block) { return static_cast<std::uint8_t>(1 + (block >> 18) % 200); };
    for (const std::uint32_t b : blocks) {
        REQUIRE(r.writer.write(b + 0x186A0 - 16, filled(16, mark(b))));
    }
    const int erases = r.chip.erases;
    CHECK(erases == static_cast<int>(blocks.size()));
    CHECK_FALSE(r.writer.write(0x03FC0000, filled(16, 0)));
    CHECK_FALSE(r.writer.write(0x04880000, filled(16, 0)));
    CHECK_FALSE(r.writer.write(0x054C0000, filled(16, 0)));
    CHECK_FALSE(r.writer.write(0x0D200000, filled(16, 0)));
    CHECK_FALSE(r.writer.write(0x0D700000, filled(16, 0)));
    // Second copies and the markers.
    CHECK_FALSE(r.writer.write(Records + BlockBytes, filled(16, 0)));
    CHECK_FALSE(r.writer.write(Records + BlockBytes - 16, filled(16, 0)));
    CHECK(r.chip.erases == erases);
    CHECK(r.writer.finish());
    CHECK(r.writer.waiting() == blocks.size());
    CHECK(r.writer.commit());
    bool all = true;
    for (const std::uint32_t b : blocks) {
        all = all && r.read(b + 0x186A0 - 16, 16) == filled(16, mark(b)) && r.validCopies(b) == 1;
    }
    CHECK(all);
}

TEST_CASE("contact list: pieces in any order, one sent twice, a block started over")
{
    ListRadio r;
    CHECK(r.writer.write(Records + 0x9000, filled(16, 0x33)));
    CHECK(r.writer.write(Records + 0x100, filled(16, 0x99)));
    CHECK(r.writer.write(Records + 0x100, filled(16, 0x11)));
    CHECK(r.writer.write(Records + 0x9010, filled(16, 0x44)));
    // Over a page end.
    CHECK(r.writer.write(Records + 0x17F8, filled(16, 0x22)));
    // Up to the markers.
    CHECK(r.writer.write(Records + BlockBytes - 24, filled(16, 0x88)));
    CHECK(r.writer.write(Ids, filled(32, 0x55)));
    // Returned to after another block, it starts afresh.
    CHECK(r.writer.write(Count, filled(16, 0x66)));
    CHECK(r.writer.write(Ids, filled(16, 0x77)));
    CHECK(r.writer.finish());
    CHECK(r.writer.waiting() == 3);
    CHECK(r.writer.commit());
    CHECK(r.read(Records + 0x100, 16) == filled(16, 0x11));
    CHECK(r.read(Records + 0x17F8, 16) == filled(16, 0x22));
    CHECK(r.read(Records + 0x9000, 16) == filled(16, 0x33));
    CHECK(r.read(Records + 0x9010, 16) == filled(16, 0x44));
    CHECK(r.read(Records + BlockBytes - 24, 16) == filled(16, 0x88));
    CHECK(r.read(Records + 0x110, 16) == filled(16, 0xFF));
    CHECK(r.read(Ids, 16) == filled(16, 0x77));
    CHECK(r.read(Ids + 16, 16) == filled(16, 0xFF));
    CHECK(r.read(Count, 16) == filled(16, 0x66));
    CHECK(r.valueAfterRestart(Contacts) == 0xA1);
}

TEST_CASE("contact list: together with the codeplug's blocks")
{
    ListRadio r;
    CHECK(r.writer.write(Records, filled(16, 0x11)));
    CHECK(r.writer.write(Block + 0x100, filled(16, 0x22)));
    CHECK(r.writer.wrote());
    CHECK(r.writer.write(Records + 2 * BlockBytes, filled(16, 0x33)));
    // The codeplug block is done, the list waits.
    CHECK(r.read(Block + 0x100, 16) == filled(16, 0x22));
    CHECK(r.read(Block, 0x100) == oldBytes(Block, 0x100));
    CHECK(r.read(Records, 16) == filled(16, 0xA1));
    CHECK(r.writer.finish());
    CHECK(r.writer.commit());
    CHECK(r.read(Records, 16) == filled(16, 0x11));
    CHECK(r.read(Records + 2 * BlockBytes, 16) == filled(16, 0x33));
}

TEST_CASE("contact list: dropped or failed, the old one stays whole")
{
    ListRadio r;
    SUBCASE("dropped")
    {
        REQUIRE(r.send(0xB2));
    }
    SUBCASE("an erase fails for good")
    {
        r.chip.failErases[(Count + BlockBytes) / 2048] = true;
        CHECK_FALSE(r.send(0xB2));
        CHECK_FALSE(r.writer.finish());
        CHECK_FALSE(r.writer.commit());
    }
    SUBCASE("the last page fails")
    {
        r.chip.failPrograms[(Records + 0x800) / 2048] = true;
        CHECK(r.send(0xB2));
        CHECK_FALSE(r.writer.finish());
        CHECK_FALSE(r.writer.commit());
    }
    r.writer.abandon();
    CHECK(r.writer.waiting() == 0);
    CHECK(r.writer.commit());
    for (const std::uint32_t block : ListRadio::Blocks) {
        CHECK(r.valueAfterRestart(block) == 0xA1);
        CHECK(r.validCopies(block) == 1);
    }
}

TEST_CASE("contact list: every block keeps a valid copy wherever the power goes")
{
    // Counts the erases and programs of a whole update first.
    int total = 0;
    int sent = 0;
    {
        ListRadio r;
        r.chip.operationsLeft = 1000;
        REQUIRE(r.send(0xB2));
        REQUIRE(r.writer.finish());
        sent = 1000 - r.chip.operationsLeft;
        REQUIRE(r.writer.commit());
        total = 1000 - r.chip.operationsLeft;
    }
    REQUIRE(total > sent);
    for (int cut = 0; cut <= total; ++cut) {
        CAPTURE(cut);
        ListRadio r;
        r.chip.operationsLeft = cut;
        r.send(0xB2);
        r.writer.finish();
        r.writer.commit();
        r.chip.operationsLeft = -1;
        for (const std::uint32_t block : ListRadio::Blocks) {
            CHECK(r.validCopies(block) >= 1);
            const std::uint8_t value = r.valueAfterRestart(block);
            CHECK((value == 0xA1 || (value == 0xB2 && cut > sent)));
            CHECK((value == 0xB2 || cut < total));
        }
    }
}

TEST_CASE("contact list: a block whose marks fail keeps a valid copy")
{
    ListRadio r;
    REQUIRE(r.send(0xB2));
    REQUIRE(r.writer.finish());
    SUBCASE("the new copy's mark: the old one stays, the other blocks take over")
    {
        r.chip.failPrograms[(Ids + 2 * BlockBytes) / 2048 - 1] = true;
        CHECK_FALSE(r.writer.commit());
        CHECK(r.valueAfterRestart(Ids) == 0xA1);
        CHECK(r.valueAfterRestart(Records) == 0xB2);
    }
    SUBCASE("the old copy's mark: it is erased")
    {
        r.chip.failPrograms[(Ids + BlockBytes) / 2048 - 1] = true;
        CHECK(r.writer.commit());
        CHECK(r.valueAfterRestart(Ids) == 0xB2);
        CHECK(r.read(Ids, 16) == filled(16, 0xB2));
    }
    for (const std::uint32_t block : ListRadio::Blocks) {
        CHECK(r.validCopies(block) == 1);
    }
}

TEST_CASE("contact list: pauses every few pages, also while the blocks take over")
{
    ListRadio r;
    int pauses = 0;
    const auto pause = [&] { ++pauses; };
    D878Uv2CodeplugWriter writer{r.storage, r.codeplug, pause};
    for (std::uint32_t at = 0; at < 100'000; at += 16) {
        REQUIRE(writer.write(Records + at, filled(16, 0x11)));
    }
    CHECK(writer.finish());
    // 49 pages of 2 KB.
    CHECK(pauses == 49 / D878Uv2CodeplugWriter::PagesPerPause);
    CHECK(writer.commit());
    CHECK(pauses == (49 + 2) / D878Uv2CodeplugWriter::PagesPerPause);
}
