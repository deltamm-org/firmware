// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Henri Lavikainen

#include "../drivers/fake_spi_nand.h"
#include "dmm/services/d878uv2_programming.h"

#include <doctest/doctest.h>

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <string>
#include <thread>
#include <vector>

using dmm::drivers::storage::SpiNand;
using dmm::services::D878Uv2Codeplug;
using dmm::services::D878Uv2CodeplugWriter;
using dmm::services::D878Uv2Programming;
using dmm::services::D878Uv2Storage;
using Bytes = std::vector<std::uint8_t>;

namespace {

void noDelay(unsigned) {}

constexpr std::uint32_t Block = 0x02500000;

// A radio whose settings block holds byte (address + 1) at each address,
// in its first copy, marked valid.
struct Session
{
    FakeSpiNand chip;
    SpiNand nand{chip, noDelay};
    D878Uv2Storage storage{nand};
    D878Uv2Codeplug codeplug{storage};
    D878Uv2CodeplugWriter writer{storage, codeplug};
    D878Uv2Programming p{codeplug, writer};
    D878Uv2Programming *radio = &p; // what send() talks to
    Bytes out;
    std::uint32_t now = 0;

    Session()
    {
        Bytes bytes(0x20000 - 8);
        for (std::uint32_t i = 0; i < bytes.size(); ++i) {
            bytes[i] = static_cast<std::uint8_t>(Block + i + 1);
        }
        chip.put(Block, bytes);
        chip.put(Block + 0x20000 - 8, {0xFF, 0xFF, 0xFF, 0xFF, 0x55, 0x55, 0xAA, 0xAA});
        storage.start();
    }

    Bytes send(const Bytes &in)
    {
        out.clear();
        radio->feed(in, now, [this](std::span<const std::uint8_t> b) { out.insert(out.end(), b.begin(), b.end()); });
        return out;
    }
    Bytes send(const std::string &in) { return send(Bytes(in.begin(), in.end())); }

    Bytes read(std::uint32_t address)
    {
        const Bytes r = send(Bytes{'R', static_cast<std::uint8_t>(address >> 24), static_cast<std::uint8_t>(address >> 16),
            static_cast<std::uint8_t>(address >> 8), static_cast<std::uint8_t>(address), 0x10});
        return r.size() == 24 ? Bytes(r.begin() + 6, r.begin() + 22) : Bytes{};
    }
};

Bytes writeCommand(std::uint32_t address, std::uint8_t fill)
{
    Bytes w{'W', static_cast<std::uint8_t>(address >> 24), static_cast<std::uint8_t>(address >> 16),
        static_cast<std::uint8_t>(address >> 8), static_cast<std::uint8_t>(address), 0x10};
    w.resize(22, fill);
    std::uint8_t sum = 0;
    for (std::size_t i = 1; i < 22; ++i) {
        sum = static_cast<std::uint8_t>(sum + w[i]);
    }
    w.push_back(sum);
    w.push_back(0x06);
    return w;
}

} // namespace

TEST_CASE("programming: enter, identify, read, leave")
{
    Session s;
    CHECK(s.send(Bytes{0xDD, 'i', 'P', 'R'}).empty());
    CHECK_FALSE(s.p.active(s.now));
    CHECK(s.send("OGRAM") == Bytes{'Q', 'X', 0x06});
    CHECK(s.p.active(s.now));

    const Bytes id = s.send(Bytes{0x02});
    REQUIRE(id.size() == 16);
    CHECK(std::string(id.begin() + 1, id.begin() + 8) == "D878UV2");
    CHECK(id.front() == 'I');
    CHECK(id.back() == 0x06);

    // A read, its command split over two pieces.
    CHECK(s.send(Bytes{'R', 0x02, 0x50}).empty());
    const Bytes r = s.send(Bytes{0x10, 0x00, 0x10});
    REQUIRE(r.size() == 24);
    CHECK(r[0] == 'W');
    CHECK(Bytes(r.begin() + 1, r.begin() + 6) == Bytes{0x02, 0x50, 0x10, 0x00, 0x10});
    std::uint8_t sum = 0;
    for (std::size_t i = 1; i < 22; ++i) {
        CHECK((i < 6 || r[i] == static_cast<std::uint8_t>(0x02501000 + (i - 6) + 1)));
        sum = static_cast<std::uint8_t>(sum + r[i]);
    }
    CHECK(r[22] == sum);
    CHECK(r[23] == 0x06);

    CHECK(s.send("END") == Bytes{0x06});
    CHECK_FALSE(s.p.active(s.now));
    CHECK_FALSE(s.p.takeCodeplugChanged());
}

TEST_CASE("programming: writes are kept, END completes them and asks for a restart")
{
    Session s;
    s.send("PROGRAM");
    CHECK(s.send(writeCommand(Block + 0x100, 0x5A)) == Bytes{0x06});
    CHECK(s.send(writeCommand(Block + 0x110, 0x6B)) == Bytes{0x06});
    // A bad sum and the calibration are refused.
    Bytes bad = writeCommand(Block + 0x120, 0x11);
    bad[22] ^= 1;
    CHECK(s.send(bad) == Bytes{0x15});
    CHECK(s.send(writeCommand(0x02F60000, 0x11)) == Bytes{0x15});
    CHECK(s.send("END") == Bytes{0x06});
    CHECK(s.p.takeCodeplugChanged());
    CHECK_FALSE(s.p.takeCodeplugChanged());

    s.send("PROGRAM");
    CHECK(s.read(Block + 0x100) == Bytes(16, 0x5A));
    CHECK(s.read(Block + 0x110) == Bytes(16, 0x6B));
    CHECK(s.read(Block + 0x120)[0] == static_cast<std::uint8_t>(Block + 0x120 + 1));
}

TEST_CASE("programming: when the PC goes quiet mid-write, the old codeplug stays")
{
    Session s;
    s.send("PROGRAM");
    CHECK(s.send(writeCommand(Block + 0x100, 0x5A)) == Bytes{0x06});
    s.now += D878Uv2Programming::IdleMs;
    CHECK_FALSE(s.p.active(s.now));
    CHECK(s.p.takeCodeplugChanged());
    s.send("PROGRAM");
    CHECK(s.read(Block + 0x100)[0] == static_cast<std::uint8_t>(Block + 0x100 + 1));
    // Writing works again from the start of the block.
    CHECK(s.send(writeCommand(Block + 0x40, 0x22)) == Bytes{0x06});
    CHECK(s.send("END") == Bytes{0x06});
    s.send("PROGRAM");
    CHECK(s.read(Block + 0x40) == Bytes(16, 0x22));
}

TEST_CASE("programming: a session whose first block failed does not refuse the next session's writes")
{
    Session s;
    // The erase of the second copy fails once: nothing gets written.
    const std::uint32_t erase = (Block + 0x20000) / 2048;
    s.chip.failErases[erase] = true;
    s.send("PROGRAM");
    CHECK(s.send(writeCommand(Block + 0x100, 0x5A)) == Bytes{0x15});
    CHECK(s.send("END") == Bytes{0x15});
    CHECK_FALSE(s.p.takeCodeplugChanged());

    s.chip.failErases.erase(erase);
    s.send("PROGRAM");
    CHECK(s.send(writeCommand(Block + 0x100, 0x5A)) == Bytes{0x06});
    CHECK(s.send("END") == Bytes{0x06});
    CHECK(s.p.takeCodeplugChanged());
    s.send("PROGRAM");
    CHECK(s.read(Block + 0x100) == Bytes(16, 0x5A));
}

TEST_CASE("programming: a session whose pages failed to program does not refuse the next settings save or session")
{
    Session s;
    // The second copy erases, but none of its pages program.
    const std::uint32_t first = (Block + 0x20000) / 2048;
    for (std::uint32_t page = first; page < first + 0x20000 / 2048; ++page) {
        s.chip.failPrograms[page] = true;
    }
    s.send("PROGRAM");
    s.send(writeCommand(Block + 0x100, 0x5A));
    CHECK(s.send("END") == Bytes{0x15});

    s.chip.failPrograms.clear();
    // The radio's own settings save, between two sessions.
    CHECK(s.writer.write(Block + 0x200, Bytes(16, 0x33)));
    CHECK(s.writer.finish());

    s.send("PROGRAM");
    CHECK(s.send(writeCommand(Block + 0x100, 0x5A)) == Bytes{0x06});
    CHECK(s.send("END") == Bytes{0x06});
    s.send("PROGRAM");
    CHECK(s.read(Block + 0x100) == Bytes(16, 0x5A));
    CHECK(s.read(Block + 0x200) == Bytes(16, 0x33));
}

TEST_CASE("programming: failed reads are not answered; a half command is dropped after a pause")
{
    Session s;
    s.send("PROGRAM");
    CHECK(s.send(Bytes{'R', 0x7F, 0x00, 0x00, 0x00, 0x10}).empty());
    s.send(Bytes{'R', 0x02});
    s.now += D878Uv2Programming::CommandTimeoutMs;
    CHECK(s.send(Bytes{0x02}).size() == 16);
}

TEST_CASE("programming: a write of the radio's own and the PC's never overlap")
{
    Session s;
    REQUIRE(s.p.beginLocalWrite());
    // Still writing after the wait: no answer, and no program mode.
    CHECK(s.send("PROGRAM").empty());
    CHECK_FALSE(s.p.active(s.now));
    s.p.endLocalWrite();

    // A write that ends during the wait lets the PC in.
    REQUIRE(s.p.beginLocalWrite());
    std::thread local([&s] {
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
        s.p.endLocalWrite();
    });
    CHECK(s.send("PROGRAM") == Bytes{'Q', 'X', 0x06});
    local.join();
    // Refused while the PC is in program mode, allowed once it left.
    CHECK_FALSE(s.p.beginLocalWrite());
    CHECK(s.send("END") == Bytes{0x06});
    CHECK(s.p.beginLocalWrite());
    s.p.endLocalWrite();
}

TEST_CASE("programming: a PC that went away without END lets local writes in after the idle time")
{
    Session s;
    s.send("PROGRAM");
    CHECK_FALSE(s.p.beginLocalWrite());
    s.now += D878Uv2Programming::IdleMs;
    CHECK_FALSE(s.p.active(s.now));
    CHECK(s.p.beginLocalWrite());
    s.p.endLocalWrite();
}

namespace {

std::uint32_t bcd(std::uint32_t id)
{
    std::uint32_t out = 0;
    for (int shift = 0; shift < 32; shift += 4, id /= 10) {
        out |= (id % 10) << shift;
    }
    return out;
}

void put32(Bytes &out, std::uint32_t v)
{
    for (int i = 0; i < 4; ++i) {
        out.push_back(static_cast<std::uint8_t>(v >> (8 * i)));
    }
}

// Test user @p n: made-up ID, name and callsign.
std::uint32_t userId(std::uint32_t n)
{
    return 1'000'000 + 3 * n;
}
std::string userName(std::uint32_t n, char version)
{
    return std::string(1, version) + " user " + std::to_string(n);
}

// Writes a contact list as codeplug tools do: the IDs, their number, then
// the records, each in banks.
struct ListSession : Session
{
    static constexpr std::uint32_t BankStride = 0x40000;

    int writes = 0;    // sent or skipped so far
    int cutAfter = -1; // only this many are sent
    int skipped = -1;  // this one is not
    std::string lastCity = "City";

    // False once a write is not answered 06.
    bool sendBank(std::uint32_t address, const std::uint8_t *data, std::size_t size)
    {
        for (std::size_t at = 0; at < size; at += 16) {
            Bytes w = writeCommand(address + static_cast<std::uint32_t>(at), 0xFF);
            std::uint8_t sum = 0;
            for (std::size_t i = 1; i < 22; ++i) {
                if (i >= 6 && at + i - 6 < size) {
                    w[i] = data[at + i - 6];
                }
                sum = static_cast<std::uint8_t>(sum + w[i]);
            }
            w[22] = sum;
            const int n = writes++;
            if ((cutAfter < 0 || n < cutAfter) && n != skipped && send(w) != Bytes{0x06}) {
                return false;
            }
        }
        return true;
    }

    bool sendBanks(std::uint32_t address, const Bytes &data, std::size_t bankBytes)
    {
        for (std::size_t at = 0; at < data.size(); at += bankBytes, address += BankStride) {
            if (!sendBank(address, &data[at], std::min(bankBytes, data.size() - at))) {
                return false;
            }
        }
        return true;
    }

    bool sendList(std::uint32_t users, char version)
    {
        Bytes ids;
        Bytes records;
        for (std::uint32_t n = 0; n < users; ++n) {
            put32(ids, bcd(userId(n)) << 1);
            put32(ids, static_cast<std::uint32_t>(records.size()));
            records.insert(records.end(), 6, 0);
            for (const std::string &text : {userName(n, version), n + 1 == users ? lastCity : std::string("City"), "T" + std::to_string(n % 1000)}) {
                records.insert(records.end(), text.begin(), text.end());
                records.push_back(0);
            }
            records.insert(records.end(), 3, 0);
        }
        Bytes count;
        put32(count, users);
        put32(count, 0x05500000 + static_cast<std::uint32_t>(records.size()));
        count.resize(16, 0);
        return sendBanks(0x04000000, ids, 128'000) && sendBanks(0x04840000, count, 16) &&
            sendBanks(0x05500000, records, 100'000);
    }

    std::uint8_t valueAt(std::uint32_t address)
    {
        D878Uv2Codeplug fresh(storage);
        std::uint8_t value = 0;
        fresh.read(address, std::span(&value, 1));
        return value;
    }

    // The name of user @p n as the radio finds it after a restart.
    std::string nameOf(std::uint32_t n)
    {
        D878Uv2Codeplug fresh(storage);
        D878Uv2Codeplug::DmrUser user;
        return fresh.dmrUser(userId(n), user) ? std::string(user.name.data()) : std::string();
    }

    // Users 0 to @p users are all found, with the right name and callsign.
    bool holds(std::uint32_t users, char version)
    {
        D878Uv2Codeplug fresh(storage);
        D878Uv2Codeplug::DmrUser user;
        for (std::uint32_t n = 0; n < users; ++n) {
            if (!fresh.dmrUser(userId(n), user) || std::string(user.name.data()) != userName(n, version) ||
                std::string(user.callsign.data()) != "T" + std::to_string(n % 1000)) {
                return false;
            }
        }
        return true;
    }
};

} // namespace

TEST_CASE("programming: a contact list over many banks replaces the old one at END")
{
    ListSession s;
    // Two banks of IDs, six of records.
    constexpr std::uint32_t Users = 17'000;
    s.send("PROGRAM");
    REQUIRE(s.sendList(Users, 'A'));
    CHECK(s.nameOf(0).empty());
    CHECK(s.send("END") == Bytes{0x06});
    CHECK(s.p.takeCodeplugChanged());
    bool all = true;
    for (std::uint32_t n = 0; n < Users; n += 7) {
        all = all && s.nameOf(n) == userName(n, 'A');
    }
    CHECK(all);
    CHECK(s.nameOf(15'999) == userName(15'999, 'A'));
    CHECK(s.nameOf(16'000) == userName(16'000, 'A'));
    CHECK(s.nameOf(Users - 1) == userName(Users - 1, 'A'));
    CHECK(s.nameOf(Users).empty());

    // A shorter list: the users past its end are gone, also those in banks
    // it does not touch.
    s.send("PROGRAM");
    REQUIRE(s.sendList(100, 'B'));
    CHECK(s.nameOf(5) == userName(5, 'A'));
    CHECK(s.send("END") == Bytes{0x06});
    CHECK(s.nameOf(5) == userName(5, 'B'));
    CHECK(s.nameOf(99) == userName(99, 'B'));
    CHECK(s.nameOf(100).empty());
    CHECK(s.nameOf(16'500).empty());
}

TEST_CASE("programming: a contact list that was not completed changes nothing")
{
    ListSession s;
    s.send("PROGRAM");
    REQUIRE(s.sendList(50, 'A'));
    CHECK(s.send("END") == Bytes{0x06});
    CHECK(s.p.takeCodeplugChanged());

    s.send("PROGRAM");
    REQUIRE(s.sendList(60, 'B'));
    SUBCASE("the PC goes quiet")
    {
        s.now += D878Uv2Programming::IdleMs;
        CHECK_FALSE(s.p.active(s.now));
        CHECK_FALSE(s.p.takeCodeplugChanged());
    }
    SUBCASE("a refused write, then END")
    {
        CHECK(s.send(writeCommand(0x05520000, 0x11)) == Bytes{0x15});
        CHECK(s.send("END") == Bytes{0x15});
        CHECK_FALSE(s.p.takeCodeplugChanged());
    }
    SUBCASE("a write garbled on the way, then END")
    {
        Bytes bad = writeCommand(0x05500000, 0x11);
        bad[22] ^= 1;
        CHECK(s.send(bad) == Bytes{0x15});
        CHECK(s.send("END") == Bytes{0x15});
        CHECK_FALSE(s.p.takeCodeplugChanged());
    }
    SUBCASE("the PC starts over, and leaves")
    {
        CHECK(s.send("PROGRAM") == Bytes{'Q', 'X', 0x06});
        CHECK(s.p.active(s.now));
        CHECK(s.send("END") == Bytes{0x06});
        CHECK_FALSE(s.p.takeCodeplugChanged());
    }
    CHECK_FALSE(s.p.active(s.now));
    CHECK(s.nameOf(49) == userName(49, 'A'));
    CHECK(s.nameOf(55).empty());

    // The next attempt goes through.
    s.send("PROGRAM");
    REQUIRE(s.sendList(60, 'C'));
    CHECK(s.send("END") == Bytes{0x06});
    CHECK(s.p.takeCodeplugChanged());
    CHECK(s.nameOf(55) == userName(55, 'C'));
}

TEST_CASE("programming: END after a contact list cut short or with a gap keeps the old list")
{
    constexpr std::uint32_t Old = 8;
    constexpr std::uint32_t New = 12;
    ListSession s;
    const auto sendOld = [&s] {
        s.cutAfter = -1;
        s.skipped = -1;
        s.send("PROGRAM");
        REQUIRE(s.sendList(Old, 'A'));
        REQUIRE(s.send("END") == Bytes{0x06});
        REQUIRE(s.p.takeCodeplugChanged());
    };
    s.send("PROGRAM");
    REQUIRE(s.sendList(New, 'B'));
    const int total = s.writes;
    sendOld();
    int kept = 0;
    // Cut short after each write but the last, then without each one.
    for (int i = 1; i < 2 * total; ++i) {
        CAPTURE(i);
        s.writes = 0;
        s.cutAfter = i < total ? i : -1;
        s.skipped = i < total ? -1 : i - total;
        s.send("PROGRAM");
        REQUIRE(s.sendList(New, 'B'));
        // Taken only if nothing of it is wrong or missing.
        if (s.send("END") == Bytes{0x15}) {
            ++kept;
            CHECK_FALSE(s.p.takeCodeplugChanged());
            CHECK(s.holds(Old, 'A'));
            CHECK(s.nameOf(Old).empty());
        } else {
            CHECK(s.p.takeCodeplugChanged());
            CHECK(s.holds(New, 'B'));
            sendOld();
        }
    }
    // Only the last write can be done without, once cut and once left out: it
    // may hold no more than what follows the last user's callsign.
    CHECK(kept >= 2 * total - 1 - 2);
}

TEST_CASE("programming: END after a contact list cut short between its banks keeps the old list")
{
    // Two banks of IDs, of 8000 and 50 writes; the number of users; the
    // records.
    constexpr std::uint32_t Users = 16'100;
    constexpr int Ids = 8050;
    constexpr int Bank = 6250;
    ListSession s;
    s.send("PROGRAM");
    REQUIRE(s.sendList(100, 'A'));
    REQUIRE(s.send("END") == Bytes{0x06});
    for (const int cut : {8000, Ids + 1, Ids + 1 + Bank}) {
        CAPTURE(cut);
        s.writes = 0;
        s.cutAfter = cut;
        s.send("PROGRAM");
        REQUIRE(s.sendList(Users, 'B'));
        REQUIRE(s.writes > cut);
        CHECK(s.send("END") == Bytes{0x15});
        CHECK(s.holds(100, 'A'));
        CHECK(s.nameOf(100).empty());
    }
}

TEST_CASE("programming: an empty contact list is a whole one")
{
    ListSession s;
    s.send("PROGRAM");
    REQUIRE(s.sendList(20, 'A'));
    REQUIRE(s.send("END") == Bytes{0x06});
    s.send("PROGRAM");
    REQUIRE(s.sendList(0, 'B'));
    CHECK(s.send("END") == Bytes{0x06});
    CHECK(s.nameOf(0).empty());
}

TEST_CASE("programming: a contact list is whole whatever its last user's texts are")
{
    ListSession s;
    SUBCASE("a zero within the city, and a long text in the callsign's place")
    {
        s.lastCity = std::string("A\0Longer than a callsign", 24);
    }
    SUBCASE("a city with no end")
    {
        s.lastCity = "A city of more letters than are stored";
    }
    s.send("PROGRAM");
    REQUIRE(s.sendList(20, 'A'));
    CHECK(s.send("END") == Bytes{0x06});
    CHECK(s.holds(19, 'A'));
}

TEST_CASE("programming: a write that came only in part is a missing one")
{
    ListSession s;
    constexpr std::uint32_t Table = 0x04800000;
    const Bytes whole = writeCommand(Table + 16, 0x22);
    const auto half = [&](std::size_t bytes) {
        CHECK(s.send(Bytes(whole.begin(), whole.begin() + static_cast<std::ptrdiff_t>(bytes))).empty());
        s.now += D878Uv2Programming::CommandTimeoutMs;
    };
    s.send("PROGRAM");
    CHECK(s.send(writeCommand(Table, 0x11)) == Bytes{0x06});
    SUBCASE("passed over")
    {
        half(12);
        CHECK(s.send(writeCommand(Table + 32, 0x33)) == Bytes{0x06});
        CHECK(s.send("END") == Bytes{0x15});
        CHECK(s.valueAt(Table) != 0x11);
    }
    SUBCASE("nothing after it")
    {
        half(12);
        CHECK(s.send("END") == Bytes{0x15});
        CHECK(s.valueAt(Table) != 0x11);
    }
    SUBCASE("without its whole address")
    {
        half(3);
        CHECK(s.send(writeCommand(Table + 32, 0x33)) == Bytes{0x06});
        CHECK(s.send("END") == Bytes{0x15});
        CHECK(s.valueAt(Table) != 0x11);
    }
    SUBCASE("sent again")
    {
        half(12);
        CHECK(s.send(whole) == Bytes{0x06});
        CHECK(s.send("END") == Bytes{0x06});
        CHECK(s.valueAt(Table) == 0x11);
        CHECK(s.valueAt(Table + 16) == 0x22);
    }
}

TEST_CASE("programming: a refused write elsewhere does not hold back a codeplug's contact ID table")
{
    ListSession s;
    constexpr std::uint32_t Table = 0x04800000;
    s.send("PROGRAM");
    CHECK(s.send(writeCommand(Block + 0x1000, 0x5A)) == Bytes{0x06});
    SUBCASE("below what is written")
    {
        CHECK(s.send(writeCommand(Block + 0x100, 0x5B)) == Bytes{0x15});
    }
    SUBCASE("outside the codeplug")
    {
        CHECK(s.send(writeCommand(0x02FA0000, 0x5B)) == Bytes{0x15});
    }
    CHECK(s.send(writeCommand(Table, 0x11)) == Bytes{0x06});
    CHECK(s.send("END") == Bytes{0x06});
    CHECK(s.valueAt(Block + 0x1000) == 0x5A);
    CHECK(s.valueAt(Table) == 0x11);
}

TEST_CASE("programming: a refused write must be sent again for the contact list to count")
{
    ListSession s;
    s.send("PROGRAM");
    REQUIRE(s.sendList(50, 'A'));
    constexpr std::uint32_t Lost = 0x05500000 + 0x4000;
    const Bytes good = writeCommand(Lost, 0x3C);
    Bytes bad = good;
    bad[10] ^= 1;
    CHECK(s.send(bad) == Bytes{0x15});
    SUBCASE("sent again")
    {
        CHECK(s.send(good) == Bytes{0x06});
        CHECK(s.send(writeCommand(Lost + 16, 0x3D)) == Bytes{0x06});
        CHECK(s.send("END") == Bytes{0x06});
        CHECK(s.nameOf(49) == userName(49, 'A'));
        s.send("PROGRAM");
        CHECK(s.read(Lost) == Bytes(16, 0x3C));
        CHECK(s.read(Lost + 16) == Bytes(16, 0x3D));
    }
    SUBCASE("passed over")
    {
        CHECK(s.send(writeCommand(Lost + 16, 0x3D)) == Bytes{0x06});
        CHECK(s.send(good) == Bytes{0x06});
        CHECK(s.send("END") == Bytes{0x15});
        CHECK_FALSE(s.p.takeCodeplugChanged());
        CHECK(s.nameOf(49).empty());
        // The next session starts clean.
        s.send("PROGRAM");
        REQUIRE(s.sendList(50, 'B'));
        CHECK(s.send("END") == Bytes{0x06});
        CHECK(s.nameOf(49) == userName(49, 'B'));
    }
}

TEST_CASE("programming: END is answered before the contact list takes over, and only then may the radio write")
{
    ListSession s;
    // Called now and then between the flash writes.
    int during = 0;
    bool answered = false;
    bool refused = true;
    D878Uv2Programming *running = nullptr;
    const auto pause = [&] {
        if (answered) {
            ++during;
            refused = refused && !running->beginLocalWrite();
        }
    };
    D878Uv2CodeplugWriter writer{s.storage, s.codeplug, pause};
    D878Uv2Programming p{s.codeplug, writer};
    running = &p;
    const auto send = [&](const Bytes &in) {
        p.feed(in, s.now, [&](std::span<const std::uint8_t> b) {
            if (in == Bytes{'E', 'N', 'D'}) {
                CHECK(Bytes(b.begin(), b.end()) == Bytes{0x06});
                CHECK(s.nameOf(0).empty());
                answered = true;
            }
        });
    };
    send({'P', 'R', 'O', 'G', 'R', 'A', 'M'});
    s.radio = &p;
    REQUIRE(s.sendList(17'000, 'A')); // nine blocks
    send({'E', 'N', 'D'});
    CHECK(answered);
    CHECK(s.nameOf(16'999) == userName(16'999, 'A'));
    // Two marks a block.
    CHECK(during >= 3);
    CHECK(refused);
    CHECK(p.beginLocalWrite());
    p.endLocalWrite();
}

TEST_CASE("programming: the radio is told what the PC is writing, from the first data on")
{
    using dmm::services::PcWrite;
    ListSession s;
    CHECK(s.p.writing() == PcWrite::None);
    s.send("PROGRAM");
    s.read(0x05500000);
    CHECK(s.p.writing() == PcWrite::None);
    SUBCASE("a codeplug, with its contact ID table")
    {
        CHECK(s.send(writeCommand(Block + 0x100, 0x5A)) == Bytes{0x06});
        CHECK(s.p.writing() == PcWrite::Codeplug);
        CHECK(s.send(writeCommand(Block + 0x40000, 0x5A)) == Bytes{0x06});
        CHECK(s.p.writing() == PcWrite::Codeplug);
        CHECK(s.send(writeCommand(0x04800000, 0x11)) == Bytes{0x06});
        CHECK(s.p.writing() == PcWrite::Codeplug);
        CHECK(s.send("END") == Bytes{0x06});
        CHECK(s.p.takeCodeplugChanged());
    }
    SUBCASE("a codeplug's first data, then nothing")
    {
        CHECK(s.send(writeCommand(Block + 0x100, 0x5A)) == Bytes{0x06});
        s.now += D878Uv2Programming::IdleMs;
        CHECK_FALSE(s.p.active(s.now));
    }
    SUBCASE("a contact list")
    {
        CHECK(s.send(writeCommand(0x04000000, 0x11)) == Bytes{0x06});
        CHECK(s.p.writing() == PcWrite::Contacts);
        CHECK(s.send(writeCommand(0x05500000, 0x11)) == Bytes{0x06});
        CHECK(s.p.writing() == PcWrite::Contacts);
        SUBCASE("END")
        {
            REQUIRE(s.sendList(5, 'A'));
            CHECK(s.p.writing() == PcWrite::Contacts);
            CHECK(s.send("END") == Bytes{0x06});
            CHECK(s.p.takeCodeplugChanged());
        }
        SUBCASE("END too early")
        {
            CHECK(s.send("END") == Bytes{0x15});
            CHECK_FALSE(s.p.takeCodeplugChanged());
        }
        SUBCASE("the PC goes quiet")
        {
            s.now += D878Uv2Programming::IdleMs - 1;
            CHECK(s.p.active(s.now));
            CHECK(s.p.writing() == PcWrite::Contacts);
            s.now += 1;
            CHECK_FALSE(s.p.active(s.now));
        }
        SUBCASE("the PC starts over")
        {
            s.send("PROGRAM");
        }
        SUBCASE("a codeplug block after it")
        {
            CHECK(s.send(writeCommand(Block + 0x100, 0x5A)) == Bytes{0x06});
            CHECK(s.p.writing() == PcWrite::Codeplug);
            CHECK(s.send("END") == Bytes{0x15});
            CHECK(s.p.takeCodeplugChanged());
        }
    }
    CHECK(s.p.writing() == PcWrite::None);
}

TEST_CASE("programming: a PC that starts over after codeplug blocks waits for the radio's restart")
{
    Session s;
    s.send("PROGRAM");
    CHECK(s.send(writeCommand(Block + 0x100, 0x5A)) == Bytes{0x06});
    CHECK(s.send(writeCommand(Block + 0x40000, 0x5A)) == Bytes{0x06});
    CHECK(s.send("PROGRAM").empty());
    CHECK_FALSE(s.p.active(s.now));
    CHECK(s.p.takeCodeplugChanged());
    s.send("PROGRAM");
    CHECK(s.read(Block + 0x100) == Bytes(16, 0x5A));
}

TEST_CASE("programming: a PC that asks again while the first PROGRAM waits gets one answer")
{
    Session s;
    REQUIRE(s.p.beginLocalWrite());
    std::thread local([&s] {
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
        s.p.endLocalWrite();
    });
    CHECK(s.send("PROGRAM") == Bytes{'Q', 'X', 0x06});
    local.join();
    // The clock the command came by still finds the session there.
    CHECK(s.p.active(s.now));
    s.now += 50;
    CHECK(s.send("PROGRAM").empty());
    CHECK(s.p.active(s.now));
    CHECK(s.send(Bytes{0x02}).size() == 16);
    // After another command it is a new session.
    CHECK(s.send("PROGRAM") == Bytes{'Q', 'X', 0x06});
    // So it is once the answer must have been lost.
    s.now += 1000;
    CHECK(s.send("PROGRAM") == Bytes{'Q', 'X', 0x06});
}
