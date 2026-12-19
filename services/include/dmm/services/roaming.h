// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Henri Lavikainen
// Copyright (c) 2026 Tommi Tauriainen

#pragma once

#include "dmm/services/codeplug.h"

#include <cstddef>
#include <cstdint>
#include <span>

/// DMR roaming: the repeaters heard, how the repeater in use is doing, when
/// to listen to the others and which one to use.
/// Positions are places in the roaming zone, 0 to MaxRoamingSites - 1.
/// Times are milliseconds on a clock that may wrap.
namespace dmm::services::roaming {

/// Signal levels that steer roaming, in dB above each channel's floor. A
/// repeater still decodes close to its floor, where the level can no
/// longer be told from no signal.
struct Levels
{
    int strongDb = 24; // at or above: no listening, no move
    int weakDb = 14;   // below: look for a better repeater
    int snrDb = 20;    // or less than this above the noise on its channel
    int usableDb = 10; // a search that wakes repeaters stops at one this good
    int marginDb = 6;  // better by this to leave a good or weak repeater
    // Strong ends, and so does weak, only this far back past its level, so
    // that a level wavering about it does not flip the state.
    int backDb = 3;
};

/// The mean of level reads in dBm: every level of a repeater, in use or
/// another, is made this way. Unlike a mean of their power it does not lean
/// on how many reads there were, so levels made of few and of many compare.
class LevelMean
{
public:
    void add(int dbm);
    int count() const { return m_count; }
    /// In 1/16 dBm, rounded to the nearest; 0 of none.
    std::int32_t mean16Dbm() const;
    int dbm() const { return static_cast<int>((mean16Dbm() + 8) >> 4); }

private:
    std::int32_t m_sumDbm = 0;
    int m_count = 0;
};

/// The repeaters of the roaming zone heard lately, a few at a time, with
/// their level and the floor it is judged against, in dB above it: a
/// reference the radio model sets per band.
class HeardList
{
public:
    static constexpr std::size_t Capacity = 8;
    /// A level is current for this long after it was measured or the
    /// repeater was last heard. Not a whole number of minutes: beacons a
    /// minute or two apart would put the oldest reading right on the limit.
    /// So two readings of beacons two minutes apart fit within it, and one
    /// missed beacon a minute apart does not make the level old.
    static constexpr std::uint32_t ValidMs = 135'000;
    /// The repeater in use silent for this long is not heard: two beacons a
    /// minute apart are missed by then, and one of a period of 2 minutes is
    /// not.
    static constexpr std::uint32_t NotHeardMs = 121'000;
    /// A reading of the repeater in use is the mean of its bursts over
    /// ReadingSpanMs from the start of a transmission, then the next span
    /// while it goes on: a beacon gives one, a call one every ReadingSpanMs.
    /// Its bursts stopping for ReadingGapMs end it early, unless the radio
    /// was away for a check during it. Of a current level, a reading of fewer
    /// than ReadingBursts is dropped, and so is what is left at the end of a
    /// transmission that gave a reading already: a beacon longer than the
    /// span is one reading too. One that follows within RestGapMs is the
    /// same transmission. The last burst does not count when there are more:
    /// its level may be read after the carrier has gone.
    static constexpr std::uint32_t ReadingSpanMs = 5'000;
    static constexpr std::uint32_t ReadingGapMs = 300;
    static constexpr std::uint32_t RestGapMs = 2'000;
    /// Shorter than this it is what is left, else a reading: a check may
    /// have cut off its end.
    static constexpr std::uint32_t WholeMs = 4'000;
    static constexpr int ReadingBursts = 8;
    /// The level is the mean of the last Readings readings, none older than
    /// ValidMs: it follows a call within seconds, and beacons from one to
    /// the next, while one faded reading moves it only half of the way.
    static constexpr std::size_t Readings = 2;
    /// The noise on the channel of the repeater in use is the lowest of the
    /// last NoiseReadings, NoiseEveryMs apart, so that another station on it
    /// for a moment does not count.
    static constexpr std::size_t NoiseReadings = 3;
    static constexpr std::uint32_t NoiseEveryMs = 20'000;

    struct Entry
    {
        std::uint8_t position = 0;
        // In 1/16 dB: the mean of a few readings, which in whole dB would
        // round to the stronger or weaker side.
        std::int16_t level16Dbm = 0;
        std::int8_t floorDbm = 0;
        std::uint8_t samples = 0;  // levels measured while current, up to 255; 0: none
        std::uint8_t readings = 0; // of reading16Dbm, newest first, that count
        std::uint8_t reads = 0;    // level reads in the newest reading
        bool unanswered = false;   // a wake-up went unanswered since it was last heard
        bool strong = false;       // at the strong level, or not yet back below it by backDb since
        bool weak = false;         // below the weak level or too close to the noise, or not yet back by backDb since
        bool noisy = false;        // it is weak for the noise on its channel, not for its level
        std::int16_t reading16Dbm[Readings] = {};
        std::uint32_t readingMs[Readings] = {};
        std::uint32_t measuredMs = 0; // when it was last heard

        // Rounded to the nearest dB, so that a steady level reads as itself
        // from either side.
        int levelDbm() const { return (level16Dbm + 8) >> 4; }
        int levelDb() const { return levelDbm() - floorDbm; }
        bool current(std::uint32_t nowMs) const { return samples > 0 && nowMs - measuredMs < ValidMs; }
        /// It is not heard: silent for NotHeardMs, or never heard.
        bool notHeard(std::uint32_t nowMs) const { return samples == 0 || nowMs - measuredMs >= NotHeardMs; }
        /// When the level was last set, or, with none, when it was last
        /// heard: the age to show.
        std::uint32_t levelMs() const { return readings > 0 ? readingMs[0] : measuredMs; }
    };

    void clear()
    {
        m_count = 0;
        m_pending = {};
        m_readOf = -1;
    }
    /// Repeater @p position (-1: none) is in use: a full list never drops
    /// it, so that how it was last heard stays known while others come and
    /// go. An entry with no level, which only marks the one in use as not
    /// answering, goes once another is in use.
    void keep(int position);
    /// Repeater @p position read at @p levelDbm on a channel whose floor is
    /// @p floorDbm, judged against @p levels.
    void heard(std::uint8_t position, const LevelMean &level, int floorDbm, std::uint32_t nowMs, const Levels &levels = {});
    void heard(std::uint8_t position, int levelDbm, int floorDbm, std::uint32_t nowMs, const Levels &levels = {});
    /// A transmission of repeater @p position starts, its first burst at
    /// @p levelDbm: a reading begins, after an open one is taken.
    void started(std::uint8_t position, int levelDbm, int floorDbm, std::uint32_t nowMs, const Levels &levels = {});
    /// A burst of repeater @p position at @p levelDbm, still on the air: a
    /// current level stays current, and the burst counts towards an open
    /// reading or begins the next.
    void stillHeard(std::uint8_t position, int levelDbm, int floorDbm, std::uint32_t nowMs, const Levels &levels = {});
    /// The radio leaves the repeater in use for a moment (a check): an open
    /// reading only pauses, goes on with the transmission once back, and
    /// ends with its span. So a beacon stays one reading, however many
    /// checks come during it.
    void pause();
    /// The radio did not listen to repeater @p position for @p ms (it
    /// listened elsewhere): its last-heard time moves on by that much, so
    /// that time does not count as silence. Never past @p nowMs.
    void deaf(std::uint8_t position, std::uint32_t ms, std::uint32_t nowMs);
    /// A noise reading would be taken at @p nowMs.
    bool noiseDue(std::uint32_t nowMs) const { return m_noiseCount == 0 || nowMs - m_noiseMs >= NoiseEveryMs; }
    /// A reading is open, began less than @p firstMs before @p nowMs and has
    /// fewer than ReadingBursts bursts yet: listening elsewhere now would
    /// leave it short.
    bool readingStarting(std::uint32_t nowMs, std::uint32_t firstMs) const
    {
        return m_pending.position >= 0 && m_pending.bursts < ReadingBursts && nowMs - m_pending.fromMs < firstMs;
    }
    /// Takes an open reading whose span has passed or whose bursts stopped.
    void flush(std::uint32_t nowMs);
    /// Repeater @p position did not answer a wake-up: until it is heard
    /// again.
    void unanswered(std::uint8_t position, std::uint32_t nowMs);
    /// The channel of the repeater in use, with nothing on it, reads
    /// @p levelDbm.
    void quiet(int levelDbm, std::uint32_t nowMs);
    /// The noise on that channel; false while not known.
    bool noise(int &levelDbm) const;
    /// Another zone: what was at position k is now at @p moved[k], or gone
    /// when that is -1 or k is past its end.
    void renumber(std::span<const std::int16_t> moved);

    const Entry *find(std::uint8_t position) const;
    std::span<const Entry> entries() const { return {m_entries, m_count}; }

private:
    struct Pending
    {
        int position = -1; // -1: no reading open
        int floorDbm = 0;
        Levels levels;
        LevelMean mean;    // of all but the newest burst
        int newestDbm = 0; // counts once another follows
        int bursts = 0;
        std::uint32_t fromMs = 0;
        std::uint32_t lastMs = 0;
        bool paused = false; // the radio was away during it: it ends with its span

        void burst(int dbm)
        {
            if (bursts > 0) {
                mean.add(newestDbm);
            }
            newestDbm = dbm;
            ++bursts;
        }
    };

    Entry &place(std::uint8_t position, std::uint32_t nowMs);
    void read(std::uint8_t position, const LevelMean &level, int floorDbm, std::uint32_t nowMs, const Levels &levels);
    void take();

    Entry m_entries[Capacity];
    std::size_t m_count = 0;
    int m_keep = -1;
    std::int8_t m_noiseDbm[NoiseReadings] = {}; // newest first
    std::uint8_t m_noiseCount = 0;
    std::uint32_t m_noiseMs = 0;
    Pending m_pending;
    int m_readOf = -1; // whose reading was taken last, and when it ended
    std::uint32_t m_readMs = 0;
};

/// The order a search tries the zone's @p zoneSize repeaters in: @p current
/// (when >= 0), then the heard list, current levels before old ones and
/// strongest first, then the rest of the zone in its own order. Each
/// position once. Returns how many it wrote to @p out.
std::size_t searchOrder(const HeardList &heard, int current, std::size_t zoneSize, std::uint32_t nowMs,
    std::span<std::uint8_t> out);

/// Which repeater a search settles on, fed with each repeater it tried in
/// order. Levels are in dB above each channel's floor. A search stops at
/// the first repeater at or above @p goodDb; otherwise it takes the
/// strongest that answered, the first tried of equals: the repeater in
/// use, which a search tries first.
class Pick
{
public:
    explicit Pick(int goodDb) : m_goodDb(goodDb) {}
    /// Repeater @p position answered at @p levelDb, or did not answer.
    /// True when the search can stop.
    bool tried(int position, bool answered, int levelDb);
    /// The repeater to use; -1 when none answered.
    int chosen() const { return m_best; }

private:
    int m_goodDb;
    int m_best = -1;
    int m_bestDb = 0;
};

/// How the repeater in use is doing, from best to worst.
enum class Health : std::uint8_t
{
    Strong,   // at the strong level or above
    Good,     // below the strong level, at the weak level or above
    Weak,     // below the weak level or close to the noise, or heard lately but a wake-up went unanswered
    NotHeard, // silent for NotHeardMs, not heard yet, or none in use
};

/// The health of repeater @p site (-1: none in use).
Health health(const HeardList &heard, int site, std::uint32_t nowMs);

/// The repeater to move to from @p site, or -1 to stay. Strong: none.
/// Good: the strongest current one measured twice, better by the margin.
/// Weak: the strongest current one, better by the margin. Not heard: the
/// strongest current one.
int moveTo(const HeardList &heard, int site, Health state, const Levels &levels, std::uint32_t nowMs);

/// The repeater a channel names: its own frequencies and colour code.
struct OwnRepeater
{
    std::uint32_t receiveHz = 0;
    std::uint32_t transmitHz = 0;
    std::uint8_t colourCode = 0;

    bool operator==(const OwnRepeater &) const = default;
};

/// The zone position of the repeater @p own names among @p sites: the first
/// with its frequencies and its colour code, which a site without one takes
/// from the channel. -1 when it is none of them.
int ownSite(std::span<const RoamingSite> sites, const OwnRepeater &own);

/// The repeater a channel works through when it is set. A channel the user
/// chooses starts on its own repeater, unless it is a roaming channel that
/// names the same repeater as the roaming channel set before it: then the
/// repeater roaming found stays in use, as for another talkgroup there. A
/// channel whose settings only changed keeps the repeater in use; when it
/// names another repeater than the channel set before, it was chosen too.
/// A roaming channel that was dual watch's other side, listening through
/// the repeater in use, keeps it when it becomes the main side after
/// another roaming channel.
class ChannelStart
{
public:
    /// A channel naming @p own is set: @p roaming, a roaming channel;
    /// @p chosen, chosen by the user (not only its settings changed).
    /// @p own is at zone position @p ownPosition, and @p current is in use;
    /// -1 for none. @p swapped: its dual watch side changed. Returns the zone
    /// position to use, -1 for the channel's own frequencies, which are none
    /// of the zone's.
    int use(const OwnRepeater &own, bool roaming, bool chosen, int ownPosition, int current, bool swapped = false);

private:
    OwnRepeater m_own;
    bool m_roaming = false; // the last channel set was a roaming channel naming m_own
};

/// The transmissions of the repeater in use, from the DMR heard on its
/// output: whether it carries a call of interest (one for this radio, or
/// this radio's own), and whether it sends idle bursts only (a beacon, or
/// the hang time after a call) or a call for others, during which nothing
/// for this radio is missed.
class Activity
{
public:
    /// DMR heard this recently: on the air.
    static constexpr std::uint32_t OnAirMs = 2'000;
    /// A call starts with idle bursts too; its header follows within this.
    static constexpr std::uint32_t SettleMs = 1'500;
    /// The overs of a call follow each other within this.
    static constexpr std::uint32_t CallGapMs = 10'000;

    /// DMR heard from it; @p call: a burst of a call, not an idle one. A
    /// call not yet known to be for others counts as of interest.
    void heard(bool call, std::uint32_t nowMs);
    /// Back on it from another repeater.
    void back(std::uint32_t nowMs)
    {
        m_known = true;
        m_silentMs = nowMs;
    }
    /// Nothing on the air for OnAirMs, and the radio listened meanwhile.
    bool silent(std::uint32_t nowMs) const { return m_known && nowMs - m_silentMs >= OnAirMs; }
    /// A call of interest on it goes on, or has just ended, also without a
    /// burst of it lately: an over can run for many seconds between such
    /// bursts, and a call can end without a terminator.
    void callHeard(std::uint32_t nowMs)
    {
        m_call = true;
        m_callMs = nowMs;
    }
    /// The call on it is for others: its bursts count as idle ones.
    void otherCall(std::uint32_t nowMs)
    {
        m_other = true;
        m_otherMs = nowMs;
        m_traffic = false;
    }
    /// Nothing known: another repeater is in use.
    void clear() { *this = {}; }
    /// On the air with no call for others, or between the overs of a call
    /// of interest.
    bool busy(std::uint32_t nowMs) const { return (onAir(nowMs) && !otherLately(nowMs)) || callLately(nowMs); }
    /// On the air for a while with idle bursts or a call for others only,
    /// and no call of interest lately.
    bool idle(std::uint32_t nowMs) const
    {
        return onAir(nowMs) && nowMs - m_startMs >= SettleMs && !callLately(nowMs);
    }

private:
    bool onAir(std::uint32_t nowMs) const { return m_heard && nowMs - m_lastMs < OnAirMs; }
    bool otherLately(std::uint32_t nowMs) const { return m_other && nowMs - m_otherMs < OnAirMs; }
    bool callLately(std::uint32_t nowMs) const
    {
        return (m_call && nowMs - m_callMs < CallGapMs) || (m_traffic && nowMs - m_trafficMs < CallGapMs);
    }

    bool m_heard = false;
    bool m_known = false;         // m_silentMs is set
    std::uint32_t m_silentMs = 0; // since when nothing is heard, or the radio listens
    bool m_call = false;
    bool m_traffic = false;
    bool m_other = false;
    std::uint32_t m_startMs = 0;
    std::uint32_t m_lastMs = 0;
    std::uint32_t m_callMs = 0;
    std::uint32_t m_trafficMs = 0;
    std::uint32_t m_otherMs = 0;
};

/// Listening to the zone's other repeaters without transmitting: when a
/// check may start, and which repeater it looks at. A check tunes to a
/// repeater's output for a moment and reads its level if it is on the air.
class Listening
{
public:
    /// Zone positions a pass can hold: as many as a roaming zone has.
    static constexpr std::size_t MaxZone = 64;
    /// Good or weak: one check at most this often, while the repeater in
    /// use sends idle bursts.
    static constexpr std::uint32_t HopMs = 400;
    /// A search: passes one after another for BurstMs, long enough to span
    /// a repeater's beacon period. One comes as soon as the repeater in use
    /// turns worse, and at the start, then again after a gap: while good
    /// GoodGapMs, else FirstGapMs, doubling up to MaxGapMs.
    static constexpr std::uint32_t BurstMs = 60'000;
    static constexpr std::uint32_t GoodGapMs = 540'000;
    static constexpr std::uint32_t FirstGapMs = 60'000;
    static constexpr std::uint32_t MaxGapMs = 300'000;
    /// Between passes the radio stays this long on the repeater in use, to
    /// hear it if it is on the air.
    static constexpr std::uint32_t DwellMs = 500;

    /// Whether to listen at @p nowMs: a pass while a search runs, else,
    /// good or weak, one check while the repeater in use sends idle bursts
    /// (@p idle). A search neither starts nor goes on while it is @p busy.
    /// Never while it is strong.
    bool due(const HeardList &heard, int site, bool idle, std::uint32_t nowMs, bool busy = false);
    /// The listening due() allowed is a pass, not a single check.
    bool passing() const { return m_running; }
    /// For display, as of the last due(): whether bursts of passes are
    /// planned, and whether one runs at @p nowMs or when the next one starts
    /// (@p nextMs, set for Later).
    enum class Bursts : std::uint8_t
    {
        None,
        Now,
        Later,
    };
    Bursts bursts(std::uint32_t nowMs, std::uint32_t &nextMs) const;
    /// The zone position to check next, or -1 for none. In passes: the
    /// repeaters heard lately, strongest first, then the rest of the zone in
    /// its order. Each frequency once a pass, and never the frequency of
    /// @p site, the one in use. @p receiveHz holds each zone position's
    /// output frequency.
    int next(const HeardList &heard, std::span<const std::uint32_t> receiveHz, int site, std::uint32_t nowMs);
    /// Another zone: the next pass starts afresh.
    void restartPass()
    {
        m_passCount = 0;
        m_passNext = 0;
    }
    /// The position next() gave last ended its pass.
    bool passDone() const { return m_passNext >= m_passCount; }
    /// A check or a pass ended at @p nowMs.
    void done(std::uint32_t nowMs)
    {
        m_lastMs = nowMs;
        m_any = true;
    }

private:
    std::uint8_t m_pass[MaxZone] = {};
    std::size_t m_passCount = 0;
    std::size_t m_passNext = 0;
    std::uint32_t m_lastMs = 0;
    bool m_any = false;
    Health m_state = Health::NotHeard;
    int m_site = -1;
    bool m_wanted = true; // a search, as soon as the repeater in use is not busy
    bool m_running = false;
    std::uint32_t m_endMs = 0; // of the search that runs, or of the last one
    std::uint32_t m_gapMs = FirstGapMs;
    std::uint32_t m_waitMs = 0;
};

} // namespace dmm::services::roaming
