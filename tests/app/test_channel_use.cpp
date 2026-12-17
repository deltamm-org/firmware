// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Tommi Tauriainen

#include "channel_use.h"

#include <doctest/doctest.h>

using dmm::app::radio::callGoesOn;
using dmm::app::radio::keepsTransmission;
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

TEST_CASE("a transmission goes on through a squelch type or power change")
{
    CHECK(keepsTransmission(fmChannel(), fmChannel(), false));
    CHECK(keepsTransmission(dmrChannel(), dmrChannel(), false));

    Channel c = fmChannel();
    c.squelchMode = SquelchMode::Tone;
    c.power = PowerLevel::Low;
    CHECK(keepsTransmission(fmChannel(), c, false));

    Channel d = dmrChannel();
    d.power = PowerLevel::Turbo;
    d.squelchMode = SquelchMode::ToneOrSignalling;
    CHECK(keepsTransmission(dmrChannel(), d, false));
}

TEST_CASE("a chosen channel, or another frequency, mode or transmit set-up, ends a transmission")
{
    // Chosen by the user, even where it is set up alike.
    CHECK_FALSE(keepsTransmission(fmChannel(), fmChannel(), true));
    CHECK_FALSE(keepsTransmission(dmrChannel(), dmrChannel(), true));

    CHECK_FALSE(keepsTransmission(fmChannel(), dmrChannel(), false));
    Channel c = fmChannel();
    c.receiveHz += 12'500;
    CHECK_FALSE(keepsTransmission(fmChannel(), c, false));
    c = fmChannel();
    c.transmitHz += 600'000;
    CHECK_FALSE(keepsTransmission(fmChannel(), c, false));
    c = fmChannel();
    c.mode = ChannelMode::AnalogDigital;
    CHECK_FALSE(keepsTransmission(fmChannel(), c, false));
    c = fmChannel();
    c.wide = false;
    CHECK_FALSE(keepsTransmission(fmChannel(), c, false));
    c = fmChannel();
    c.receiveOnly = true;
    CHECK_FALSE(keepsTransmission(fmChannel(), c, false));
    c = fmChannel();
    c.receiveTone = Tone{Tone::Kind::Ctcss, 1000, false};
    CHECK_FALSE(keepsTransmission(fmChannel(), c, false));
    c = fmChannel();
    c.transmitTone = Tone{Tone::Kind::Dcs, 023, false};
    CHECK_FALSE(keepsTransmission(fmChannel(), c, false));
    c = fmChannel();
    c.transmitPermit = dmm::services::TransmitPermit::ChannelFree;
    CHECK_FALSE(keepsTransmission(fmChannel(), c, false));
    c = fmChannel();
    c.name[0] = 'B';
    CHECK_FALSE(keepsTransmission(fmChannel(), c, false));

    Channel d = dmrChannel();
    d.dmr.slot = 1;
    CHECK_FALSE(keepsTransmission(dmrChannel(), d, false));
    d = dmrChannel();
    d.dmr.contact.id = 92;
    CHECK_FALSE(keepsTransmission(dmrChannel(), d, false));
    d = dmrChannel();
    d.roaming = true;
    CHECK_FALSE(keepsTransmission(dmrChannel(), d, false));
}

TEST_CASE("a call goes on through a squelch or power change on the channel in use only")
{
    Channel c = fmChannel();
    c.power = PowerLevel::Low;
    c.squelchMode = SquelchMode::Tone;
    CHECK(callGoesOn(true, false, fmChannel(), c, false));
    // A frequency set from the console is no channel in use.
    CHECK_FALSE(callGoesOn(false, false, fmChannel(), c, false));
    // A new roaming zone waiting is taken with the channel.
    CHECK_FALSE(callGoesOn(true, true, fmChannel(), c, false));
    // A channel chosen, or one set up otherwise.
    CHECK_FALSE(callGoesOn(true, false, fmChannel(), c, true));
    CHECK_FALSE(callGoesOn(true, false, fmChannel(), dmrChannel(), false));
}
