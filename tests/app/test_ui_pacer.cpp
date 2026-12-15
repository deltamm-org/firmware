// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Tommi Tauriainen

#include "ui_pacer.h"

#include <doctest/doctest.h>

#include <cstdint>

using dmm::app::ui::UiPacer;

namespace {

constexpr std::uint32_t IdleMs = 100;
constexpr std::uint8_t WholeAndChannel = UiPacer::Whole | UiPacer::Channel;

// The CPU as the ui task's loop leaves it: busy, or free for the
// lowest-priority task (the one that feeds the watchdog).
struct Cpu
{
    std::uint32_t now = 1000;
    std::uint32_t busySince = 1000;
    std::uint32_t longestBusy = 0;

    void busy(std::uint32_t ms)
    {
        now += ms;
        if (now - busySince > longestBusy) {
            longestBusy = now - busySince;
        }
    }
    void idle(std::uint32_t ms)
    {
        if (ms == 0) {
            return;
        }
        now += ms;
        busySince = now;
    }
};

// Console commands as the link task, of lower priority than the ui, reads
// them: up to @c perLook each time it looks, every @c stepMs; fallen behind,
// it looks again a tick later. A command comes only while the ui waits,
// and costs the link @c ownMs.
struct LinkSource
{
    int left;
    std::uint32_t ownMs;
    int perLook = 3;
    std::uint32_t stepMs = 20;
    std::uint32_t wake = 1000;
    int taken = 0;

    bool receive(Cpu &cpu, std::uint32_t waitMs)
    {
        if (waitMs == 0) {
            return false;
        }
        if (left == 0) {
            cpu.idle(waitMs);
            return false;
        }
        if (taken == perLook) {
            taken = 0;
            if (cpu.now - wake >= stepMs) {
                wake = cpu.now + 1 - stepMs;
            }
            wake += stepMs;
        }
        if (wake > cpu.now) {
            if (wake - cpu.now > waitMs) {
                cpu.idle(waitMs);
                return false;
            }
            cpu.idle(wake - cpu.now);
        }
        --left;
        ++taken;
        cpu.busy(ownMs);
        return true;
    }
    bool done() const { return left == 0; }
};

// Events from a task of higher priority (keys, the knob): one every
// @c everyMs until @c endMs, queued while the ui is busy.
struct HigherPrioritySource
{
    std::uint32_t next;
    std::uint32_t everyMs;
    std::uint32_t endMs;

    bool receive(Cpu &cpu, std::uint32_t waitMs)
    {
        if (next >= endMs) {
            cpu.idle(waitMs);
            return false;
        }
        if (next <= cpu.now) {
            next += everyMs;
            return true;
        }
        if (next - cpu.now > waitMs) {
            cpu.idle(waitMs);
            return false;
        }
        cpu.idle(next - cpu.now);
        next += everyMs;
        return true;
    }
    bool done() const { return next >= endMs; }
};

struct Result
{
    std::uint32_t longestBusy = 0;
    std::uint32_t drawingMs = 0;
    std::uint32_t tookMs = 0;
    int messages = 0;
    int draws = 0;
    int channelsSent = 0;
    int lastDrawn = 0;
    int lastSent = 0;
    // The channel had gone to the radio each time a message came.
    bool sentBeforeNext = true;
};

// The ui task's loop as ui.cpp runs it: each message changes the channel
// and the whole screen, and costs @p handleMs; a drawing costs @p drawMs.
template <typename Source>
Result run(Source &source, std::uint32_t handleMs, std::uint32_t drawMs)
{
    UiPacer pacer;
    Cpu cpu;
    Result r;
    const std::uint32_t start = cpu.now;
    while (!source.done() || pacer.wanted() != 0) {
        const int before = r.messages;
        const bool got = source.receive(cpu, pacer.waitMs(cpu.now, IdleMs));
        if (got) {
            if (r.lastSent != before) {
                r.sentBeforeNext = false;
            }
            ++r.messages;
            cpu.busy(handleMs);
            pacer.want(WholeAndChannel, cpu.now);
        }
        if (pacer.channelDue(cpu.now, !got) && pacer.takeChannel()) {
            ++r.channelsSent;
            r.lastSent = r.messages;
        }
        if (pacer.drawingDue(cpu.now, !got)) {
            const std::uint32_t from = cpu.now;
            pacer.takeDrawing();
            cpu.busy(drawMs);
            pacer.drawn(from, cpu.now);
            ++r.draws;
            r.drawingMs += drawMs;
            r.lastDrawn = r.messages;
        }
        REQUIRE(cpu.now - start < 60'000);
    }
    r.longestBusy = cpu.longestBusy;
    r.tookMs = cpu.now - start;
    return r;
}

} // namespace

TEST_CASE("ui pacer: nothing wanted, nothing due")
{
    UiPacer p;
    CHECK(p.wanted() == 0);
    CHECK(p.waitMs(0, IdleMs) == IdleMs);
    CHECK_FALSE(p.drawingDue(0, true));
    CHECK_FALSE(p.channelDue(0, true));
}

TEST_CASE("ui pacer: a first change is carried out at once once quiet")
{
    UiPacer p;
    p.want(WholeAndChannel, 500);
    CHECK(p.waitMs(500, IdleMs) == 0);
    CHECK_FALSE(p.drawingDue(500, false));
    CHECK_FALSE(p.channelDue(500, false));
    CHECK(p.channelDue(500, true));
    CHECK(p.takeChannel());
    CHECK_FALSE(p.takeChannel());
    CHECK(p.drawingDue(500, true));
    CHECK(p.takeDrawing() == UiPacer::Whole);
    CHECK(p.wanted() == 0);
}

TEST_CASE("ui pacer: after a drawing, the next one waits as long as it took")
{
    UiPacer p;
    p.want(UiPacer::Whole, 0);
    p.takeDrawing();
    p.drawn(0, 55);
    p.want(UiPacer::List | UiPacer::Menu, 60);
    CHECK(p.waitMs(60, IdleMs) == 50);
    CHECK_FALSE(p.drawingDue(60, true));
    CHECK_FALSE(p.drawingDue(109, true));
    CHECK(p.waitMs(110, IdleMs) == 0);
    CHECK(p.drawingDue(110, true));
    CHECK(p.takeDrawing() == (UiPacer::List | UiPacer::Menu));
}

TEST_CASE("ui pacer: the channel goes without waiting for the pause")
{
    UiPacer p;
    p.want(UiPacer::Whole, 0);
    p.takeDrawing();
    p.drawn(0, 55);
    p.want(WholeAndChannel, 56);
    CHECK(p.waitMs(56, IdleMs) == 0);
    CHECK(p.channelDue(56, true));
    CHECK_FALSE(p.drawingDue(56, true));
    CHECK(p.takeChannel());
    CHECK(p.wanted() == UiPacer::Whole);
    CHECK(p.waitMs(56, IdleMs) == 54);
}

TEST_CASE("ui pacer: messages that keep coming hold it back only so long")
{
    UiPacer p;
    p.want(WholeAndChannel, 100);
    CHECK_FALSE(p.channelDue(100 + UiPacer::MaxHoldMs - 1, false));
    CHECK_FALSE(p.drawingDue(100 + UiPacer::MaxHoldMs - 1, false));
    CHECK(p.channelDue(100 + UiPacer::MaxHoldMs, false));
    CHECK(p.drawingDue(100 + UiPacer::MaxHoldMs, false));
}

TEST_CASE("ui pacer: the pause after a slow drawing is limited")
{
    UiPacer p;
    p.want(UiPacer::Whole, 0);
    p.takeDrawing();
    p.drawn(0, 2000);
    p.want(UiPacer::Whole, 2000);
    CHECK(p.waitMs(2000, 1000) == UiPacer::MaxPauseMs);
    CHECK(p.drawingDue(2000 + UiPacer::MaxPauseMs, true));
}

TEST_CASE("ui pacer: a burst of console channel changes leaves the CPU free soon")
{
    // 40 channel changes from the console, back to back.
    LinkSource console{40, 1};
    const Result r = run(console, 5, 55);
    CHECK(r.messages == 40);
    CHECK(r.lastDrawn == 40);
    CHECK(r.lastSent == 40);
    // The radio gets each channel before the next command comes.
    CHECK(r.channelsSent == 40);
    CHECK(r.sentBeforeNext);
    // Drawn fewer times, and never for long without a free moment.
    CHECK(r.draws <= 20);
    CHECK(r.longestBusy < 200);
}

TEST_CASE("ui pacer: a long console burst never keeps the CPU busy")
{
    // 1000 channel changes: the link and the ui never take the CPU whole.
    LinkSource console{1000, 1};
    const Result r = run(console, 5, 55);
    CHECK(r.messages == 1000);
    CHECK(r.lastDrawn == 1000);
    CHECK(r.sentBeforeNext);
    CHECK(r.longestBusy < 200);
}

TEST_CASE("ui pacer: a long fast knob turn never keeps the CPU busy")
{
    // A detent every 10 ms for 5 s.
    HigherPrioritySource knob{1000, 10, 6000};
    const Result r = run(knob, 1, 55);
    CHECK(r.messages == 500);
    CHECK(r.lastDrawn == 500);
    CHECK(r.lastSent == 500);
    // The screen keeps up a few times a second, drawing at most half the
    // time, with the CPU free between drawings.
    CHECK(r.draws >= 20);
    CHECK(r.drawingMs * 100 <= r.tookMs * 55);
    CHECK(r.longestBusy < 200);
}

TEST_CASE("ui pacer: a held key's repeats are each drawn")
{
    // A repeat every 150 ms: slower than drawing, nothing to merge.
    HigherPrioritySource key{1000, 150, 4000};
    const Result r = run(key, 1, 55);
    CHECK(r.messages == 20);
    CHECK(r.draws == 20);
    CHECK(r.channelsSent == 20);
    CHECK(r.longestBusy < 100);
}
