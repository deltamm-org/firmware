// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Tommi Tauriainen

#pragma once

#include "dmm/lib/fn_ref.h"
#include "dmm/services/codeplug.h"
#include "dmm/services/d878uv2_storage.h"
#include "dmm/services/storage.h"

#include <array>

#include <cstdint>
#include <optional>
#include <span>

namespace dmm::services {

/// Decodes a 64-byte D878UVII channel record; nothing when it is not a
/// channel. The DMR contact and own ID are left for the codeplug to look up
/// (channelLinks()).
std::optional<Channel> decodeChannel(std::span<const std::uint8_t, 64> record);

/// The lists a D878UVII channel record points into.
struct ChannelLinks
{
    std::uint32_t contact; // index into the contact list
    std::uint8_t radioId;  // index into the radio ID list
};
ChannelLinks channelLinks(std::span<const std::uint8_t, 64> record);

/// Decodes the start of the D878UVII general settings block (at least 0xC0
/// bytes; the roaming settings need 0xE8).
CodeplugSettings decodeSettings(std::span<const std::uint8_t> block);
/// Adds what the extended general settings block holds (at least 0x40
/// bytes): the GPS satellite systems, and from 0x44 bytes the FM
/// microphone level.
void decodeSettingsExtension(std::span<const std::uint8_t> block, CodeplugSettings &settings);

/// The D878UVII's codeplug on its data flash, read only. Every 128 KB
/// block is kept twice, in the block itself and the one after it; reads
/// come from the copy marked valid.
class D878Uv2Codeplug final : public CodeplugSource
{
public:
    explicit D878Uv2Codeplug(Storage &storage)
        : m_storage(storage)
    {
    }

    /// Reads @p data from codeplug address @p address, from the valid copy
    /// of each 128 KB block it touches.
    StorageResult read(std::uint32_t address, std::span<std::uint8_t> data);

    std::optional<CodeplugSettings> settings() override;
    std::optional<RadioPreferences> preferences() override;
    std::optional<Channel> channel(std::uint16_t index) override;
    std::optional<Channel> vfo(bool sideB) override;
    bool zoneInUse(std::uint8_t zone) override;
    std::size_t zonesInUse(std::span<std::uint8_t> out) override;
    bool zoneName(std::uint8_t zone, std::span<char, ZoneNameBytes + 1> name) override;
    std::size_t zoneChannels(std::uint8_t zone, std::span<std::uint16_t> out) override;
    std::uint16_t zoneSelection(std::uint8_t zone, bool sideB) override;
    bool contactName(std::uint32_t id, bool group, std::span<char, ContactNameBytes + 1> name) override;
    std::size_t receiveGroups(std::uint8_t list, std::span<std::uint32_t> out) override;
    bool dmrUser(std::uint32_t id, DmrUser &user) override;
    std::size_t roamingSites(std::uint8_t zone, std::span<RoamingSite> out) override;
    bool roamingSiteName(std::uint8_t zone, std::size_t position, std::span<char, SiteNameBytes + 1> name) override;
    std::size_t roamingZones(std::span<std::uint8_t> out) override;
    bool roamingZoneName(std::uint8_t zone, std::span<char, ZoneNameBytes + 1> name) override;

    /// Forgets which copy of each block is valid, after the codeplug was
    /// written through another reader.
    void forgetCopies() { m_cachedCount = 0; }
    /// Where codeplug address @p address is kept now: in the valid copy of
    /// its block.
    std::optional<std::uint32_t> storageAddress(std::uint32_t address);

    /// Contact @p index, if it is in use.
    std::optional<dmr::Target> contact(std::uint32_t index);
    /// The DMR ID in radio ID list entry @p index, if it is in use.
    std::optional<std::uint32_t> radioId(std::uint8_t index);

private:
    friend class D878Uv2CodeplugWriter;

    std::optional<Channel> readChannel(std::uint32_t address);
    bool copyValid(std::uint32_t block, bool &valid);
    // Drops the remembered copy choice of @p block, after a write.
    void forget(std::uint32_t block);
    bool bitSet(std::uint32_t bitmap, unsigned index);
    std::size_t roamingMembers(std::uint8_t zone, std::span<std::uint8_t, MaxRoamingSites> out);
    std::optional<RoamingSite> roamingRepeater(unsigned index);

    Storage &m_storage;
    // Copy choice per block, remembered: blocks and whether the first copy
    // is valid.
    static constexpr std::size_t Cached = 16;
    std::uint32_t m_cachedBlock[Cached] = {};
    bool m_cachedValid[Cached] = {};
    std::size_t m_cachedCount = 0;
};

/// Writes codeplug data as codeplug tools send it, in pieces of any size.
/// Each 128 KB block it touches gets a new copy in the block's other half;
/// the old copy stays valid until the new one is complete, so an
/// interrupted write leaves the block as it was. Only the codeplug's own
/// blocks and the user directory's are written: never calibration, radio
/// data or system areas.
///
/// A codeplug block is merged: its new copy is filled page by page from
/// the valid copy with the new data on top, and takes over as soon as the
/// block is done. Merged data comes in rising address order.
///
/// The contact ID table and the user directory are replaced: a new copy
/// holds only what is sent. These blocks come in any order, also between
/// merged ones; one that is returned to after another starts afresh, and a
/// page returned to takes only data for places not sent yet. As the parts
/// refer to each other and may span hundreds of blocks, none takes over
/// before commit(), which switches them one after another.
class D878Uv2CodeplugWriter
{
public:
    struct Range
    {
        std::uint32_t first;
        std::uint32_t end;
    };
    /// The addresses codeplugs use: from the first channel bank to below
    /// the radio's own data at 0x02F00000.
    static constexpr Range Merged{0x00800000, 0x02F00000};
    /// The user IDs, the contact ID table and the number of users; then
    /// the user records.
    static constexpr Range Replaced[] = {{0x04000000, 0x04880000}, {0x05500000, 0x0D200000}};

    /// Every this many pages programmed, the writer calls its pause, which
    /// by default sleeps for a tick: a block takes many pages, and tasks of
    /// lower priority than the writer's must still run meanwhile.
    static constexpr unsigned PagesPerPause = 4;
    using Pause = lib::FnRef<void()>;

    D878Uv2CodeplugWriter(D878Uv2Storage &storage, D878Uv2Codeplug &codeplug, Pause pause = sleepOneTick)
        : m_storage(storage), m_codeplug(codeplug), m_pause(pause)
    {
    }

    /// Takes @p data for @p address. False if refused (outside the ranges,
    /// or merged data below what is already written) or the flash failed;
    /// after a failure every write is refused.
    bool write(std::uint32_t address, std::span<const std::uint8_t> data);

    /// Completes the block in progress; false on a failure. Replaced blocks
    /// then wait for commit().
    bool finish();

    /// Replaced blocks waiting for commit().
    std::size_t waiting() const;

    /// @p address is in a block that is replaced.
    static bool replaces(std::uint32_t address);

    /// After finish(): the waiting blocks hold a whole user directory, or
    /// nothing of one. Whole: the number of users, an ID for each, and the
    /// records up to the callsign of the last.
    bool wholeDirectory();

    /// Data for a replaced block has come and has not taken over.
    bool replacing() const { return (m_open && m_replacing) || waiting() != 0; }

    /// Data for a merged block has come since the last finish.
    bool merging() const { return (m_open && !m_replacing) || m_wrote; }

    /// Lets the waiting blocks take over, after finish(). False if one did
    /// not: its old copy stays valid. Cut short, some have taken over and
    /// some not.
    bool commit();

    /// Drops the block in progress and those waiting, whose old copies stay
    /// valid; for a write that never finished. Writing can start again.
    void abandon()
    {
        m_open = false;
        m_failed = false;
        m_wrote = false;
        m_mergedEnd = 0;
        dropWaiting();
    }

    /// A merged block was written since the last finish.
    bool wrote() const { return m_wrote; }

private:
    static constexpr std::uint32_t BlockBytes = D878Uv2Storage::BlockBytes;
    static constexpr std::uint32_t PairBytes = 2 * BlockBytes;
    static constexpr std::uint32_t PageBytes = drivers::storage::SpiNand::PageBytes;
    static constexpr std::uint32_t Pages = BlockBytes / PageBytes;
    static constexpr std::uint32_t FirstReplaced = Replaced[0].first;
    static constexpr std::uint32_t ReplacedPairs = (Replaced[1].end - FirstReplaced) / PairBytes;

    // The whole of a write is checked before the flash is touched; one
    // write stays within one block.
    bool allowed(std::uint32_t address, std::size_t size) const;
    bool startBlock(std::uint32_t block, std::uint32_t page);
    bool turnTo(std::uint32_t page);
    bool loadPage(std::uint32_t page);
    bool programPage();
    bool finishBlock();
    bool takeOver(std::uint32_t block);
    // The valid copy of @p block and the other one; false if that could not
    // be read.
    bool findCopies(std::uint32_t block, std::uint32_t &valid, std::uint32_t &other);
    static std::uint32_t pairOf(std::uint32_t address) { return (address - FirstReplaced) / PairBytes; }
    // Whether @p bytes of data that fills @p bankBytes of each block from
    // @p first on have come.
    bool arrived(std::uint32_t first, std::uint32_t bankBytes, std::uint32_t bytes) const;
    void noteRecords();
    void dropWaiting()
    {
        m_sent.fill(0);
    }
    bool erase(std::uint32_t copy);
    void countProgram();
    static void sleepOneTick();

    D878Uv2Storage &m_storage;
    D878Uv2Codeplug &m_codeplug;
    Pause m_pause;
    unsigned m_sincePause = 0; // pages programmed
    bool m_open = false;
    bool m_failed = false;
    bool m_wrote = false;
    bool m_replacing = false;      // the open block is a replaced one
    std::uint32_t m_mergedEnd = 0; // merged blocks below this are open or done
    std::uint32_t m_block = 0;     // the block as codeplugs address it
    std::uint32_t m_source = 0;    // its valid copy
    std::uint32_t m_target = 0;    // the copy being written
    std::uint32_t m_page = 0;      // in the buffer
    std::array<std::uint8_t, PageBytes> m_buffer{};
    std::uint32_t m_blockBytes = 0; // written to the open block
    // For each block of user IDs, which are the first replaced ones: the
    // highest place of a record in it.
    std::array<std::uint32_t, 32> m_lastRecord{};
    // For each block pair from FirstReplaced on: half the bytes written to
    // it, at least 1; 0 if it does not wait for commit().
    std::array<std::uint16_t, ReplacedPairs> m_sent{};
};

} // namespace dmm::services
