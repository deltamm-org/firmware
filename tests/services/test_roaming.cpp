// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Henri Lavikainen
// Copyright (c) 2026 Tommi Tauriainen

#include "dmm/services/roaming.h"

#include <doctest/doctest.h>

#include <algorithm>
#include <array>

using dmm::services::roaming::Activity;
using dmm::services::roaming::Health;
using dmm::services::roaming::HeardList;
using dmm::services::roaming::Levels;
using dmm::services::roaming::Listening;
using dmm::services::roaming::moveTo;
using dmm::services::roaming::Pick;
using dmm::services::roaming::searchOrder;

// The floor of every channel in these tests, in dBm.
constexpr int Floor = -101;
namespace roaming = dmm::services::roaming;

TEST_CASE("the level is the mean of the last two readings, none older than ValidMs")
{
    HeardList h;
    h.heard(3, -80, Floor, 1000);
    REQUIRE(h.find(3) != nullptr);
    CHECK(h.find(3)->levelDbm() == -80);
    h.heard(3, -90, Floor, 6000);
    CHECK(h.find(3)->levelDbm() == -85);
    h.heard(3, -92, Floor, 11'000); // the first gives way
    CHECK(h.find(3)->levelDbm() == -91);
    CHECK(h.find(3)->readings == 2);
    // Beacons two minutes apart: the last one still counts.
    h.heard(3, -70, Floor, 131'000);
    CHECK(h.find(3)->readings == 2);
    CHECK(h.find(3)->levelDbm() == -81);
    h.heard(3, -100, Floor, 131'000 + HeardList::ValidMs); // stale: replaced
    CHECK(h.find(3)->levelDbm() == -100);
    CHECK(h.find(3)->readings == 1);
    CHECK(h.find(4) == nullptr);
    h.heard(4, -300, Floor, 0); // beyond the range is held at its end
    CHECK(h.find(4)->levelDbm() == -128);
}

TEST_CASE("time the radio listened elsewhere is not silence of a repeater")
{
    HeardList h;
    h.heard(3, -80, Floor, 1000);
    h.heard(4, -85, Floor, 1000);
    // Away for 100 s of the 121 s: repeater 3 is still heard 120 s on;
    // repeater 4, not shifted, is not.
    h.deaf(3, 100'000, 101'000);
    const std::uint32_t t = 1000 + HeardList::NotHeardMs + 50'000;
    CHECK_FALSE(h.find(3)->notHeard(t));
    CHECK(h.find(4)->notHeard(t));
    CHECK(h.find(3)->notHeard(1000 + 100'000 + HeardList::NotHeardMs));
    // Never later than now: a time away longer than it was silent counts
    // up to now only.
    h.deaf(4, 10'000'000, 200'000);
    CHECK(h.find(4)->measuredMs == 200'000);
    // One never heard stays so.
    h.deaf(5, 1000, 200'000);
    CHECK(h.find(5) == nullptr);
}

TEST_CASE("a steady level is reached from either side")
{
    HeardList h;
    h.heard(1, -94, Floor, 1000);
    std::uint32_t t = 11'000;
    for (; t < 300'000; t += 10'000) {
        h.heard(1, -95, Floor, t);
    }
    CHECK(h.find(1)->levelDbm() == -95);
    for (; t < 600'000; t += 10'000) {
        h.heard(1, -94, Floor, t);
    }
    CHECK(h.find(1)->levelDbm() == -94);
}

TEST_CASE("a full heard list never drops the repeater in use")
{
    HeardList h;
    h.keep(0);
    for (std::uint8_t i = 0; i < HeardList::Capacity; ++i) {
        h.heard(i, -70, Floor, 1000 + i * 1000u);
    }
    h.heard(40, -60, Floor, 20'000);
    h.heard(41, -60, Floor, 21'000);
    CHECK(h.find(0) != nullptr); // in use, though measured longest ago
    CHECK(h.find(1) == nullptr);
    CHECK(h.find(2) == nullptr);
    h.keep(-1);
    h.heard(42, -60, Floor, 22'000);
    CHECK(h.find(0) == nullptr);
}

TEST_CASE("a repeater that never answered leaves the heard list once another is in use")
{
    HeardList h;
    h.heard(1, -70, Floor, 1000);
    h.keep(0);
    h.unanswered(0, 2000); // in use, woken, never heard
    h.keep(0);
    REQUIRE(h.find(0) != nullptr);
    CHECK(h.find(0)->unanswered);
    h.keep(1); // a search moved to repeater 1
    CHECK(h.find(0) == nullptr);
    CHECK(h.find(1) != nullptr);
    // One that was heard stays, with its level, after it did not answer.
    h.unanswered(1, 3000);
    h.keep(2);
    REQUIRE(h.find(1) != nullptr);
    CHECK(h.find(1)->levelDbm() == -70);
}

TEST_CASE("a full heard list drops the repeater measured longest ago")
{
    HeardList h;
    for (std::uint8_t i = 0; i < HeardList::Capacity; ++i) {
        h.heard(i, -70, Floor, 1000 + i * 1000u);
    }
    h.heard(0, -70, Floor, 20'000); // the oldest is now the second
    h.heard(40, -60, Floor, 21'000);
    CHECK(h.entries().size() == HeardList::Capacity);
    CHECK(h.find(1) == nullptr);
    CHECK(h.find(0) != nullptr);
    CHECK(h.find(40) != nullptr);
}

TEST_CASE("fresh levels are counted")
{
    HeardList h;
    h.heard(1, -80, Floor, 0 + 5);
    h.heard(1, -80, Floor, 1000);
    CHECK(h.find(1)->samples == 2);
    h.heard(1, -80, Floor, 1000 + HeardList::ValidMs);
    CHECK(h.find(1)->samples == 1);
}

TEST_CASE("the search order: the one in use, the heard ones, then the rest in the zone's order")
{
    HeardList h;
    h.heard(6, -90, Floor, 1000);
    h.heard(2, -70, Floor, 1000);
    h.heard(9, -50, Floor, 1000 - HeardList::ValidMs); // an old level
    h.unanswered(5, 1000);                             // never heard: no level
    std::array<std::uint8_t, 64> out{};
    const std::size_t n = searchOrder(h, 4, 10, 1000, out);
    const std::array<std::uint8_t, 10> expected{4, 2, 6, 9, 0, 1, 3, 5, 7, 8};
    REQUIRE(n == expected.size());
    for (std::size_t i = 0; i < expected.size(); ++i) {
        CHECK(out[i] == expected[i]);
    }
    // Positions outside the zone are left out; no repeater in use.
    HeardList far;
    far.heard(30, -40, Floor, 0);
    CHECK(searchOrder(far, -1, 3, 0, out) == 3);
    CHECK(out[0] == 0);
    CHECK(searchOrder(h, -1, 0, 0, out) == 0);
}

TEST_CASE("a search stops at the first good repeater, else takes the strongest, the first of equals")
{
    Pick p(-90);
    CHECK_FALSE(p.tried(0, false, 0));
    CHECK_FALSE(p.tried(1, true, -100));
    CHECK(p.tried(2, true, -85));
    CHECK(p.chosen() == 2);
    Pick q(-90);
    q.tried(3, true, -95); // the one in use, tried first
    q.tried(1, true, -95);
    q.tried(2, false, 0);
    CHECK(q.chosen() == 3);
    q.tried(4, true, -94);
    CHECK(q.chosen() == 4);
    Pick none(-90);
    none.tried(0, false, 0);
    CHECK(none.chosen() == -1);
}

TEST_CASE("the repeater in use: strong, good, weak or not heard")
{
    HeardList h;
    CHECK(roaming::health(h, -1, 0) == Health::NotHeard); // none in use
    CHECK(roaming::health(h, 2, 0) == Health::NotHeard);  // not heard yet
    h.heard(2, -80, Floor, 1000);
    h.heard(3, -100, Floor, 1000);
    h.heard(4, -70, Floor, 1000);
    CHECK(roaming::health(h, 2, 1000) == Health::Good);
    CHECK(roaming::health(h, 3, 1000) == Health::Weak);
    CHECK(roaming::health(h, 4, 1000) == Health::Strong);
    // Silent: the state stays, then not heard, however it was last heard.
    const std::uint32_t t = 1000 + HeardList::NotHeardMs;
    CHECK(roaming::health(h, 2, t - 1) == Health::Good);
    CHECK(roaming::health(h, 3, t - 1) == Health::Weak);
    CHECK(roaming::health(h, 4, t - 1) == Health::Strong);
    for (const int site : {2, 3, 4}) {
        CHECK(roaming::health(h, site, t) == Health::NotHeard);
    }
    h.heard(3, -80, Floor, t + HeardList::ValidMs); // heard again, its old level gone
    CHECK(roaming::health(h, 3, t + HeardList::ValidMs) == Health::Good);
}

TEST_CASE("strong and weak each end only backDb past their level")
{
    const Levels l;
    HeardList h;
    std::uint32_t t = 1000;
    // Three readings at @p db: the level is @p db.
    auto steady = [&](int db) {
        for (int k = 0; k < 3; ++k) {
            t += 5000;
            h.heard(1, Floor + db, Floor, t, l);
        }
        return roaming::health(h, 1, t);
    };
    CHECK(steady(l.strongDb) == Health::Strong);
    CHECK(steady(l.strongDb - l.backDb) == Health::Strong);
    CHECK(steady(l.strongDb - l.backDb - 1) == Health::Good);
    CHECK(steady(l.strongDb - 1) == Health::Good);
    CHECK(steady(l.strongDb) == Health::Strong);
    CHECK(steady(l.weakDb) == Health::Good);
    CHECK(steady(l.weakDb - 1) == Health::Weak);
    CHECK(steady(l.weakDb + l.backDb - 1) == Health::Weak);
    CHECK(steady(l.weakDb + l.backDb) == Health::Good);
    // An old level is judged afresh.
    CHECK(steady(l.weakDb - 1) == Health::Weak);
    t += HeardList::ValidMs;
    h.heard(1, Floor + l.weakDb, Floor, t, l);
    CHECK(roaming::health(h, 1, t) == Health::Good);
}

TEST_CASE("an unanswered wake-up: weak while heard lately, until it is heard again")
{
    HeardList h;
    h.heard(2, -70, Floor, 1000);
    h.unanswered(2, 2000);
    CHECK(roaming::health(h, 2, 2000) == Health::Weak);
    CHECK(roaming::health(h, 2, 1000 + HeardList::NotHeardMs - 1) == Health::Weak);
    CHECK(roaming::health(h, 2, 1000 + HeardList::NotHeardMs) == Health::NotHeard);
    h.heard(2, -80, Floor, 200'000);
    CHECK(roaming::health(h, 2, 200'000) == Health::Good);
    // Never heard, then unanswered.
    h.unanswered(5, 3000);
    CHECK(roaming::health(h, 5, 3000) == Health::NotHeard);
    CHECK(h.find(5)->samples == 0);
}

TEST_CASE("a repeater still on the air stays current")
{
    HeardList h;
    h.heard(2, -80, Floor, 1000);
    // A lone burst keeps it current; as a reading it is too short.
    h.stillHeard(2, -70, Floor, 1500);
    h.flush(1500 + HeardList::ReadingGapMs);
    CHECK(h.find(2)->samples == 1);
    h.stillHeard(2, -80, Floor, 1000 + HeardList::ValidMs - 1);
    CHECK(roaming::health(h, 2, 1000 + HeardList::ValidMs + 5000) == Health::Good);
    // That burst began a reading; one burst is too few for a current level.
    h.flush(1000 + HeardList::ValidMs - 1 + HeardList::ReadingGapMs);
    CHECK(h.find(2)->samples == 1);
    CHECK(h.find(2)->levelDbm() == -80);
}

TEST_CASE("a reading is the mean of a transmission's bursts over 5 s, one after another")
{
    HeardList h;
    h.heard(1, -80, Floor, 0);
    const std::uint32_t t0 = 60'000;
    h.started(1, -68, Floor, t0);
    int k = 1;
    std::uint32_t t = t0 + 60;
    for (; t - t0 < HeardList::ReadingSpanMs; t += 60) {
        h.stillHeard(1, (k++ % 2) != 0 ? -72 : -68, Floor, t);
    }
    CHECK(h.find(1)->samples == 1); // not yet
    h.stillHeard(1, -72, Floor, t); // the span has passed: -70
    CHECK(h.find(1)->samples == 2);
    CHECK(h.find(1)->levelDbm() == -75);
    // The transmission goes on: the next reading begins with its next burst.
    const std::uint32_t read = t;
    for (t += 60; h.find(1)->samples == 2 && t - read < 2 * HeardList::ReadingSpanMs; t += 60) {
        h.stillHeard(1, -100, Floor, t);
    }
    CHECK(t - read > HeardList::ReadingSpanMs);
    CHECK(t - read < HeardList::ReadingSpanMs + 200);
    CHECK(h.find(1)->samples == 3);
    CHECK(h.find(1)->levelDbm() == -85);
    // What is left at its end is no reading of its own.
    for (int n = 0; n < HeardList::ReadingBursts; ++n, t += 60) {
        h.stillHeard(1, -100, Floor, t);
    }
    h.flush(t + HeardList::ReadingGapMs);
    CHECK(h.find(1)->samples == 3);
    CHECK(h.find(1)->levelDbm() == -85);
    // Another transmission, cut short: 8 bursts are enough.
    t += HeardList::RestGapMs;
    h.started(1, -100, Floor, t);
    for (int n = 1; n < HeardList::ReadingBursts; ++n) {
        t += 60;
        h.stillHeard(1, -100, Floor, t);
    }
    h.flush(t + HeardList::ReadingGapMs);
    CHECK(h.find(1)->samples == 4);
    CHECK(h.find(1)->levelDbm() == -100);
    // Fewer are dropped while the level is current.
    h.started(1, -100, Floor, t + 1000);
    h.stillHeard(1, -100, Floor, t + 1060);
    h.flush(t + 1060 + HeardList::ReadingGapMs);
    CHECK(h.find(1)->samples == 4);
    // Not current: taken however short.
    h.started(1, -90, Floor, t + 2000 + HeardList::ValidMs);
    h.flush(t + 2000 + HeardList::ValidMs + HeardList::ReadingGapMs);
    CHECK(h.find(1)->levelDbm() == -90);
    // Bursts of one not listed begin a reading of it.
    h.stillHeard(5, -77, Floor, t + 3000 + HeardList::ValidMs);
    h.flush(t + 3000 + HeardList::ValidMs + HeardList::ReadingGapMs);
    REQUIRE(h.find(5) != nullptr);
    CHECK(h.find(5)->levelDbm() == -77);
}

TEST_CASE("the mean of level reads does not lean on how many there were")
{
    roaming::LevelMean one;
    CHECK(one.count() == 0);
    one.add(-90);
    CHECK(one.dbm() == -90);
    roaming::LevelMean m;
    for (const int dbm : {-80, -100, -90}) {
        m.add(dbm);
    }
    CHECK(m.count() == 3);
    CHECK(m.mean16Dbm() == -90 * 16); // in dBm: a mean of the power would be -84
    // Rounded to the nearest, not towards 0 or the stronger side.
    roaming::LevelMean r;
    for (const int dbm : {-90, -91, -91}) {
        r.add(dbm);
    }
    CHECK(r.mean16Dbm() == -1451); // -90.667 dBm is -1450.67
    CHECK(r.dbm() == -91);
    // A repeater read by a check and one in use come out alike.
    HeardList h;
    h.heard(2, m, Floor, 1000);
    h.started(1, -80, Floor, 1000);
    for (const int dbm : {-100, -90, -90}) { // the last does not count
        h.stillHeard(1, dbm, Floor, 1060);
    }
    h.flush(1060 + HeardList::ReadingGapMs);
    CHECK(h.find(1)->levelDbm() == h.find(2)->levelDbm());
    CHECK(h.find(1)->reads == 3);
    CHECK(h.find(2)->reads == 3);
    h.heard(3, roaming::LevelMean{}, Floor, 1000); // nothing read: not listed
    CHECK(h.find(3) == nullptr);
}

TEST_CASE("the last burst of a transmission does not count, a lone one does")
{
    HeardList h;
    h.started(1, -70, Floor, 1000);
    for (std::uint32_t t = 1060; t < 1600; t += 60) {
        h.stillHeard(1, -70, Floor, t);
    }
    h.stillHeard(1, -106, Floor, 1600); // read after the carrier went
    h.flush(1600 + HeardList::ReadingGapMs);
    CHECK(h.find(1)->levelDbm() == -70);
    h.started(2, -85, Floor, 5000);
    h.flush(5000 + HeardList::ReadingGapMs);
    CHECK(h.find(2)->levelDbm() == -85);
}

TEST_CASE("a beacon longer than a reading gives one, also with checks in it")
{
    for (const bool checks : {false, true}) {
        CAPTURE(checks);
        HeardList h;
        for (std::uint32_t beacon = 0; beacon < 3; ++beacon) {
            const std::uint32_t t0 = 60'000 * (beacon + 1);
            h.started(1, -66, Floor, t0);
            for (std::uint32_t k = 60; k < 6700; k += 60) {
                if (checks && k % 1500 >= 900) { // away for half a second
                    if (k % 1500 < 960) {
                        h.pause();
                    }
                    if (k % 1500 >= 1440) {
                        h.flush(t0 + k);
                        h.started(1, -66, Floor, t0 + k);
                    }
                    continue;
                }
                h.stillHeard(1, k > 6500 ? -106 : -66, Floor, t0 + k);
            }
            h.flush(t0 + 6700 + HeardList::ReadingGapMs);
            h.flush(t0 + 12'000);
            CHECK(h.find(1)->samples == beacon + 1);
        }
        CHECK(h.find(1)->levelDbm() == -66);
    }
}

TEST_CASE("a check during a transmission only pauses its reading")
{
    HeardList h;
    h.heard(1, -80, Floor, 0);
    const std::uint32_t t0 = 60'000;
    // A beacon: bursts for a second, then a check of another repeater.
    h.started(1, -90, Floor, t0);
    std::uint32_t t = t0 + 60;
    for (; t < t0 + 1000; t += 60) {
        h.stillHeard(1, -90, Floor, t);
    }
    h.pause();
    h.flush(t + 2 * HeardList::ReadingGapMs); // away: not ended
    CHECK(h.find(1)->samples == 1);
    // Back on it while it goes on: the same reading.
    t += 3 * HeardList::ReadingGapMs;
    h.started(1, -70, Floor, t);
    for (t += 60; t < t0 + 3000; t += 60) {
        h.stillHeard(1, -70, Floor, t);
    }
    h.flush(t + HeardList::ReadingGapMs); // paused once: it ends with its span
    CHECK(h.find(1)->samples == 1);
    h.flush(t0 + HeardList::ReadingSpanMs);
    CHECK(h.find(1)->samples == 2);
    CHECK(h.find(1)->levelDbm() == -80); // the mean of the two, not -70
    // Paused and not heard again: taken once its span has passed.
    const std::uint32_t t1 = t0 + 60'000;
    h.started(1, -100, Floor, t1);
    for (t = t1 + 60; t < t1 + 1000; t += 60) {
        h.stillHeard(1, -100, Floor, t);
    }
    h.pause();
    h.flush(t1 + HeardList::ReadingSpanMs - 1);
    CHECK(h.find(1)->samples == 2);
    h.flush(t1 + HeardList::ReadingSpanMs);
    CHECK(h.find(1)->samples == 3);
    // Back after its span: a new reading, the old one taken.
    const std::uint32_t t2 = t1 + 60'000;
    h.started(1, -100, Floor, t2);
    for (t = t2 + 60; t < t2 + 1000; t += 60) {
        h.stillHeard(1, -100, Floor, t);
    }
    h.pause();
    h.started(1, -60, Floor, t2 + HeardList::ReadingSpanMs);
    CHECK(h.find(1)->samples == 4);
}

TEST_CASE("a beacon with a check every half second stays one reading")
{
    HeardList h;
    h.heard(1, -60, Floor, 0);
    const std::uint32_t t0 = 60'000;
    h.started(1, -90, Floor, t0);
    std::uint32_t t = t0;
    // Back each time: a burst, then its slot timing found again, then a
    // few more bursts, then the next check.
    for (int piece = 0; piece < 8; ++piece) {
        h.stillHeard(1, -90, Floor, t + 20);
        h.started(1, -90, Floor, t + 120);
        for (std::uint32_t b = t + 150; b < t + 350; b += 30) {
            h.stillHeard(1, -90, Floor, b);
        }
        h.pause();
        h.flush(t + 500);
        t += 530;
    }
    // Its slot timing found first restarted it, 120 ms in.
    h.flush(t0 + 120 + HeardList::ReadingSpanMs - 1);
    CHECK(h.find(1)->samples == 1);
    h.flush(t0 + 120 + HeardList::ReadingSpanMs);
    CHECK(h.find(1)->samples == 2);
    CHECK(h.find(1)->levelDbm() == -75); // the mean of -60 and one -90
}

TEST_CASE("a long call fading out turns weak within seconds")
{
    HeardList h;
    h.heard(1, -63, Floor, 1000); // the call starts strong
    // A burst every 60 ms while it has faded to -99 dBm.
    std::uint32_t t = 1060;
    for (; roaming::health(h, 1, t) != Health::Weak && t < 600'000; t += 60) {
        h.stillHeard(1, -99, Floor, t);
        h.flush(t);
    }
    CHECK(t > 10'000);
    CHECK(t < 20'000);
    // Below the weak level for as long as a level stays current: poor.
    const std::uint32_t weak = t;
    for (; t <= weak + HeardList::ValidMs; t += 60) {
        h.stillHeard(1, -99, Floor, t);
        h.flush(t);
    }
    CHECK(roaming::health(h, 1, t) == Health::Weak);
}

TEST_CASE("two repeaters falling silent together: no moving back and forth")
{
    const Levels l;
    for (const int other : {-110, -75, -60}) {
        HeardList h;
        h.heard(0, -70, Floor, 1000, l);
        h.heard(1, other, Floor, 1500, l);
        int site = 0;
        int moves = 0;
        for (std::uint32_t t = 2000; t < 400'000; t += 100) {
            const int to = moveTo(h, site, roaming::health(h, site, t), l, t);
            if (to >= 0) {
                site = to;
                ++moves;
            }
        }
        CHECK(moves <= 1);
    }
}

TEST_CASE("moves: none from strong; a margin from good, twice heard, and weak; any when not heard")
{
    const Levels l;
    HeardList h;
    h.heard(0, -98, Floor, 1000); // in use
    h.heard(1, -93, Floor, 1000); // 5 dB better, measured twice
    h.heard(1, -93, Floor, 2000);
    h.heard(2, -88, Floor, 2000); // much better, measured once
    CHECK(moveTo(h, 0, Health::Strong, l, 2000) == -1);
    CHECK(moveTo(h, 0, Health::Good, l, 2000) == -1);
    CHECK(moveTo(h, 0, Health::Weak, l, 2000) == 2); // once is enough
    h.heard(2, -88, Floor, 3000);
    CHECK(moveTo(h, 0, Health::Good, l, 3000) == 2);
    CHECK(moveTo(h, 0, Health::Weak, l, 3000 + HeardList::ValidMs) == -1); // old levels
    // Not heard: the strongest, also when it is weak, weaker than the one
    // in use was, or none is in use.
    HeardList q;
    q.heard(0, Floor + 40, Floor, 0);
    q.heard(3, Floor + 1, Floor, 300'000);
    REQUIRE(roaming::health(q, 0, 300'000) == Health::NotHeard);
    CHECK(moveTo(q, 0, Health::NotHeard, l, 300'000) == 3);
    CHECK(moveTo(q, -1, Health::NotHeard, l, 300'000) == 3);
    q.heard(4, Floor + 2, Floor, 300'000);
    CHECK(moveTo(q, 0, Health::NotHeard, l, 300'000) == 4);
    CHECK(moveTo(q, 0, Health::NotHeard, l, 300'000 + HeardList::ValidMs) == -1);
}

TEST_CASE("levels count in dB above each channel's floor")
{
    const Levels l;
    HeardList h;
    h.heard(0, -80, -101, 1000); // 21 dB above a quiet channel's floor: good
    h.heard(1, -80, -82, 1000);  // 2 dB above a noisy one's: weak
    CHECK(h.find(0)->levelDb() == 21);
    CHECK(h.find(1)->levelDb() == 2);
    CHECK(roaming::health(h, 0, 1000) == Health::Good);
    CHECK(roaming::health(h, 1, 1000) == Health::Weak);
    // Moves compare levels above each repeater's own floor.
    h.heard(0, -80, -101, 2000);
    CHECK(moveTo(h, 1, Health::Weak, l, 2000) == 0);
}

TEST_CASE("the repeater in use's activity: busy on the air and between overs, idle in a beacon")
{
    Activity a;
    CHECK_FALSE(a.busy(0));
    a.heard(false, 1000); // a beacon starts
    CHECK(a.busy(1000));
    CHECK_FALSE(a.idle(1000 + Activity::SettleMs - 1)); // a call header may still follow
    a.heard(false, 1000 + Activity::SettleMs);
    CHECK(a.idle(1000 + Activity::SettleMs));
    CHECK_FALSE(a.busy(1000 + Activity::SettleMs + Activity::OnAirMs)); // off the air
    // A call: busy until the gap between overs has passed, never idle.
    a.heard(true, 10'000);
    a.heard(false, 12'000); // its hang time
    CHECK_FALSE(a.idle(12'000));
    CHECK(a.busy(10'000 + Activity::CallGapMs - 1));
    CHECK_FALSE(a.busy(10'000 + Activity::CallGapMs));
    // A new transmission starts the settle time again.
    a.heard(false, 30'000);
    CHECK_FALSE(a.idle(30'000));
    a.clear();
    CHECK_FALSE(a.busy(30'000));
}

TEST_CASE("a call for others: listening goes on during it and right after it")
{
    Activity a;
    a.heard(true, 1000); // a call's header, its target not yet known
    CHECK(a.busy(1000));
    CHECK_FALSE(a.idle(1000 + Activity::SettleMs));
    a.otherCall(1100); // the radio found it is for others
    for (std::uint32_t t = 1200; t <= 20'000; t += 60) {
        a.heard(true, t);
        if (t % 1000 < 60) {
            a.otherCall(t);
        }
    }
    CHECK_FALSE(a.busy(20'000));
    CHECK(a.idle(20'000)); // checks go on during it
    // It ends; a beacon follows: no gap between overs to wait for.
    a.heard(false, 25'000);
    a.heard(false, 25'000 + Activity::SettleMs);
    CHECK(a.idle(25'000 + Activity::SettleMs));
    // A call of interest (for this radio, or its own transmission) holds
    // listening back as before.
    a.callHeard(30'000);
    CHECK(a.busy(30'000 + Activity::CallGapMs - 1));
    CHECK_FALSE(a.idle(30'000 + Activity::CallGapMs - 1));
    CHECK_FALSE(a.busy(30'000 + Activity::CallGapMs));
    // A new call whose target is not known yet counts as of interest.
    a.heard(true, 50'000);
    CHECK(a.busy(50'000 + Activity::CallGapMs - 1));
}

TEST_CASE("a call holds listening off until the gap between overs has passed from its end")
{
    Activity a;
    a.heard(true, 1000); // the call's header
    for (std::uint32_t t = 2000; t <= 12'000; t += 1000) {
        a.heard(false, t); // its timing keeps it on the air; no burst of the call seen
    }
    CHECK(a.idle(12'000)); // by its bursts alone the call no longer counts
    a.callHeard(12'000);   // the radio still hears the call, or it has just ended
    CHECK_FALSE(a.idle(12'000));
    for (std::uint32_t t = 13'000; t < 12'000 + Activity::CallGapMs; t += 1000) {
        a.heard(false, t);
        CHECK_FALSE(a.idle(t));
    }
    a.heard(false, 12'000 + Activity::CallGapMs);
    CHECK(a.idle(12'000 + Activity::CallGapMs));
}

TEST_CASE("good or weak: one check at a time during the idle transmission; none while strong")
{
    HeardList h;
    h.heard(0, Floor + 30, Floor, 1000); // strong: no listening
    Listening v;
    CHECK_FALSE(v.due(h, 0, true, 1000));
    for (const int db : {20, 3}) { // good, weak
        Listening w;
        h.heard(1, Floor + db, Floor, 1000 + static_cast<std::uint32_t>(db));
        CHECK(w.due(h, 1, true, 2000)); // the search at the start
        const std::uint32_t t = 2000 + Listening::BurstMs;
        CHECK_FALSE(w.due(h, 1, false, t));
        CHECK(w.due(h, 1, true, t));
        CHECK_FALSE(w.passing());
        w.done(t);
        CHECK_FALSE(w.due(h, 1, true, t + Listening::HopMs - 1));
        CHECK(w.due(h, 1, true, t + Listening::HopMs));
    }
}

TEST_CASE("not heard after the second beacon missed a minute apart, not between two 2 minutes apart")
{
    // A minute apart, 4.32 s: the silence up to the beacon after one, then
    // after two missed.
    CHECK(120'000U - 4'320U < HeardList::NotHeardMs);
    CHECK(180'000U - 4'320U > HeardList::NotHeardMs);
    // 2 minutes apart, 9.12 s or 2.04 s.
    CHECK(120'000U - 2'040U < HeardList::NotHeardMs);
}

TEST_CASE("a pass made before the zone changed skips positions the zone no longer has")
{
    const HeardList h;
    Listening v;
    const std::uint32_t five[] = {438'000'000, 438'100'000, 438'200'000, 438'300'000, 438'400'000};
    CHECK(v.next(h, five, 0, 0) == 1); // the frequency in use is left out
    const std::uint32_t two[] = {438'000'000, 438'100'000};
    CHECK(v.next(h, two, 0, 0) == -1); // 2, 3 and 4 are gone
    CHECK(v.passDone());
}

TEST_CASE("another zone: a new pass starts in the new zone's order")
{
    const HeardList h;
    Listening v;
    const std::uint32_t three[] = {438'000'000, 438'100'000, 438'200'000};
    CHECK(v.next(h, three, 0, 0) == 1);
    // The same repeaters in another order: the old pass would give 2 next.
    const std::uint32_t reordered[] = {438'200'000, 438'000'000, 438'100'000};
    v.restartPass();
    CHECK(v.next(h, reordered, 1, 0) == 0);
    CHECK(v.next(h, reordered, 1, 0) == 2);
    CHECK(v.passDone());
}

TEST_CASE("another zone: the heard list follows its repeaters to their new positions")
{
    HeardList h;
    h.heard(0, Floor + 20, Floor, 1000);
    h.heard(1, Floor + 12, Floor, 1000);
    h.heard(2, Floor + 8, Floor, 1000);
    h.keep(2);
    // 0 moves to 2, 1 is not in the new zone, 2 moves to 0; 3 was never there.
    const std::int16_t moved[] = {2, -1, 0};
    h.renumber(moved);
    REQUIRE(h.entries().size() == 2);
    REQUIRE(h.find(2) != nullptr);
    CHECK(h.find(2)->levelDb() == 20);
    REQUIRE(h.find(0) != nullptr);
    CHECK(h.find(0)->levelDb() == 8);
    CHECK(h.find(1) == nullptr);
    // The one in use, now at 0, is never dropped from a full list.
    for (std::uint8_t p = 10; p < 10 + HeardList::Capacity; ++p) {
        h.heard(p, Floor + 30, Floor, 2000 + p);
    }
    CHECK(h.find(0) != nullptr);
}

TEST_CASE("good: a search at the start, then after GoodGapMs; it waits while busy")
{
    HeardList h;
    std::uint32_t t = 1000;
    h.heard(0, Floor + 20, Floor, t);
    Listening v;
    CHECK_FALSE(v.due(h, 0, false, t, true)); // busy: it waits
    std::uint32_t next = 0;
    REQUIRE(v.bursts(t, next) == Listening::Bursts::Later);
    CHECK(next == t);
    CHECK(v.due(h, 0, false, t));
    CHECK(v.passing());
    CHECK(v.bursts(t, next) == Listening::Bursts::Now);
    v.done(t);
    CHECK_FALSE(v.due(h, 0, false, t + Listening::DwellMs - 1));
    CHECK(v.due(h, 0, false, t + Listening::DwellMs));
    CHECK_FALSE(v.due(h, 0, false, t + 2000, true)); // busy: no pass
    t += Listening::BurstMs;
    CHECK_FALSE(v.due(h, 0, false, t));
    CHECK_FALSE(v.passing());
    REQUIRE(v.bursts(t, next) == Listening::Bursts::Later);
    CHECK(next == t + Listening::GoodGapMs);
    h.heard(0, Floor + 20, Floor, t + Listening::GoodGapMs - 1000);
    CHECK_FALSE(v.due(h, 0, false, t + Listening::GoodGapMs - 1));
    CHECK(v.due(h, 0, false, t + Listening::GoodGapMs));
}

TEST_CASE("the search at the start goes on when the repeater in use is heard good, and ends when strong")
{
    HeardList h;
    Listening v;
    CHECK(v.due(h, 0, false, 1000)); // quiet: not heard yet
    h.heard(0, Floor + 20, Floor, 5000);
    CHECK(v.due(h, 0, false, 5000));
    CHECK(v.due(h, 0, false, 1000 + Listening::BurstMs - 1));
    CHECK_FALSE(v.due(h, 0, false, 1000 + Listening::BurstMs));
    HeardList g;
    Listening w;
    CHECK(w.due(g, 0, false, 1000));
    g.heard(0, Floor + 30, Floor, 5000);
    CHECK_FALSE(w.due(g, 0, false, 5000));
    CHECK_FALSE(w.passing());
    std::uint32_t next = 0;
    CHECK(w.bursts(5000, next) == Listening::Bursts::None);
}

TEST_CASE("a turn for the worse brings a search at once, one for the better does not")
{
    const Levels l;
    HeardList h;
    std::uint32_t t = 1000;
    // Three readings at @p db: the level is @p db.
    auto steady = [&](int db) {
        for (int k = 0; k < 3; ++k) {
            t += 5000;
            h.heard(0, Floor + db, Floor, t, l);
        }
    };
    Listening v;
    steady(l.strongDb);
    CHECK_FALSE(v.due(h, 0, false, t));
    steady(l.strongDb - l.backDb - 1); // strong to good
    REQUIRE(roaming::health(h, 0, t) == Health::Good);
    CHECK(v.due(h, 0, false, t));
    const std::uint32_t end = t + Listening::BurstMs;
    steady(l.weakDb - 1); // good to weak while it runs: no second one after it
    REQUIRE(roaming::health(h, 0, t) == Health::Weak);
    CHECK(v.due(h, 0, false, t));
    t = end;
    CHECK_FALSE(v.due(h, 0, false, t));
    steady(l.weakDb + l.backDb); // weak to good
    REQUIRE(roaming::health(h, 0, t) == Health::Good);
    CHECK_FALSE(v.due(h, 0, false, t));
    steady(l.weakDb - 1);
    CHECK(v.due(h, 0, false, t)); // weak again: one at once
    CHECK(v.passing());
}

TEST_CASE("none in use yet: a search at once")
{
    const HeardList h;
    Listening v;
    CHECK(v.due(h, -1, false, 1000));
    CHECK(v.passing());
}

TEST_CASE("a move: the search goes on, or one begins, unless the new one is strong")
{
    HeardList h;
    h.heard(1, Floor + 10, Floor, 2000); // weak
    Listening v;
    CHECK(v.due(h, 0, false, 1000)); // not heard: a search
    CHECK(v.due(h, 1, false, 2000)); // moved to the weak one: it goes on
    CHECK(v.passing());
    CHECK(v.due(h, 1, false, 1000 + Listening::BurstMs - 1));
    CHECK_FALSE(v.due(h, 1, false, 1000 + Listening::BurstMs));
    std::uint32_t t = 1000 + Listening::BurstMs + 1000;
    h.heard(2, Floor + 18, Floor, t); // moved to a good one, none running
    CHECK(v.due(h, 2, false, t));
    CHECK(v.passing());
    h.heard(3, Floor + 40, Floor, t + 1000); // moved to a strong one
    CHECK_FALSE(v.due(h, 3, false, t + 1000));
    CHECK_FALSE(v.passing());
}

TEST_CASE("not heard: a search at once, the gaps short again after it was heard")
{
    HeardList h;
    h.heard(0, Floor + 20, Floor, 1000);
    Listening v;
    v.due(h, 0, false, 1000);
    std::uint32_t t = 1000 + HeardList::NotHeardMs;
    CHECK_FALSE(v.due(h, 0, false, t - 1));
    CHECK(v.due(h, 0, false, t));
    t += Listening::BurstMs;
    for (const std::uint32_t gap : {60'000U, 120'000U, 240'000U, 300'000U, 300'000U}) {
        CHECK_FALSE(v.due(h, 0, false, t + gap - 1));
        CHECK(v.due(h, 0, false, t + gap));
        t += gap + Listening::BurstMs;
    }
    h.heard(0, Floor + 20, Floor, t);
    CHECK_FALSE(v.due(h, 0, false, t));
    t += HeardList::NotHeardMs;
    CHECK(v.due(h, 0, false, t));
    t += Listening::BurstMs;
    CHECK_FALSE(v.due(h, 0, false, t + 60'000 - 1));
    CHECK(v.due(h, 0, false, t + 60'000));
}

TEST_CASE("weak: searches with gaps of 1, 2, 4, then 5 minutes, and single checks between them")
{
    HeardList h;
    std::uint32_t last = 1000;
    h.heard(0, Floor + 4, Floor, last);
    auto hearUntil = [&](std::uint32_t t) {
        while (last + 30'000 <= t) {
            last += 30'000;
            h.heard(0, Floor + 4, Floor, last);
        }
    };
    Listening v;
    std::uint32_t t = 1000;
    CHECK(v.due(h, 0, false, t));
    t += Listening::BurstMs;
    for (const std::uint32_t gap : {60'000U, 120'000U, 240'000U, 300'000U, 300'000U}) {
        hearUntil(t + gap - 1);
        CHECK_FALSE(v.due(h, 0, false, t + gap - 1));
        CHECK(v.due(h, 0, true, t + gap - 1)); // an idle transmission: a single check
        CHECK_FALSE(v.passing());
        hearUntil(t + gap);
        CHECK(v.due(h, 0, false, t + gap));
        CHECK(v.passing());
        t += gap + Listening::BurstMs;
    }
}

TEST_CASE("an unanswered wake-up never makes a repeater look better")
{
    HeardList h;
    h.heard(0, Floor + 4, Floor, 1000);
    h.unanswered(0, 2000);
    CHECK(roaming::health(h, 0, 2000) == Health::Weak);
    h.heard(1, Floor + 30, Floor, 1000);
    h.unanswered(1, 2000);
    CHECK(roaming::health(h, 1, 2000) == Health::Weak);
}

TEST_CASE("weak: a level too close to the noise on the channel, as well as a low one")
{
    const Levels l;
    HeardList h;
    h.keep(0);
    std::uint32_t t = 1000;
    // Three readings at @p dbm: the level is @p dbm.
    auto steady = [&](int dbm) {
        for (int k = 0; k < 3; ++k) {
            t += 5000;
            h.heard(0, dbm, Floor, t, l);
        }
        return roaming::health(h, 0, t);
    };
    auto quiet = [&](int dbm) {
        for (std::size_t k = 0; k < HeardList::NoiseReadings; ++k) {
            t += HeardList::NoiseEveryMs;
            h.quiet(dbm, t);
        }
    };
    const int dbm = Floor + l.weakDb + l.backDb + 3;
    CHECK(steady(dbm) == Health::Good);
    quiet(dbm - 40); // a quiet channel changes nothing
    CHECK(steady(dbm) == Health::Good);
    quiet(dbm - l.snrDb);
    CHECK(steady(dbm) == Health::Good);
    quiet(dbm - l.snrDb + 1);
    CHECK(steady(dbm) == Health::Weak);
    CHECK(h.find(0)->noisy);
    quiet(dbm - l.snrDb - l.backDb + 1); // good again only backDb past it
    CHECK(steady(dbm) == Health::Weak);
    quiet(dbm - l.snrDb - l.backDb);
    CHECK(steady(dbm) == Health::Good);
    // A low level is weak on a quiet channel too.
    quiet(-120);
    CHECK(steady(Floor + l.weakDb - 1) == Health::Weak);
    CHECK_FALSE(h.find(0)->noisy);
    // Other repeaters, and one not yet in use for long, go by the level.
    quiet(-70);
    h.heard(1, dbm, Floor, t, l);
    CHECK_FALSE(h.find(1)->weak);
    h.keep(1);
    h.heard(1, dbm, Floor, t + 1000, l);
    CHECK_FALSE(h.find(1)->weak);
}

TEST_CASE("the noise is the lowest of three readings, taken apart")
{
    HeardList h;
    h.keep(0);
    int dbm = 0;
    CHECK(h.noiseDue(0));
    h.quiet(-90, 1000);
    CHECK_FALSE(h.noiseDue(1000 + HeardList::NoiseEveryMs - 1));
    CHECK(h.noiseDue(1000 + HeardList::NoiseEveryMs));
    h.quiet(-120, 1000 + HeardList::NoiseEveryMs - 1); // too soon
    h.quiet(-95, 1000 + HeardList::NoiseEveryMs);
    CHECK_FALSE(h.noise(dbm));                        // two only
    h.quiet(-70, 1000 + 2 * HeardList::NoiseEveryMs); // another station
    REQUIRE(h.noise(dbm));
    CHECK(dbm == -95);
    h.keep(0);
    CHECK(h.noise(dbm));
    h.keep(1); // another channel
    CHECK_FALSE(h.noise(dbm));
}

TEST_CASE("not heard: passes in bursts, with a dwell on the repeater in use between them")
{
    const HeardList h; // the one in use not heard: quiet
    Listening v;
    const std::uint32_t t0 = 5000;
    CHECK(v.due(h, 0, false, t0));
    v.done(t0 + 4000); // a pass took four seconds
    CHECK_FALSE(v.due(h, 0, false, t0 + 4000 + Listening::DwellMs - 1));
    CHECK(v.due(h, 0, false, t0 + 4000 + Listening::DwellMs));
    CHECK(v.due(h, 0, false, t0 + Listening::BurstMs - 1));
    CHECK_FALSE(v.due(h, 0, false, t0 + Listening::BurstMs));
    const std::uint32_t b1 = t0 + Listening::BurstMs + Listening::FirstGapMs;
    CHECK(v.due(h, 0, false, b1)); // a burst after the first gap
    CHECK(v.due(h, 0, false, b1 + Listening::BurstMs - 1));
    CHECK_FALSE(v.due(h, 0, false, b1 + Listening::BurstMs + Listening::FirstGapMs));
    CHECK(v.due(h, 0, false, b1 + Listening::BurstMs + 2 * Listening::FirstGapMs)); // the gap doubled
    // The gaps stop growing at the longest.
    std::uint32_t t = b1 + Listening::BurstMs;
    std::uint32_t gap = 2 * Listening::FirstGapMs;
    for (int k = 0; k < 6; ++k) {
        t += gap;
        CHECK(v.due(h, 0, false, t));
        t += Listening::BurstMs;
        gap = std::min(gap * 2, Listening::MaxGapMs);
    }
    CHECK(gap == Listening::MaxGapMs);
    CHECK_FALSE(v.due(h, 0, false, t + Listening::MaxGapMs - 1));
    CHECK(v.due(h, 0, false, t + Listening::MaxGapMs));
    // Heard again, then quiet again: a burst at once.
    HeardList g;
    g.heard(0, Floor + 8, Floor, 2'000'000);
    CHECK(v.due(g, 0, true, 2'000'000));
    CHECK(v.due(g, 0, false, 2'000'000 + HeardList::ValidMs));
}

TEST_CASE("a pass checks the heard ones strongest first, each frequency once")
{
    HeardList h;
    const std::array<std::uint32_t, 6> hz{438'075'000, 434'575'000, 145'637'500, 434'575'000, 439'000'000, 438'075'000};
    h.heard(1, Floor + 5, Floor, 1000);
    h.heard(2, Floor + 9, Floor, 1000);
    h.heard(3, Floor + 7, Floor, 1000);  // the same frequency as 1
    h.heard(5, Floor + 20, Floor, 1000); // the same frequency as the one in use
    Listening v;
    CHECK(v.next(h, hz, 0, 1000) == 2);
    CHECK(v.next(h, hz, 0, 1000) == 3);
    // 1 shares 3's frequency, 5 the one in use's; then the rest of the zone.
    CHECK(v.next(h, hz, 0, 1000) == 4);
    CHECK(v.next(h, hz, 0, 1000) == 2); // the next pass
    // Nothing to check: a zone of the one in use alone.
    const std::array<std::uint32_t, 1> one{438'075'000};
    Listening w;
    CHECK(w.next(HeardList{}, one, 0, 1000) == -1);
}

TEST_CASE("with none heard, a pass is the zone in its order")
{
    HeardList h;
    std::array<std::uint32_t, 10> hz{};
    for (std::size_t i = 0; i < hz.size(); ++i) {
        hz[i] = 430'000'000 + static_cast<std::uint32_t>(i) * 25'000;
    }
    Listening v;
    // In use: position 1, skipped.
    for (const int expected : {0, 2, 3, 4, 5, 6, 7, 8, 9}) {
        CHECK(v.next(h, hz, 1, 0) == expected);
        CHECK(v.passDone() == (expected == 9));
    }
    CHECK(v.next(h, hz, 1, 0) == 0); // the next pass
    CHECK_FALSE(v.passDone());
}

TEST_CASE("the channel's own repeater is the zone's site with its frequencies and colour code")
{
    using dmm::services::RoamingSite;
    const std::array<RoamingSite, 4> sites = {
        RoamingSite{145'600'000, 145'000'000, 1},
        RoamingSite{438'200'000, 430'600'000, 2},
        RoamingSite{438'200'000, 430'600'000, 3},
        RoamingSite{439'000'000, 431'400'000, std::nullopt},
    };
    CHECK(roaming::ownSite(sites, {438'200'000, 430'600'000, 3}) == 2);
    CHECK(roaming::ownSite(sites, {145'600'000, 145'000'000, 1}) == 0);
    // A site without a colour code takes the channel's.
    CHECK(roaming::ownSite(sites, {439'000'000, 431'400'000, 7}) == 3);
    // Another colour code, another pair or a simplex channel: none.
    CHECK(roaming::ownSite(sites, {145'600'000, 145'000'000, 2}) == -1);
    CHECK(roaming::ownSite(sites, {438'200'000, 438'200'000, 2}) == -1);
    CHECK(roaming::ownSite({}, {145'600'000, 145'000'000, 1}) == -1);
}

TEST_CASE("a chosen channel starts on its own repeater, not on another channel's")
{
    const roaming::OwnRepeater twoMetre{145'600'000, 145'000'000, 1};
    const roaming::OwnRepeater seventyCm{438'200'000, 430'600'000, 1};
    roaming::ChannelStart start;
    // The start, on a channel of repeater 0, which roaming then leaves for
    // repeater 4.
    CHECK(start.use(twoMetre, true, true, 0, -1) == 0);
    // A channel of another repeater: its own, not the one roaming found.
    CHECK(start.use(seventyCm, true, true, 1, 4) == 1);
    // Its own frequencies when they are none of the zone's.
    CHECK(start.use(twoMetre, true, true, -1, 1) == -1);
    CHECK(start.use(seventyCm, true, true, 1, -1) == 1);
}

TEST_CASE("a talkgroup on the same repeater keeps the repeater roaming found")
{
    const roaming::OwnRepeater a{438'200'000, 430'600'000, 1};
    const roaming::OwnRepeater sameOtherCode{438'200'000, 430'600'000, 2};
    roaming::ChannelStart start;
    CHECK(start.use(a, true, true, 0, -1) == 0);
    // Roaming moved to repeater 3; another channel naming repeater 0 keeps it.
    CHECK(start.use(a, true, true, 0, 3) == 3);
    // Another colour code names another repeater.
    CHECK(start.use(sameOtherCode, true, true, -1, 3) == -1);
    CHECK(start.use(a, true, true, 0, 3) == 0);
    CHECK(start.use(a, true, true, 0, 3) == 3);
    // After a channel that does not roam, also on the same frequencies, a
    // roaming channel starts on its own repeater.
    CHECK(start.use(a, false, true, 0, 3) == 0);
    CHECK(start.use(a, true, true, 0, 3) == 0);
}

TEST_CASE("a channel whose settings change keeps the repeater in use")
{
    const roaming::OwnRepeater a{438'200'000, 430'600'000, 1};
    roaming::ChannelStart start;
    CHECK(start.use(a, true, true, 0, -1) == 0);
    CHECK(start.use(a, true, false, 0, 5) == 5);
    // None in use, for example after another roaming zone: its own.
    CHECK(start.use(a, true, false, 2, -1) == 2);
    // A settings change of a channel of another repeater than the one set
    // before: the channel changed too, so it starts on its own repeater.
    const roaming::OwnRepeater b{145'600'000, 145'000'000, 1};
    CHECK(start.use(b, true, false, 1, 5) == 1);
    CHECK(start.use(b, true, false, 1, 5) == 5);
}

TEST_CASE("a channel that starts roaming on a settings change counts for the next talkgroup")
{
    const roaming::OwnRepeater a{438'200'000, 430'600'000, 1};
    roaming::ChannelStart start;
    // Chosen while the roaming zone has no repeaters: it does not roam.
    CHECK(start.use(a, false, true, -1, -1) == -1);
    // A roaming zone with its repeater is chosen in the menu; roaming then
    // moves to repeater 3, and a talkgroup on the same repeater keeps it.
    CHECK(start.use(a, true, false, 0, -1) == 0);
    CHECK(start.use(a, true, true, 0, 3) == 3);
}

TEST_CASE("swapping dual watch's sides keeps the repeater in use between roaming channels")
{
    const roaming::OwnRepeater a{438'200'000, 430'600'000, 1};
    const roaming::OwnRepeater b{145'600'000, 145'000'000, 1};
    roaming::ChannelStart start;
    CHECK(start.use(a, true, true, 0, -1) == 0);
    // Roaming moved to repeater 3; the other side, a roaming channel of
    // another repeater, listened through it and becomes the main side.
    CHECK(start.use(b, true, false, 1, 3, true) == 3);
    // And back.
    CHECK(start.use(a, true, false, 0, 3, true) == 3);
    // A side that does not roam, or one that comes after one that did not,
    // starts on its own.
    CHECK(start.use(b, false, false, 1, 3, true) == 1);
    CHECK(start.use(a, true, false, 0, 3, true) == 0);
}

TEST_CASE("a reading just begun is known as such until it has its bursts")
{
    HeardList h;
    CHECK_FALSE(h.readingStarting(0, 720));
    h.started(2, -80, Floor, 1000);
    CHECK(h.readingStarting(1000, 720));
    CHECK(h.readingStarting(1719, 720));
    CHECK_FALSE(h.readingStarting(1720, 720));
    // With its bursts it no longer needs the time.
    for (int i = 1; i < HeardList::ReadingBursts; ++i) {
        h.stillHeard(2, -80, Floor, 1000 + static_cast<std::uint32_t>(i) * 60);
    }
    CHECK_FALSE(h.readingStarting(1500, 720));
}
