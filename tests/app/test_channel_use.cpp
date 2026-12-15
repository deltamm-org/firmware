// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Tommi Tauriainen

#include "channel_use.h"

#include <doctest/doctest.h>

using dmm::app::radio::receivesAlike;
using dmm::services::Channel;
using dmm::services::ChannelMode;
using dmm::services::PowerLevel;
using dmm::services::SquelchMode;
using dmm::services::Tone;

namespace {

Channel fmChannel()
{
    Channel c;
    c.mode = ChannelMode::Analog;
    c.receiveHz = 145'500'000;
    c.transmitHz = 145'500'000;
    c.wide = true;
    c.power = PowerLevel::High;
    c.receiveTone = Tone{Tone::Kind::Ctcss, 885, false};
    c.transmitTone = Tone{Tone::Kind::Ctcss, 885, false};
    c.squelchMode = SquelchMode::Carrier;
    return c;
}

Channel dmrChannel()
{
    Channel c;
    c.mode = ChannelMode::Digital;
    c.receiveHz = 439'000'000;
    c.transmitHz = 431'400'000;
    c.power = PowerLevel::Mid;
    c.dmr.colourCode = 1;
    c.dmr.slot = 2;
    c.dmr.contact.id = 91;
    return c;
}

} // namespace

TEST_CASE("an unchanged channel receives alike")
{
    CHECK(receivesAlike(fmChannel(), 3, fmChannel(), 3));
    CHECK(receivesAlike(dmrChannel(), 3, dmrChannel(), 3));
}

TEST_CASE("what only changes transmit leaves receive running")
{
    Channel c = fmChannel();
    c.power = PowerLevel::Low;
    c.receiveOnly = true;
    c.transmitTone = Tone{Tone::Kind::Dcs, 023, false};
    c.transmitHz = 145'000'000;
    CHECK(receivesAlike(fmChannel(), 3, c, 3));

    Channel d = dmrChannel();
    d.power = PowerLevel::Turbo;
    d.receiveOnly = true;
    CHECK(receivesAlike(dmrChannel(), 3, d, 3));
}

TEST_CASE("FM-only receive settings do not touch a DMR channel")
{
    Channel d = dmrChannel();
    d.squelchMode = SquelchMode::Tone;
    d.receiveTone = Tone{Tone::Kind::Ctcss, 1000, false};
    d.wide = true;
    CHECK(receivesAlike(dmrChannel(), 3, d, 1));
    CHECK(receivesAlike(dmrChannel(), 3, d, 0));
}

TEST_CASE("an FM channel's squelch, tone squelch and width change receive")
{
    CHECK_FALSE(receivesAlike(fmChannel(), 3, fmChannel(), 4));
    CHECK_FALSE(receivesAlike(fmChannel(), 1, fmChannel(), 0));

    Channel toneSquelch = fmChannel();
    toneSquelch.squelchMode = SquelchMode::Tone;
    CHECK_FALSE(receivesAlike(fmChannel(), 3, toneSquelch, 3));

    // The receive tone counts only while the squelch listens for it.
    Channel otherTone = fmChannel();
    otherTone.receiveTone = Tone{Tone::Kind::Ctcss, 1000, false};
    CHECK(receivesAlike(fmChannel(), 3, otherTone, 3));
    Channel otherToneSquelch = toneSquelch;
    otherToneSquelch.receiveTone = otherTone.receiveTone;
    CHECK_FALSE(receivesAlike(toneSquelch, 3, otherToneSquelch, 3));

    // Every mode that opens on the tone counts as tone squelch; a mode
    // that opens on any carrier does not.
    Channel toneOrSignalling = fmChannel();
    toneOrSignalling.squelchMode = SquelchMode::ToneOrSignalling;
    CHECK_FALSE(receivesAlike(fmChannel(), 3, toneOrSignalling, 3));
    CHECK(receivesAlike(toneSquelch, 3, toneOrSignalling, 3));
    Channel signalling = fmChannel();
    signalling.squelchMode = SquelchMode::Signalling;
    CHECK(receivesAlike(fmChannel(), 3, signalling, 3));

    Channel narrow = fmChannel();
    narrow.wide = false;
    CHECK_FALSE(receivesAlike(fmChannel(), 3, narrow, 3));
}

TEST_CASE("another frequency, mode, DMR setting or roaming changes receive")
{
    Channel c = fmChannel();
    c.receiveHz += 12'500;
    CHECK_FALSE(receivesAlike(fmChannel(), 3, c, 3));

    Channel mixed = fmChannel();
    mixed.mode = ChannelMode::AnalogDigital;
    CHECK_FALSE(receivesAlike(fmChannel(), 3, mixed, 3));
    CHECK_FALSE(receivesAlike(fmChannel(), 3, dmrChannel(), 3));

    Channel d = dmrChannel();
    d.transmitHz = d.receiveHz;
    CHECK_FALSE(receivesAlike(dmrChannel(), 3, d, 3));
    d = dmrChannel();
    d.dmr.colourCode = 2;
    CHECK_FALSE(receivesAlike(dmrChannel(), 3, d, 3));
    d = dmrChannel();
    d.dmr.slot = 1;
    CHECK_FALSE(receivesAlike(dmrChannel(), 3, d, 3));
    d = dmrChannel();
    d.dmr.groupList = 4;
    CHECK_FALSE(receivesAlike(dmrChannel(), 3, d, 3));
    d = dmrChannel();
    d.dmr.contact.id = 92;
    CHECK_FALSE(receivesAlike(dmrChannel(), 3, d, 3));
    d = dmrChannel();
    d.dmr.ownId = 1234;
    CHECK_FALSE(receivesAlike(dmrChannel(), 3, d, 3));
    d = dmrChannel();
    d.roaming = true;
    CHECK_FALSE(receivesAlike(dmrChannel(), 3, d, 3));
}
