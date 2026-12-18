// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Henri Lavikainen
// Copyright (c) 2026 Tommi Tauriainen

#include "dmm/services/roaming.h"

#include <algorithm>
#include <iterator>

namespace dmm::services::roaming {

namespace {

std::int8_t clampDbm(int dbm)
{
    return static_cast<std::int8_t>(std::clamp(dbm, -128, 127));
}

// Sorts the few @p entries by @p before, keeping the order of equals.
template <class Before>
void sortEntries(const HeardList::Entry **entries, std::size_t n, Before before)
{
    for (std::size_t a = 1; a < n; ++a) {
        for (std::size_t b = a; b > 0 && before(entries[b], entries[b - 1]); --b) {
            std::swap(entries[b - 1], entries[b]);
        }
    }
}

bool stronger(const HeardList::Entry *a, const HeardList::Entry *b)
{
    return a->levelDb() > b->levelDb();
}

// The current entries other than @p site, strongest first, into @p out.
std::size_t strongestFirst(const HeardList &heard, int site, std::uint32_t nowMs, const HeardList::Entry **out)
{
    std::size_t n = 0;
    for (const HeardList::Entry &e : heard.entries()) {
        if (static_cast<int>(e.position) != site && e.current(nowMs)) {
            out[n++] = &e;
        }
    }
    sortEntries(out, n, stronger);
    return n;
}

} // namespace

HeardList::Entry &HeardList::place(std::uint8_t position, std::uint32_t nowMs)
{
    for (std::size_t i = 0; i < m_count; ++i) {
        if (m_entries[i].position == position) {
            return m_entries[i];
        }
    }
    std::size_t i = m_count;
    if (m_count < Capacity) {
        ++m_count;
    } else {
        // The one measured longest ago gives way, never the one in use.
        i = Capacity;
        for (std::size_t j = 0; j < m_count; ++j) {
            if (static_cast<int>(m_entries[j].position) == m_keep) {
                continue;
            }
            if (i == Capacity || nowMs - m_entries[j].measuredMs > nowMs - m_entries[i].measuredMs) {
                i = j;
            }
        }
    }
    m_entries[i] = Entry{};
    m_entries[i].position = position;
    m_entries[i].measuredMs = nowMs;
    return m_entries[i];
}

void HeardList::keep(int position)
{
    if (position != m_keep) {
        m_noiseCount = 0;
    }
    m_keep = position;
    std::size_t kept = 0;
    for (std::size_t i = 0; i < m_count; ++i) {
        if (m_entries[i].samples > 0 || static_cast<int>(m_entries[i].position) == position) {
            m_entries[kept++] = m_entries[i];
        }
    }
    m_count = kept;
}

void LevelMean::add(int dbm)
{
    m_sumDbm += clampDbm(dbm);
    ++m_count;
}

std::int32_t LevelMean::mean16Dbm() const
{
    if (m_count == 0) {
        return 0;
    }
    const std::int32_t sum = 32 * m_sumDbm;
    return (sum + (sum < 0 ? -m_count : m_count)) / (2 * m_count);
}

void HeardList::heard(std::uint8_t position, const LevelMean &level, int floorDbm, std::uint32_t nowMs,
    const Levels &levels)
{
    if (level.count() > 0) {
        read(position, level, floorDbm, nowMs, levels);
    }
}

void HeardList::heard(std::uint8_t position, int levelDbm, int floorDbm, std::uint32_t nowMs, const Levels &levels)
{
    LevelMean level;
    level.add(levelDbm);
    read(position, level, floorDbm, nowMs, levels);
}

void HeardList::read(std::uint8_t position, const LevelMean &level, int floorDbm, std::uint32_t nowMs,
    const Levels &levels)
{
    Entry &e = place(position, nowMs);
    // The level is the mean of the last few readings; an old level is
    // replaced.
    const bool current = e.current(nowMs);
    const std::size_t kept = current ? std::min<std::size_t>(e.readings, Readings - 1) : 0;
    for (std::size_t k = kept; k > 0; --k) {
        e.reading16Dbm[k] = e.reading16Dbm[k - 1];
        e.readingMs[k] = e.readingMs[k - 1];
    }
    e.reading16Dbm[0] = static_cast<std::int16_t>(level.mean16Dbm()); // -128..127 dBm: add() clamps
    e.reads = static_cast<std::uint8_t>(std::min(level.count(), 255));
    e.readingMs[0] = nowMs;
    std::size_t n = kept + 1;
    while (n > 1 && nowMs - e.readingMs[n - 1] >= ValidMs) {
        --n;
    }
    e.readings = static_cast<std::uint8_t>(n);
    std::int32_t sum = 0;
    for (std::size_t k = 0; k < n; ++k) {
        sum += e.reading16Dbm[k];
    }
    const auto count = static_cast<std::int32_t>(n);
    e.level16Dbm = static_cast<std::int16_t>((2 * sum + (sum < 0 ? -count : count)) / (2 * count));
    e.floorDbm = clampDbm(floorDbm);
    // Strong and weak each end only backDb past their level.
    const int db = e.levelDb();
    e.strong = db >= levels.strongDb || (current && e.strong && db >= levels.strongDb - levels.backDb);
    // How far above what makes it weak: its level or, of the one in use,
    // the noise, whichever is closer.
    const int aboveWeak = db - levels.weakDb;
    int above = aboveWeak;
    int noiseDbm = 0;
    if (static_cast<int>(position) == m_keep && noise(noiseDbm)) {
        above = std::min(above, e.levelDbm() - noiseDbm - levels.snrDb);
    }
    const int line = current && e.weak ? levels.backDb : 0;
    e.weak = above < line;
    e.noisy = e.weak && aboveWeak >= line;
    e.unanswered = false;
    e.samples = current ? static_cast<std::uint8_t>(std::min(e.samples + 1, 255)) : 1;
    e.measuredMs = nowMs;
}

void HeardList::take()
{
    Pending p = m_pending;
    m_pending = {};
    if (p.position < 0 || p.bursts == 0) {
        return;
    }
    const Entry *e = find(static_cast<std::uint8_t>(p.position));
    if (p.bursts < ReadingBursts && e != nullptr && e->current(p.lastMs)) {
        return;
    }
    if (p.lastMs - p.fromMs < WholeMs && p.position == m_readOf && p.fromMs - m_readMs < RestGapMs) {
        return; // the rest of a transmission that was read already
    }
    m_readOf = p.position;
    m_readMs = p.lastMs;
    if (p.bursts == 1) {
        p.mean.add(p.newestDbm);
    }
    read(static_cast<std::uint8_t>(p.position), p.mean, p.floorDbm, p.lastMs, p.levels);
}

void HeardList::started(std::uint8_t position, int levelDbm, int floorDbm, std::uint32_t nowMs, const Levels &levels)
{
    if (m_pending.paused && m_pending.position == position && nowMs - m_pending.fromMs < ReadingSpanMs) {
        // Back from a check while it goes on: the same reading.
        m_pending.burst(levelDbm);
        m_pending.lastMs = nowMs;
        return;
    }
    take();
    m_pending = {};
    m_pending.position = position;
    m_pending.floorDbm = floorDbm;
    m_pending.levels = levels;
    m_pending.fromMs = nowMs;
    m_pending.lastMs = nowMs;
    m_pending.burst(levelDbm);
}

void HeardList::stillHeard(std::uint8_t position, int levelDbm, int floorDbm, std::uint32_t nowMs,
    const Levels &levels)
{
    for (std::size_t i = 0; i < m_count; ++i) {
        if (m_entries[i].position == position && m_entries[i].current(nowMs)) {
            m_entries[i].measuredMs = nowMs;
        }
    }
    if (m_pending.position == position) {
        m_pending.burst(levelDbm);
        m_pending.lastMs = nowMs;
        if (nowMs - m_pending.fromMs >= ReadingSpanMs) {
            take();
        }
    } else {
        started(position, levelDbm, floorDbm, nowMs, levels);
    }
}

void HeardList::pause()
{
    if (m_pending.position >= 0) {
        m_pending.paused = true;
    }
}

void HeardList::deaf(std::uint8_t position, std::uint32_t ms, std::uint32_t nowMs)
{
    for (std::size_t i = 0; i < m_count; ++i) {
        Entry &e = m_entries[i];
        if (e.position == position && e.samples > 0) {
            const std::uint32_t age = nowMs - e.measuredMs;
            e.measuredMs += std::min(ms, age);
        }
    }
}

void HeardList::flush(std::uint32_t nowMs)
{
    if (m_pending.position < 0) {
        return;
    }
    const bool stopped = !m_pending.paused && nowMs - m_pending.lastMs >= ReadingGapMs;
    if (stopped || nowMs - m_pending.fromMs >= ReadingSpanMs) {
        take();
    }
}

void HeardList::unanswered(std::uint8_t position, std::uint32_t nowMs)
{
    place(position, nowMs).unanswered = true;
}

void HeardList::quiet(int levelDbm, std::uint32_t nowMs)
{
    if (m_noiseCount > 0 && nowMs - m_noiseMs < NoiseEveryMs) {
        return;
    }
    for (std::size_t k = NoiseReadings - 1; k > 0; --k) {
        m_noiseDbm[k] = m_noiseDbm[k - 1];
    }
    m_noiseDbm[0] = clampDbm(levelDbm);
    m_noiseMs = nowMs;
    m_noiseCount = static_cast<std::uint8_t>(std::min<std::size_t>(m_noiseCount + 1U, NoiseReadings));
}

bool HeardList::noise(int &levelDbm) const
{
    if (m_noiseCount < NoiseReadings) {
        return false;
    }
    levelDbm = *std::min_element(std::begin(m_noiseDbm), std::end(m_noiseDbm));
    return true;
}

void HeardList::renumber(std::span<const std::int16_t> moved)
{
    auto to = [&](int position) {
        return position >= 0 && static_cast<std::size_t>(position) < moved.size() ? moved[position] : -1;
    };
    std::size_t kept = 0;
    for (std::size_t i = 0; i < m_count; ++i) {
        const int position = to(m_entries[i].position);
        if (position >= 0) {
            m_entries[kept] = m_entries[i];
            m_entries[kept++].position = static_cast<std::uint8_t>(position);
        }
    }
    m_count = kept;
    m_keep = to(m_keep);
    m_pending = {}; // a reading of the old zone
    m_readOf = to(m_readOf);
}

const HeardList::Entry *HeardList::find(std::uint8_t position) const
{
    for (std::size_t i = 0; i < m_count; ++i) {
        if (m_entries[i].position == position) {
            return &m_entries[i];
        }
    }
    return nullptr;
}

std::size_t searchOrder(const HeardList &heard, int current, std::size_t zoneSize, std::uint32_t nowMs,
    std::span<std::uint8_t> out)
{
    std::size_t count = 0;
    std::uint64_t used = 0;
    auto add = [&](std::size_t position) {
        const std::uint64_t bit = std::uint64_t{1} << position;
        if (position < zoneSize && position < 64 && count < out.size() && (used & bit) == 0) {
            used |= bit;
            out[count++] = static_cast<std::uint8_t>(position);
        }
    };
    if (current >= 0) {
        add(static_cast<std::size_t>(current));
    }
    // Current levels strongest first, then old ones strongest first.
    const HeardList::Entry *sorted[HeardList::Capacity];
    std::size_t n = 0;
    for (const HeardList::Entry &e : heard.entries()) {
        sorted[n++] = &e;
    }
    sortEntries(sorted, n, [nowMs](const HeardList::Entry *a, const HeardList::Entry *b) {
        if (a->current(nowMs) != b->current(nowMs)) {
            return a->current(nowMs);
        }
        return stronger(a, b);
    });
    for (std::size_t i = 0; i < n; ++i) {
        if (sorted[i]->samples > 0) {
            add(sorted[i]->position);
        }
    }
    for (std::size_t i = 0; i < zoneSize; ++i) {
        add(i);
    }
    return count;
}

bool Pick::tried(int position, bool answered, int levelDb)
{
    if (!answered) {
        return false;
    }
    if (m_best < 0 || levelDb > m_bestDb) {
        m_best = position;
        m_bestDb = levelDb;
    }
    return levelDb >= m_goodDb;
}

int ownSite(std::span<const RoamingSite> sites, const OwnRepeater &own)
{
    for (std::size_t i = 0; i < sites.size(); ++i) {
        const RoamingSite &s = sites[i];
        if (s.receiveHz == own.receiveHz && s.transmitHz == own.transmitHz &&
            s.colourCode.value_or(own.colourCode) == own.colourCode) {
            return static_cast<int>(i);
        }
    }
    return -1;
}

int ChannelStart::use(const OwnRepeater &own, bool roaming, bool chosen, int ownPosition, int current, bool swapped)
{
    // A settings change keeps the repeater in use; it may have just made
    // the channel roam, as another roaming zone does. One that names
    // another repeater than the channel set last is a channel change after
    // all: the choice was replaced by the settings change before it was
    // taken.
    const bool keep = (own == m_own && (!chosen || (roaming && m_roaming))) || (swapped && roaming && m_roaming);
    m_own = own;
    m_roaming = roaming;
    return keep && current >= 0 ? current : ownPosition;
}

Health health(const HeardList &heard, int site, std::uint32_t nowMs)
{
    const HeardList::Entry *e = site >= 0 ? heard.find(static_cast<std::uint8_t>(site)) : nullptr;
    if (e == nullptr || e->notHeard(nowMs)) {
        return Health::NotHeard;
    }
    if (e->weak || e->unanswered) {
        return Health::Weak;
    }
    return e->strong ? Health::Strong : Health::Good;
}

int moveTo(const HeardList &heard, int site, Health state, const Levels &levels, std::uint32_t nowMs)
{
    if (state == Health::Strong) {
        return -1;
    }
    const HeardList::Entry *own = site >= 0 ? heard.find(static_cast<std::uint8_t>(site)) : nullptr;
    const HeardList::Entry *sorted[HeardList::Capacity];
    const std::size_t n = strongestFirst(heard, site, nowMs, sorted);
    for (std::size_t i = 0; i < n; ++i) {
        const HeardList::Entry &e = *sorted[i];
        if (e.notHeard(nowMs)) {
            continue; // it would be left again at once
        }
        bool better = true;
        switch (state) {
        case Health::Good:
            if (e.samples < 2) {
                continue; // measured once: the next strongest may do
            }
            [[fallthrough]];
        case Health::Weak:
            better = e.levelDb() >= own->levelDb() + levels.marginDb;
            break;
        default: // not heard: any that is
            break;
        }
        return better ? e.position : -1;
    }
    return -1;
}

void Activity::heard(bool call, std::uint32_t nowMs)
{
    if (!onAir(nowMs)) {
        m_startMs = nowMs;
    }
    m_known = true;
    m_silentMs = nowMs;
    m_heard = true;
    m_lastMs = nowMs;
    if (call && !otherLately(nowMs)) {
        m_traffic = true;
        m_trafficMs = nowMs;
    }
}

bool Listening::due(const HeardList &heard, int site, bool idle, std::uint32_t nowMs, bool busy)
{
    const Health state = health(heard, site, nowMs);
    // A turn for the worse wants a search, and so does a move: the first
    // repeater found need not be the best. Strong ends the one that runs.
    m_wanted = m_wanted || site != m_site || state > m_state;
    if (state == Health::Strong) {
        m_endMs = nowMs;
    }
    m_state = state;
    m_site = site;
    m_running = static_cast<std::int32_t>(nowMs - m_endMs) < 0;
    m_waitMs = state == Health::Good ? GoodGapMs : m_gapMs;

    if (state != Health::Strong && !m_running && !busy && (m_wanted || nowMs - m_endMs >= m_waitMs)) {
        m_gapMs = std::min(m_gapMs * 2, MaxGapMs);
        m_running = true;
        m_endMs = nowMs + BurstMs;
    }
    if (m_running) {
        if (m_wanted) {
            m_wanted = false;
            m_gapMs = FirstGapMs;
        }
        return !busy && (!m_any || nowMs - m_lastMs >= DwellMs);
    }
    return (state == Health::Good || state == Health::Weak) && idle && (!m_any || nowMs - m_lastMs >= HopMs);
}

Listening::Bursts Listening::bursts(std::uint32_t nowMs, std::uint32_t &nextMs) const
{
    if (m_state == Health::Strong) {
        return Bursts::None;
    }
    if (m_running) {
        return Bursts::Now;
    }
    nextMs = m_wanted ? nowMs : m_endMs + m_waitMs;
    return Bursts::Later;
}

int Listening::next(const HeardList &heard, std::span<const std::uint32_t> receiveHz, int site, std::uint32_t nowMs)
{
    const std::size_t zoneSize = std::min<std::size_t>(receiveHz.size(), 256);
    const std::uint32_t ownHz = site >= 0 && static_cast<std::size_t>(site) < zoneSize ? receiveHz[site] : 0;
    if (m_passNext >= m_passCount) {
        // A new pass: the current ones strongest first, then the zone.
        m_passCount = 0;
        m_passNext = 0;
        auto add = [&](std::size_t position) {
            if (position >= zoneSize || m_passCount == MaxZone) {
                return;
            }
            const std::uint32_t hz = receiveHz[position];
            if (hz == 0 || hz == ownHz) {
                return;
            }
            for (std::size_t k = 0; k < m_passCount; ++k) {
                if (receiveHz[m_pass[k]] == hz) {
                    return;
                }
            }
            m_pass[m_passCount++] = static_cast<std::uint8_t>(position);
        };
        const HeardList::Entry *sorted[HeardList::Capacity];
        const std::size_t n = strongestFirst(heard, site, nowMs, sorted);
        for (std::size_t k = 0; k < n; ++k) {
            add(sorted[k]->position);
        }
        for (std::size_t position = 0; position < zoneSize; ++position) {
            add(position);
        }
    }
    // A pass made before the zone changed may hold positions it no longer has.
    while (m_passNext < m_passCount) {
        const std::uint8_t position = m_pass[m_passNext++];
        if (position < zoneSize && receiveHz[position] != 0) {
            return position;
        }
    }
    return -1;
}

} // namespace dmm::services::roaming
