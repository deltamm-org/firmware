// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Tommi Tauriainen

#include "roaming.h"

#include "radio.h"
#include "radio_internal.h"
#include "radio_logic.h"
#include "ui.h"

#include "dmm/lib/format.h"
#include "dmm/os/os.h"
#include "dmm/services/dual_watch.h"
#include "dmm/services/log.h"
#include "dmm/services/roaming.h"

#include <algorithm>

namespace dmm::app::radio::roam {

namespace {

namespace log = services::log;
namespace roaming = services::roaming;
using namespace internal;

// The roaming zone's repeaters and the heard list, which the UI task reads,
// and a new zone the UI task chose: all under sitesLock. Only this task
// takes a new zone, at the next use of a channel, so that the positions it
// holds meanwhile stay those of the zone it works through.
os::Mutex sitesLock;
services::RoamingSite sites[services::CodeplugSource::MaxRoamingSites];
std::size_t siteCount = 0;
services::RoamingSite newSites[services::CodeplugSource::MaxRoamingSites];
std::size_t newSiteCount = 0;
bool sitesChanged = false;
roaming::HeardList heardList;

// A roaming channel in use, and the repeater in use (-1: none). A roaming
// channel takes its frequencies and colour code from that repeater, unless
// the repeater leaves the colour code to the channel; with none in use, the
// channel's own, which are then none of the zone's repeaters.
bool roamingChannel = false;
int site = -1;
roaming::OwnRepeater ownRepeater{0, 0, 1};
roaming::ChannelStart channelStart;
// Auto roaming (the codeplug's, then the menu's): whether the radio listens
// to the other repeaters and moves to a better one by itself.
bool automatic = false;

constexpr roaming::Levels Levels{};
roaming::Activity activity;
roaming::Listening listener;
// A search runs; tuned off the repeater in use (a search or a check).
bool searching = false;
bool away = false;
// The receiver is on the dual watch side roaming does not work for:
// roaming hears nothing. Since when.
bool otherSide = false;
std::uint32_t otherSinceMs = 0;
// A search pass broke off for a look at the other watched side, since
// when; it goes on once the receiver has been there.
bool lookWanted = false;
std::uint32_t lookWantedMs = 0;
// A pass waits this long for that look before it goes on: dual watch keeps
// the receiver on roaming's side while something holds it there.
constexpr std::uint32_t LookWaitMs = 500;
// A pass broke off and is not over: roaming does not move on the checks so
// far, which are only some of the zone's.
bool passBroken = false;
// The screen shows that no repeater answered.
bool shownNotHeard = false;
// The state last logged, and of which repeater.
roaming::Health loggedState = roaming::Health::NotHeard;
int loggedSite = -1;

// A probe listens this long for a repeater already on the air before it
// wakes it.
constexpr os::Ticks ProbeListenMs = 150;
// A check waits this long for a carrier, then for slot timing, then for a
// burst.
constexpr os::Ticks CheckCarrierMs = 80;
constexpr os::Ticks CheckTimingMs = 300;
constexpr os::Ticks CheckBurstMs = 150;

services::RoamingSite siteAt(int i)
{
    sitesLock.lock();
    const services::RoamingSite s = i >= 0 && static_cast<std::size_t>(i) < siteCount ? sites[i] : services::RoamingSite{};
    sitesLock.unlock();
    return s;
}

std::size_t sitesKnown()
{
    sitesLock.lock();
    const std::size_t n = siteCount;
    sitesLock.unlock();
    return n;
}

// The zone position matching @p match, or -1.
template <class F>
int findSite(F &&match)
{
    sitesLock.lock();
    int found = -1;
    for (std::size_t i = 0; i < siteCount && found < 0; ++i) {
        if (match(sites[i])) {
            found = static_cast<int>(i);
        }
    }
    sitesLock.unlock();
    return found;
}

std::uint8_t colourCodeOf(const services::RoamingSite &s)
{
    return s.colourCode.value_or(ownRepeater.colourCode);
}

// The floor repeater @p i's level is judged against: the radio model's
// reference for its band.
int floorAt(int i)
{
    return board::roamingFloorDbm(siteAt(i).receiveHz);
}

// Repeater @p i heard at @p level.
void noteHeard(int i, const roaming::LevelMean &level)
{
    const int floorDbm = floorAt(i); // takes sitesLock itself
    sitesLock.lock();
    heardList.heard(static_cast<std::uint8_t>(i), level, floorDbm, os::nowMs(), Levels);
    sitesLock.unlock();
}

// Repeater @p i's level in the heard list, in dB above its floor: the
// readings of it averaged; @p fallbackDb when it is not listed.
int heardLevelDb(int i, int fallbackDb)
{
    sitesLock.lock();
    const roaming::HeardList::Entry *e = heardList.find(static_cast<std::uint8_t>(i));
    const int db = e != nullptr ? e->levelDb() : fallbackDb;
    sitesLock.unlock();
    return db;
}

roaming::Health healthNow()
{
    sitesLock.lock();
    const roaming::Health h = roaming::health(heardList, site, os::nowMs());
    sitesLock.unlock();
    return h;
}

// Works through repeater @p i, or the channel's own frequencies for -1.
void tuneTo(int i)
{
    if (i < 0) {
        useRepeater(ownRepeater.receiveHz, ownRepeater.transmitHz, ownRepeater.colourCode);
    } else {
        const services::RoamingSite s = siteAt(i);
        useRepeater(s.receiveHz, s.transmitHz, colourCodeOf(s));
    }
}

void showRoaming(bool searchShown)
{
    if (roamingChannel) {
        shownNotHeard = !searchShown && healthNow() == roaming::Health::NotHeard;
        ui::post(ui::Roaming{searchShown, shownNotHeard, static_cast<std::int8_t>(site), tunedHz(), tunedColourCode()});
    }
}

// Back on the repeater in use, or on the channel's own frequencies.
void backToBase()
{
    tuneTo(site);
    backHere();
    activity.back(os::nowMs());
    away = false;
}

// A new repeater in use: nothing is known of its transmissions yet.
void useSite(int i)
{
    site = i;
    // A pass made for the repeater left skips it and holds the new one: the
    // next starts afresh.
    listener.restartPass();
    passBroken = false;
    lookWanted = false;
    sitesLock.lock();
    heardList.keep(i);
    sitesLock.unlock();
    activity.clear();
    backToBase();
    showRoaming(false);
}

[[gnu::noinline]] void logNewZone(std::size_t count, int was, int now)
{
    auto line = log::info("roam");
    line << "new roaming zone of " << count << " repeaters";
    if (was >= 0) {
        line << "; repeater in use " << was + 1;
        if (now >= 0) {
            line << " is now " << now + 1;
        } else {
            line << " not in it";
        }
    }
}

// Takes the zone the UI task chose, if any. A repeater both zones have
// keeps what was heard of it under its new position, and stays in use; a
// pass starts afresh.
void takeNewZone()
{
    sitesLock.lock();
    if (!sitesChanged) {
        sitesLock.unlock();
        return;
    }
    std::int16_t moved[services::CodeplugSource::MaxRoamingSites];
    bool taken[services::CodeplugSource::MaxRoamingSites] = {};
    for (std::size_t k = 0; k < siteCount; ++k) {
        moved[k] = -1;
        const services::RoamingSite &s = sites[k];
        for (std::size_t j = 0; j < newSiteCount && moved[k] < 0; ++j) {
            const services::RoamingSite &n = newSites[j];
            if (!taken[j] && n.receiveHz == s.receiveHz && n.transmitHz == s.transmitHz &&
                n.colourCode == s.colourCode) {
                taken[j] = true;
                moved[k] = static_cast<std::int16_t>(j);
            }
        }
    }
    const int was = site;
    heardList.renumber(std::span<const std::int16_t>(moved, siteCount));
    site = site >= 0 && static_cast<std::size_t>(site) < siteCount ? moved[site] : -1;
    std::copy_n(newSites, newSiteCount, sites);
    siteCount = newSiteCount;
    sitesChanged = false;
    sitesLock.unlock();
    listener.restartPass();
    passBroken = false;
    logNewZone(siteCount, was, site);
}

// What a probe found at one repeater.
struct Probe
{
    bool answered = false;
    bool occupied = false; // a carrier without a repeater's timing: not woken
    bool woken = false;
    bool stopped = false; // PTT up or a channel change during the wake-up: nothing learnt
    int rssiDbm = 0;      // the level read
    int levelDb = 0;      // its level in the heard list since, above the floor
};

[[gnu::noinline]] void logProbe(int i, const Probe &p)
{
    const char *what = p.stopped ? "wake-up stopped"
        : p.occupied             ? "carrier, no timing: not woken"
        : !p.answered            ? "no answer"
        : p.woken                ? "answered the wake-up"
                                 : "on the air";
    log::info("roam") << "repeater " << i + 1 << ", " << mhz(tunedHz()).view() << " MHz: " << what;
    if (p.answered) {
        log::info("roam") << "repeater " << i + 1 << " heard at " << p.rssiDbm << " dBm, level "
                          << p.levelDb + floorAt(i) << " dBm";
    }
}

// Listens on repeater @p i and, when its frequency is quiet, wakes it as a
// call would, @p tries times at most.
[[gnu::noinline]] Probe probe(int i, int tries)
{
    tuneTo(i);
    Probe p;
    // A repeater on the air (a beacon, a call) shows its timing without a
    // wake-up.
    const OnAir heard = onAirHere(ProbeListenMs);
    p.answered = heard == OnAir::Repeater;
    p.occupied = heard == OnAir::Other;
    p.woken = heard == OnAir::Nothing && ownDmrId() != 0 && transmitAllowed(siteAt(i).transmitHz);
    if (p.woken) {
        const char *problem = nullptr;
        const Wake w = wakeRepeater(tries, problem);
        p.answered = w == Wake::Answered;
        p.stopped = w == Wake::Stopped;
        // Refused, no wake-up went out: the repeater did not fail to answer.
        p.woken = w != Wake::Refused;
    }
    if (p.answered) {
        // One reading varies by a few dB from one transmission to the next:
        // read over a few bursts, and judge the repeater by its level in the
        // heard list, which also counts a current reading from before.
        const roaming::LevelMean level = readLevel();
        p.rssiDbm = level.dbm();
        noteHeard(i, level);
        p.levelDb = heardLevelDb(i, p.rssiDbm - floorAt(i));
    }
    logProbe(i, p);
    return p;
}

// Seconds with one decimal, from milliseconds.
lib::StaticString<12> seconds(std::uint32_t ms)
{
    lib::StaticString<12> t;
    t << ms / 1000 << '.' << static_cast<char>('0' + ms / 100 % 10);
    return t;
}

// The heard list, one repeater a line: level and its age.
[[gnu::noinline, gnu::cold]] void logHeardList()
{
    sitesLock.lock();
    roaming::HeardList::Entry entries[roaming::HeardList::Capacity];
    const std::size_t n = std::min(heardList.entries().size(), std::size(entries));
    std::copy_n(heardList.entries().begin(), n, entries);
    sitesLock.unlock();
    const std::uint32_t now = os::nowMs();
    for (std::size_t k = 0; k < n; ++k) {
        const roaming::HeardList::Entry &e = entries[k];
        auto line = log::info("roam");
        line << "heard: repeater " << e.position + 1 << ", " << mhz(siteAt(e.position).receiveHz).view()
             << " MHz, ";
        if (e.samples > 0) {
            line << e.levelDbm() << " dBm ";
        } else {
            line << "no level, ";
        }
        line << seconds(now - e.levelMs()).view() << " s ago" << (e.unanswered ? ", unanswered" : "");
    }
}

[[gnu::noinline]] void logSearch(std::size_t count, SearchCause cause)
{
    constexpr const char *Causes[] = {"asked", "for a call"};
    log::info("roam") << "searching the roaming zone of " << count << " (" << Causes[static_cast<int>(cause)] << ")";
}

[[gnu::noinline]] void logSearchEnd(int best, bool complete)
{
    if (best < 0) {
        log::info("roam") << (complete ? "no repeater answered" : "search cut short");
    } else if (best != site) {
        log::info("roam") << "now through repeater " << best + 1;
    } else {
        log::info("roam") << "staying on repeater " << best + 1;
    }
}

[[gnu::noinline, gnu::cold]] void logNoSearch()
{
    log::info("roam") << "search not started: " << (HasBaseband ? BasebandNotRunning : "no baseband");
}

[[gnu::noinline]] bool searchZone(SearchCause cause, bool skipCurrent)
{
    const std::size_t count = sitesKnown();
    if (!roamingChannel || count == 0) {
        ui::post(ui::Notice{"No roaming zone"});
        return false;
    }
    // Without the baseband running, no repeater can be woken or heard.
    if (!HasBaseband || !basebandRunning()) {
        logNoSearch();
        ui::post(ui::Notice{"No DMR"});
        return false;
    }
    logSearch(count, cause);
    leaveCall();
    searching = true;
    away = true;
    showRoaming(true);
    std::uint8_t order[services::CodeplugSource::MaxRoamingSites];
    sitesLock.lock();
    const std::size_t n = roaming::searchOrder(heardList, skipCurrent ? -1 : site, count, os::nowMs(), order);
    sitesLock.unlock();
    roaming::Pick pick(Levels.usableDb);
    std::size_t tried = 0;
    bool done = false;
    bool stopped = false;
    while (tried < n && !done && !searchInterrupted()) {
        const int i = order[tried++];
        // The repeater in use gets the wake-ups a call would give it; each
        // of the others one, so that a search keys as few as it can.
        const Probe p = probe(i, i == site ? RepeaterWakeTries : 1);
        stopped = p.stopped;
        if (stopped) {
            break;
        }
        if (i == site && p.woken && !p.answered) {
            unanswered();
        }
        done = pick.tried(i, p.answered, p.levelDb);
    }
    const int best = pick.chosen();
    const bool complete = !stopped && (done || tried == n);
    logSearchEnd(best, complete);
    if (best < 0 && complete) {
        ui::post(ui::Notice{"No repeater answered"});
    }
    searching = false;
    if (best >= 0 && best != site) {
        useSite(best);
    } else {
        backToBase();
        showRoaming(false);
    }
    return best >= 0;
}

constexpr const char *States[] = {"strong", "good", "weak", "not heard"};

// The state of the repeater in use and what it rests on.
[[gnu::noinline]] void logState(roaming::Health state)
{
    sitesLock.lock();
    const roaming::HeardList::Entry *e = site >= 0 ? heardList.find(static_cast<std::uint8_t>(site)) : nullptr;
    const bool heard = e != nullptr && e->samples > 0;
    const int dbm = heard ? e->levelDbm() : 0;
    const bool noisy = e != nullptr && e->noisy;
    int noise = 0;
    const bool noiseKnown = heardList.noise(noise);
    sitesLock.unlock();
    auto line = log::info("roam");
    line << "repeater " << site + 1 << ": " << States[static_cast<int>(state)];
    if (heard) {
        line << ", level " << dbm << " dBm";
    }
    if (noiseKnown) {
        line << ", noise " << noise << " dBm";
    }
    if (heard && noiseKnown) {
        line << ", SNR " << dbm - noise << " dB";
    }
    line << (noisy ? " (SNR)" : "");
}

// A new reading of the repeater in use, how far it is above the noise, and
// the level it gives.
[[gnu::noinline]] void logReading()
{
    static std::uint32_t loggedMs = 0;
    static int loggedOf = -1;
    sitesLock.lock();
    const roaming::HeardList::Entry *e = site >= 0 ? heardList.find(static_cast<std::uint8_t>(site)) : nullptr;
    const bool fresh = e != nullptr && e->readings > 0 && (e->readingMs[0] != loggedMs || site != loggedOf);
    int reading = 0;
    int dbm = 0;
    int reads = 0;
    if (fresh) {
        loggedMs = e->readingMs[0];
        loggedOf = site;
        reading = (e->reading16Dbm[0] + 8) >> 4;
        dbm = e->levelDbm();
        reads = e->reads;
    }
    int noise = 0;
    const bool noiseKnown = heardList.noise(noise);
    sitesLock.unlock();
    if (!fresh) {
        return;
    }
    auto line = log::info("roam");
    line << "reading " << reading << " dBm of " << reads << ", level " << dbm << " dBm";
    if (noiseKnown) {
        line << ", noise " << noise << " dBm, SNR " << reading - noise << " dB";
    }
}

[[gnu::noinline]] void logMove(int to, roaming::Health state)
{
    log::info("roam") << "moving from repeater " << site + 1 << " (" << States[static_cast<int>(state)]
                      << ") to repeater " << to + 1;
}

[[gnu::noinline]] void logCheck(std::uint32_t hz, int found, int dbm, bool cut, bool refused)
{
    lib::StaticString<40> what;
    if (cut) {
        what << "cut short";
    } else if (refused) {
        what << "not received";
    } else if (found < 0) {
        what << "nothing, " << dbm << " dBm";
    } else {
        what << "repeater " << found + 1 << " at " << dbm << " dBm";
    }
    log::info("roam") << "check " << mhz(hz).view() << " MHz: " << what.view();
}

// Tunes to repeater @p i's output for a moment: a carrier, then slot
// timing and a burst. The zone's repeater on that frequency with the
// burst's colour code is heard at the level read. Nothing is transmitted.
// True when a message cut it short; @p carried: a carrier came, and the
// check listened on for slot timing.
[[gnu::noinline]] bool check(int i, bool &carried)
{
    away = true;
    sitesLock.lock();
    heardList.pause();
    sitesLock.unlock();
    tuneTo(i);
    const std::uint32_t hz = tunedHz();
    const Heard h = listenHere(CheckCarrierMs, CheckTimingMs, CheckBurstMs);
    int found = -1;
    if (h.colourCode != NoColourCode) {
        found = findSite([&](const services::RoamingSite &s) {
            return s.receiveHz == hz && colourCodeOf(s) == h.colourCode;
        });
    }
    // Also with nothing found, the level is logged: on an empty channel it
    // shows the noise there.
    if (found >= 0) {
        noteHeard(found, h.level);
    }
    logCheck(hz, found, h.rssiDbm, h.cut, h.refused);
    carried = h.carrier;
    return h.cut;
}

// A pass over the zone, one check after another without going back to the
// repeater in use in between: that keeps the retunes few. Then back. With
// the receiver @p shared by dual watch, the pass breaks off after a few
// checks for a look at the other watched side, and goes on after it. True
// when the pass ended.
bool scanPass(bool shared)
{
    std::uint32_t hz[services::CodeplugSource::MaxRoamingSites];
    int checks = 0;
    bool ended = true;
    for (;;) {
        sitesLock.lock();
        if (sitesChanged) {
            // Another zone was chosen: a pass over the old one ends.
            sitesLock.unlock();
            break;
        }
        for (std::size_t k = 0; k < siteCount; ++k) {
            hz[k] = sites[k].receiveHz;
        }
        const int i = listener.next(heardList, std::span<const std::uint32_t>(hz, siteCount), site, os::nowMs());
        const bool last = listener.passDone();
        sitesLock.unlock();
        bool carried = false;
        if (i < 0 || check(i, carried) || last) {
            break;
        }
        if (shared && logic::lookAfterCheck(++checks, carried)) {
            ended = false;
            passBroken = true;
            lookWanted = true;
            lookWantedMs = os::nowMs();
            break;
        }
    }
    backToBase();
    if (ended) {
        passBroken = false;
    }
    return ended;
}

// The repeater a roaming channel starts on, of the channel's own at zone
// position @p ownPosition.
[[gnu::noinline]] void logStart(int ownPosition)
{
    auto line = log::info("roam");
    if (site < 0) {
        line << "channel's own frequencies, none of the roaming zone's";
    } else if (site == ownPosition) {
        line << "channel's own repeater " << site + 1;
    } else {
        line << "repeater " << site + 1 << " stays in use";
    }
}

// Roaming between calls, with auto roaming on only. Nothing moves, and no
// pass starts, while the repeater in use is busy. Listening runs while the
// repeater in use is not clearly good: single checks during its idle
// transmissions while it is heard, passes in bursts not heard.
void roamStep(bool shared)
{
    if (!roamingChannel || !canRoam()) {
        return;
    }
    const std::uint32_t now = os::nowMs();
    // A pass that broke off for a look at the other watched side waits for
    // it, a while at most.
    if (lookWanted && shared && now - lookWantedMs < LookWaitMs) {
        return;
    }
    lookWanted = false;
    std::uint32_t hz[services::CodeplugSource::MaxRoamingSites];
    sitesLock.lock();
    if (sitesChanged) {
        sitesLock.unlock();
        return;
    }
    const roaming::Health state = roaming::health(heardList, site, now);
    const bool busy = activity.busy(now);
    const int to = automatic && !busy && !passBroken ? roaming::moveTo(heardList, site, state, Levels, now) : -1;
    const bool listen = automatic && to < 0 && listener.due(heardList, site, activity.idle(now), now, busy);
    const bool pass = listen && listener.passing();
    // The search ended with a pass broken off: that pass is over too.
    const bool passOver = passBroken && !listener.passing();
    int next = -1;
    if (listen && !pass) {
        for (std::size_t i = 0; i < siteCount; ++i) {
            hz[i] = sites[i].receiveHz;
        }
        next = listener.next(heardList, std::span<const std::uint32_t>(hz, siteCount), site, now);
    }
    sitesLock.unlock();
    if (passOver) {
        passBroken = false;
        listener.done(now);
    }
    if (state != loggedState || site != loggedSite) {
        loggedState = state;
        loggedSite = site;
        logState(state);
    }
    if ((state == roaming::Health::NotHeard) != shownNotHeard) {
        showRoaming(false);
    }
    if (to >= 0) {
        logMove(to, state);
        useSite(to);
    } else if (pass) {
        if (scanPass(shared)) {
            listener.done(os::nowMs());
        }
    } else if (next >= 0) {
        bool carried = false;
        check(next, carried);
        backToBase();
        listener.done(os::nowMs());
    }
}

} // namespace

bool channel()
{
    return roamingChannel;
}

void leave()
{
    roamingChannel = false;
    passBroken = false;
    lookWanted = false;
}

int inUse()
{
    return site;
}

bool home()
{
    return !away;
}

bool newZoneWaiting()
{
    sitesLock.lock();
    const bool waiting = sitesChanged;
    sitesLock.unlock();
    return waiting;
}

void useChannel(const services::Channel &c, bool chosen, bool swapped)
{
    takeNewZone();
    // A pass broken off for the channel left ends with it.
    passBroken = false;
    lookWanted = false;
    roamingChannel = c.roams() && sitesKnown() > 0;
    sitesLock.lock();
    ownRepeater = {c.receiveHz, c.transmitHz, c.dmr.colourCode};
    const int ownPosition = roaming::ownSite(std::span<const services::RoamingSite>(sites, siteCount), ownRepeater);
    const int was = site;
    site = channelStart.use(ownRepeater, roamingChannel, chosen, ownPosition, site, swapped);
    heardList.keep(site);
    sitesLock.unlock();
    activity.clear();
    if (roamingChannel) {
        tuneTo(site);
        if (chosen || site != was) {
            logStart(ownPosition);
        }
    }
}

void show(bool searchShown)
{
    showRoaming(searchShown);
}

void watchingOther(bool other)
{
    const std::uint32_t now = os::nowMs();
    // Time away within a battery save cycle with a look at each side is
    // taken as a sleep is: a transmission of the repeater in use lasts
    // longer and is still heard after it. A longer stay may have missed
    // one; that time is not silence of the repeater in use.
    const bool awayLong = now - otherSinceMs > services::DualWatch::CycleAwayMs;
    if (other && !otherSide) {
        otherSinceMs = now;
        sitesLock.lock();
        heardList.pause();
        sitesLock.unlock();
    } else if (!other && otherSide && awayLong && roamingChannel) {
        if (site >= 0) {
            sitesLock.lock();
            heardList.deaf(static_cast<std::uint8_t>(site), now - otherSinceMs, now);
            sitesLock.unlock();
        }
        activity.back(now);
    }
    // Off roaming's side: a look a pass broke off for has come.
    if (other) {
        lookWanted = false;
    }
    otherSide = other;
}

void retune()
{
    if (roamingChannel) {
        tuneTo(site);
    }
}

std::optional<Through> through(const services::Channel &c)
{
    if (!roamingChannel || site < 0 || !c.digital() || !c.roaming) {
        return std::nullopt;
    }
    const services::RoamingSite s = siteAt(site);
    if (s.receiveHz == 0) {
        return std::nullopt;
    }
    return Through{s.receiveHz, s.transmitHz, s.colourCode.value_or(c.dmr.colourCode)};
}

void slotTiming()
{
    if (roamingChannel && !away && !otherSide) {
        activity.heard(false, os::nowMs());
    }
}

void callHeard()
{
    if (roamingChannel && !away && !otherSide) {
        activity.callHeard(os::nowMs());
    }
}

void otherCall()
{
    if (roamingChannel && !away && !otherSide) {
        activity.otherCall(os::nowMs());
    }
}

void level(int dbm)
{
    if (roamingChannel && !away && !otherSide && site >= 0) {
        // A reading of the repeater in use begins; its bursts make it.
        const int floorDbm = floorAt(site); // takes sitesLock itself
        sitesLock.lock();
        heardList.started(static_cast<std::uint8_t>(site), dbm, floorDbm, os::nowMs(), Levels);
        sitesLock.unlock();
    }
}

void burst(std::uint8_t colourCode, bool call, int dbm)
{
    if (!roamingChannel || away || otherSide) {
        return;
    }
    const std::uint32_t now = os::nowMs();
    const bool ours = site >= 0 && colourCode == tunedColourCode();
    activity.heard(call, now);
    // Its slot timing stays locked through back-to-back calls: meanwhile
    // its bursts keep it current and are read every few seconds, so that
    // a level changing during a long call is followed.
    if (ours) {
        const int floorDbm = floorAt(site); // takes sitesLock itself
        sitesLock.lock();
        heardList.stillHeard(static_cast<std::uint8_t>(site), dbm, floorDbm, now, Levels);
        sitesLock.unlock();
    }
}

void quiet(int dbm)
{
    const std::uint32_t now = os::nowMs();
    if (roamingChannel && !away && !otherSide && site >= 0 && activity.silent(now)) {
        sitesLock.lock();
        heardList.quiet(dbm, now);
        sitesLock.unlock();
    }
}

void unanswered()
{
    if (site >= 0) {
        sitesLock.lock();
        heardList.unanswered(static_cast<std::uint8_t>(site), os::nowMs());
        sitesLock.unlock();
    }
}

bool search(SearchCause cause, bool skipCurrent)
{
    return searchZone(cause, skipCurrent);
}

void searchNow()
{
    if (!roamingChannel) {
        log::info("roam") << "not a roaming channel";
        ui::post(ui::Notice{"Not roaming"});
        return;
    }
    searchZone(SearchCause::Asked, false);
}

void use(std::uint8_t position)
{
    if (!roamingChannel || position >= sitesKnown()) {
        log::info("roam") << "not a roaming channel, or no such repeater";
        return;
    }
    useSite(position);
    logStatus();
}

void forget()
{
    sitesLock.lock();
    heardList.clear();
    heardList.keep(site);
    sitesLock.unlock();
    listener.restartPass();
    passBroken = false;
    log::info("roam") << "heard list cleared";
}

void setAutomatic(bool on)
{
    automatic = on;
    log::info("roam") << "automatic " << (on ? "on" : "off");
}

void setup(const services::RoamingSettings &settings)
{
    automatic = settings.automatic;
    takeNewZone();
    log::info("roam") << sitesKnown() << " repeaters in the roaming zone; automatic " << (automatic ? "on" : "off");
}

void logStatus()
{
    // The repeater in use's own frequency and colour code: the receiver may
    // be on the other dual watch side.
    std::uint32_t hz = ownRepeater.receiveHz;
    std::uint8_t colourCode = ownRepeater.colourCode;
    if (site >= 0) {
        const services::RoamingSite s = siteAt(site);
        hz = s.receiveHz;
        colourCode = colourCodeOf(s);
    }
    log::info("roam") << (roamingChannel ? "roaming channel" : "not a roaming channel")
                      << ", " << sitesKnown() << " repeaters, in use: " << site + 1 << " (" << mhz(hz).view()
                      << " MHz, colour code " << colourCode << "), automatic " << (automatic ? "on" : "off");
    logState(healthNow());
    logHeardList();
}

bool readingStarting(std::uint32_t firstMs)
{
    if (!roamingChannel || away || otherSide) {
        return false;
    }
    sitesLock.lock();
    const bool starting = heardList.readingStarting(os::nowMs(), firstMs);
    sitesLock.unlock();
    return starting;
}

bool noiseDue()
{
    const std::uint32_t now = os::nowMs();
    if (!roamingChannel || away || otherSide || site < 0 || !activity.silent(now)) {
        return false;
    }
    sitesLock.lock();
    const bool due = heardList.noiseDue(now);
    sitesLock.unlock();
    return due;
}

bool wantsLook()
{
    // Never longer than the pass waits for it, nor off a roaming channel.
    return lookWanted && roamingChannel && os::nowMs() - lookWantedMs < LookWaitMs;
}

bool inBurst()
{
    return roamingChannel && automatic && listener.passing();
}

void step(bool shared)
{
    sitesLock.lock();
    heardList.flush(os::nowMs());
    sitesLock.unlock();
    if (roamingChannel) {
        logReading();
    }
    roamStep(shared);
}

} // namespace dmm::app::radio::roam

namespace dmm::app::radio {

using namespace roam;

void roamingView(RoamingView &out)
{
    sitesLock.lock();
    out.roaming = roamingChannel;
    out.searching = searching;
    out.site = site;
    out.health = services::roaming::health(heardList, site, os::nowMs());
    out.count = 0;
    auto add = [&](const services::roaming::HeardList::Entry &e) {
        out.entries[out.count] = e;
        out.receiveHz[out.count++] = e.position < siteCount ? sites[e.position].receiveHz : 0;
    };
    if (site >= 0) {
        services::roaming::HeardList::Entry own;
        own.position = static_cast<std::uint8_t>(site);
        const auto *e = heardList.find(own.position);
        add(e != nullptr ? *e : own);
    }
    for (const services::roaming::HeardList::Entry &e : heardList.entries()) {
        if (static_cast<int>(e.position) != site) {
            add(e);
        }
    }
    const std::uint32_t now = os::nowMs();
    std::uint32_t next = now;
    out.bursts = automatic ? listener.bursts(now, next) : services::roaming::Listening::Bursts::None;
    out.burstInMs = static_cast<std::int32_t>(next - now) > 0 ? next - now : 0;
    sitesLock.unlock();
}

void setRoamingSites(lib::FnRef<std::size_t(std::span<services::RoamingSite>)> fill)
{
    sitesLock.lock();
    newSiteCount = std::min(fill(newSites), std::size(newSites));
    sitesChanged = true;
    sitesLock.unlock();
}

} // namespace dmm::app::radio
