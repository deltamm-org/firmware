// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Tommi Tauriainen

#include "radio_logic.h"

#include <doctest/doctest.h>

#include <string>

using dmm::app::radio::logic::Latest;
using dmm::app::radio::logic::PttKey;
using Action = PttKey::Action;

TEST_CASE("PTT: a press is acted on once, its release stops it")
{
    PttKey key;
    CHECK(key.next() == Action::None);
    key.press();
    CHECK(key.changed());
    CHECK(key.next() == Action::Start);
    CHECK_FALSE(key.changed());
    CHECK_FALSE(key.released());
    // Held: no new start, also when the first was refused.
    CHECK(key.next() == Action::None);
    key.release();
    CHECK(key.changed());
    CHECK(key.released());
    CHECK(key.next() == Action::Stop);
    CHECK(key.next() == Action::None);
    CHECK_FALSE(key.released());
}

TEST_CASE("PTT: taps released before the radio looks never start a transmission")
{
    PttKey key;
    for (int i = 0; i < 5; ++i) {
        key.press();
        key.release();
    }
    CHECK(key.changed());
    CHECK(key.next() == Action::Stop);
    CHECK(key.next() == Action::None);
}

TEST_CASE("PTT: a release is never lost behind later presses")
{
    PttKey key;
    key.press();
    CHECK(key.next() == Action::Start);
    // Many taps while the radio is busy; the key ends up.
    for (int i = 0; i < 20; ++i) {
        key.release();
        key.press();
    }
    key.release();
    CHECK(key.next() == Action::Stop);
    CHECK(key.next() == Action::None);
}

TEST_CASE("PTT: a press taken, then released and pressed again, is over")
{
    PttKey key;
    key.press();
    CHECK(key.next() == Action::Start);
    key.release();
    key.press();
    // The call being set up for the first press must not go out.
    CHECK(key.released());
    // The new press, still down, is a new start.
    CHECK(key.next() == Action::Start);
    CHECK_FALSE(key.released());
}

TEST_CASE("Latest: only the newest value is taken, once")
{
    Latest<int> latest;
    int v = 0;
    CHECK_FALSE(latest.waiting());
    CHECK_FALSE(latest.take(v));
    for (int i = 1; i <= 12; ++i) {
        latest.set(i);
    }
    CHECK(latest.waiting());
    CHECK(latest.take(v));
    CHECK(v == 12);
    CHECK_FALSE(latest.waiting());
    CHECK_FALSE(latest.take(v));
}

TEST_CASE("Latest: a value set over a waiting one can keep part of it")
{
    struct Ask
    {
        int channel = 0;
        bool chosen = false;
    };
    auto keepChosen = [](Ask &waiting, const Ask &next) {
        const bool chosen = waiting.chosen || next.chosen;
        waiting = next;
        waiting.chosen = chosen;
    };
    Latest<Ask> latest;
    Ask a;
    // Nothing waiting: the value is taken as it is.
    latest.set(Ask{3, false}, keepChosen);
    CHECK(latest.take(a));
    CHECK(a.channel == 3);
    CHECK_FALSE(a.chosen);
    // A settings change over a chosen channel not yet taken keeps it chosen.
    latest.set(Ask{4, true}, keepChosen);
    latest.set(Ask{4, false}, keepChosen);
    CHECK(latest.take(a));
    CHECK(a.channel == 4);
    CHECK(a.chosen);
    // Once taken, the next value starts afresh.
    latest.set(Ask{4, false}, keepChosen);
    CHECK(latest.take(a));
    CHECK_FALSE(a.chosen);
}

TEST_CASE("Latest: a waiting value can be tested without taking it")
{
    Latest<int> latest;
    bool tested = false;
    auto isFive = [&tested](const int &v) {
        tested = true;
        return v == 5;
    };
    // Nothing waiting: false, and the test is not run.
    CHECK_FALSE(latest.waitingAnd(isFive));
    CHECK_FALSE(tested);
    latest.set(5);
    CHECK(latest.waitingAnd(isFive));
    CHECK(tested);
    latest.set(6);
    CHECK_FALSE(latest.waitingAnd(isFive));
    // Still waiting, to be taken as usual.
    int v = 0;
    CHECK(latest.take(v));
    CHECK(v == 6);
    CHECK_FALSE(latest.waitingAnd(isFive));
}

TEST_CASE("a transmission goes on through volume, GPS power and settings for the next one")
{
    using namespace dmm::app::radio;
    using logic::endsTransmission;
    CHECK_FALSE(endsTransmission(SpeakerVolume{7}));
    CHECK_FALSE(endsTransmission(GpsPower{true}));
    CHECK_FALSE(endsTransmission(GpsPower{false}));
    CHECK_FALSE(endsTransmission(Nudge{}));
    CHECK_FALSE(endsTransmission(BatterySave{1}));
    CHECK_FALSE(endsTransmission(Microphone{false}));
    CHECK_FALSE(endsTransmission(MicrophoneGain{16, 16}));
    CHECK_FALSE(endsTransmission(FmPower{dmm::services::PowerLevel::High}));
    CHECK_FALSE(endsTransmission(FmTone{true, {}}));
    CHECK_FALSE(endsTransmission(RoamAutomatic{true}));
    CHECK_FALSE(endsTransmission(Info{}));
    CHECK_FALSE(endsTransmission(DualWatchStatus{}));
}

TEST_CASE("a retune, a restart, a search, a console test or voice shaping ends a transmission")
{
    using namespace dmm::app::radio;
    using logic::endsTransmission;
    CHECK(endsTransmission(Restart{}));
    CHECK(endsTransmission(FmReceive{145'500'000, false}));
    CHECK(endsTransmission(FmIdle{}));
    CHECK(endsTransmission(FmSquelch{3}));
    CHECK(endsTransmission(FmTone{false, {}}));
    CHECK(endsTransmission(DmrReceive{433'450'000, 1, 1}));
    CHECK(endsTransmission(RoamNow{}));
    CHECK(endsTransmission(RoamUse{0}));
    CHECK(endsTransmission(RoamingSetup{}));
    CHECK(endsTransmission(PttFor{500}));
    CHECK(endsTransmission(ChipTone{1000, 100}));
    CHECK(endsTransmission(ChipCommand{ChipCommand::Chip::Fm, {}}));
    CHECK(endsTransmission(VoiceEnhancement{true}));
}

TEST_CASE("with dual watch, a retune, PTT or a search goes to the main side first")
{
    using namespace dmm::app::radio;
    using logic::needsMainSide;
    CHECK(needsMainSide(FmReceive{145'500'000, false}));
    CHECK(needsMainSide(FmIdle{}));
    CHECK(needsMainSide(FmSquelch{3}));
    CHECK(needsMainSide(FmTone{true, {}}));
    CHECK(needsMainSide(FmTransmitFrequency{0}));
    CHECK(needsMainSide(DmrReceive{433'450'000, 1, 1}));
    CHECK(needsMainSide(PttFor{500}));
    // Roaming moves the receiver to its own side itself.
    CHECK_FALSE(needsMainSide(RoamNow{}));
    CHECK_FALSE(needsMainSide(RoamUse{0}));
    // Neither volume, settings for the next transmission, nor a status:
    // it would cut what is heard on the other side.
    CHECK_FALSE(needsMainSide(FmStatus{}));
    CHECK_FALSE(needsMainSide(RoamStatus{}));
    CHECK_FALSE(needsMainSide(SpeakerVolume{7}));
    CHECK_FALSE(needsMainSide(FmPower{dmm::services::PowerLevel::High}));
    CHECK_FALSE(needsMainSide(BatterySave{1}));
    CHECK_FALSE(needsMainSide(RoamAutomatic{true}));
    CHECK_FALSE(needsMainSide(Restart{}));
    CHECK_FALSE(needsMainSide(Nudge{}));
    CHECK_FALSE(needsMainSide(DualWatchStatus{}));
}

TEST_CASE("switched off, the radio takes only a GPS supply switch-off")
{
    using namespace dmm::app::radio;
    using logic::takenWhileOff;
    CHECK(takenWhileOff(GpsPower{false}));
    CHECK_FALSE(takenWhileOff(GpsPower{true}));
    // Nothing that keys the transmitter, tunes or powers a chip up again.
    CHECK_FALSE(takenWhileOff(PttFor{500}));
    CHECK_FALSE(takenWhileOff(ChipCommand{ChipCommand::Chip::Fm, {}}));
    CHECK_FALSE(takenWhileOff(ChipCommand{ChipCommand::Chip::Baseband, {}}));
    CHECK_FALSE(takenWhileOff(ChipTone{1000, 100}));
    CHECK_FALSE(takenWhileOff(Restart{}));
    CHECK_FALSE(takenWhileOff(FmReceive{145'500'000, false}));
    CHECK_FALSE(takenWhileOff(DmrReceive{433'450'000, 1, 1}));
    CHECK_FALSE(takenWhileOff(FmSquelch{0}));
    CHECK_FALSE(takenWhileOff(RoamNow{}));
    CHECK_FALSE(takenWhileOff(Microphone{true}));
    CHECK_FALSE(takenWhileOff(SpeakerVolume{7}));
    CHECK_FALSE(takenWhileOff(Nudge{}));
}

TEST_CASE("the transmit permit: a free channel always takes PTT, a busy one as the permit says")
{
    using dmm::app::radio::logic::ChannelUse;
    using dmm::app::radio::logic::transmitPermitted;
    using dmm::services::TransmitPermit;
    using Match = ChannelUse::Match;
    const ChannelUse free{};
    const ChannelUse busySame{true, Match::Same};
    const ChannelUse busyOther{true, Match::Other};
    const ChannelUse busyUnknown{true, Match::Unknown};
    for (TransmitPermit p : {TransmitPermit::Always, TransmitPermit::ChannelFree, TransmitPermit::OtherColourCode,
             TransmitPermit::SameColourCode, TransmitPermit::MatchingTone}) {
        CHECK(transmitPermitted(p, free));
    }
    CHECK(transmitPermitted(TransmitPermit::Always, busyUnknown));
    CHECK_FALSE(transmitPermitted(TransmitPermit::ChannelFree, busySame));
    CHECK_FALSE(transmitPermitted(TransmitPermit::ChannelFree, busyOther));
    CHECK(transmitPermitted(TransmitPermit::OtherColourCode, busyOther));
    CHECK_FALSE(transmitPermitted(TransmitPermit::OtherColourCode, busySame));
    CHECK_FALSE(transmitPermitted(TransmitPermit::OtherColourCode, busyUnknown));
    CHECK(transmitPermitted(TransmitPermit::SameColourCode, busySame));
    CHECK_FALSE(transmitPermitted(TransmitPermit::SameColourCode, busyOther));
    CHECK_FALSE(transmitPermitted(TransmitPermit::SameColourCode, busyUnknown));
    CHECK(transmitPermitted(TransmitPermit::MatchingTone, busySame));
    CHECK_FALSE(transmitPermitted(TransmitPermit::MatchingTone, busyOther));
    CHECK_FALSE(transmitPermitted(TransmitPermit::MatchingTone, busyUnknown));
}

TEST_CASE("a repeater's inbound busy counts, except in the hang time after a call of ours to the same party")
{
    using dmm::services::dmr::CallType;
    using dmm::services::dmr::FullLc;
    using dmm::services::dmr::Target;
    const FullLc group = FullLc::voiceCall(Target{CallType::Group, 9}, 0);
    const FullLc otherGroup = FullLc::voiceCall(Target{CallType::Group, 8}, 0);
    const FullLc radio = FullLc::voiceCall(Target{CallType::Private, 9}, 0);
    dmm::app::radio::logic::InboundSlot slot;
    CHECK_FALSE(slot.inUse(group));
    slot.report(true);
    CHECK(slot.inUse(group));
    // Our call ends: the repeater keeps the slot busy for its party.
    CHECK_FALSE(slot.ours());
    slot.ourCallEnded(group);
    CHECK(slot.ours());
    CHECK_FALSE(slot.inUse(group));
    slot.report(true);
    CHECK_FALSE(slot.inUse(group));
    CHECK(slot.inUse(otherGroup));
    CHECK(slot.inUse(radio));
    // Another transmission in that hang time takes the slot.
    slot.otherCallHeard();
    CHECK_FALSE(slot.ours());
    CHECK(slot.inUse(group));
    // The hang time ends with the slot reported free; busy again is
    // someone else.
    slot.ourCallEnded(group);
    slot.report(false);
    CHECK_FALSE(slot.inUse(group));
    slot.report(true);
    CHECK(slot.inUse(group));
    slot.ourCallEnded(group);
    slot.reset();
    CHECK_FALSE(slot.inUse(group));
    slot.report(true);
    CHECK(slot.inUse(group));
    // Tuned elsewhere and back, the busy slot is not known, and the hang
    // time still ours once reported busy again.
    slot.ourCallEnded(group);
    slot.retuned();
    CHECK_FALSE(slot.inUse(otherGroup));
    slot.report(true);
    CHECK_FALSE(slot.inUse(group));
    CHECK(slot.inUse(otherGroup));
    // Away long enough to miss another station's over, it is not ours.
    slot.ourCallEnded(group);
    slot.retuned(true);
    slot.report(true);
    CHECK(slot.inUse(group));
}

TEST_CASE("a reply goes to the group called, or to the radio that called")
{
    using dmm::app::radio::logic::InboundSlot;
    using dmm::app::radio::logic::replyTo;
    using dmm::services::dmr::CallType;
    using dmm::services::dmr::FullLc;
    using dmm::services::dmr::Target;
    InboundSlot slot;
    slot.report(true);
    slot.ourCallEnded(replyTo(FullLc::voiceCall(Target{CallType::Private, 7}, 5)));
    CHECK_FALSE(slot.inUse(FullLc::voiceCall(Target{CallType::Private, 5}, 0)));
    CHECK(slot.inUse(FullLc::voiceCall(Target{CallType::Private, 7}, 0)));
    CHECK(slot.inUse(FullLc::voiceCall(Target{CallType::Group, 5}, 0)));
    slot.ourCallEnded(replyTo(FullLc::voiceCall(Target{CallType::Group, 9}, 5)));
    CHECK_FALSE(slot.inUse(FullLc::voiceCall(Target{CallType::Group, 9}, 0)));
    CHECK(slot.inUse(FullLc::voiceCall(Target{CallType::Private, 5}, 0)));
    // An all-call is answered as one.
    slot.ourCallEnded(replyTo(FullLc::voiceCall(Target{CallType::All, 0}, 5)));
    CHECK_FALSE(slot.inUse(FullLc::voiceCall(Target{CallType::All, 0}, 0)));
}

TEST_CASE("dual watch stays on a side for what may be for this radio, and moves on from what is not")
{
    using dmm::app::radio::logic::SideHeard;
    using dmm::app::radio::logic::watchStay;
    auto stay = [](const SideHeard &s) {
        const char *why = watchStay(s);
        return std::string(why != nullptr ? why : "");
    };
    SideHeard fm;
    CHECK(stay(fm).empty());
    fm.rising = true;
    CHECK(stay(fm) == "squelch");
    fm.carrierHolds = true;
    CHECK(stay(fm) == "carrier");
    // FM knows nothing of DMR: these say nothing there.
    fm.notForUs = true;
    fm.traffic = true;
    CHECK(stay(fm) == "carrier");
    fm.speaker = true;
    CHECK(stay(fm) == "speaker");

    SideHeard dmr;
    dmr.digital = true;
    // A call not read yet, while it can still be read.
    dmr.traffic = true;
    CHECK(stay(dmr) == "DMR traffic");
    dmr.notForUs = true;
    CHECK(stay(dmr).empty());
    dmr.notForUs = false;
    dmr.traffic = false;
    CHECK(stay(dmr).empty());
    // A new carrier holds for its window, unless what it carries is not
    // for this radio.
    dmr.carrierHolds = true;
    CHECK(stay(dmr) == "carrier");
    dmr.notForUs = true;
    CHECK(stay(dmr).empty());
    dmr.rising = true;
    CHECK(stay(dmr) == "squelch");
    // A call for this radio always holds.
    dmr.call = true;
    CHECK(stay(dmr) == "call");
    // Roaming's reading of the repeater in use, also of a call for others.
    SideHeard reading;
    reading.digital = true;
    reading.notForUs = true;
    reading.roamReading = true;
    CHECK(stay(reading) == "roaming reading");
    // Roaming's noise reading, on a channel with nothing heard.
    SideHeard noise;
    noise.digital = true;
    noise.roamNoise = true;
    CHECK(stay(noise) == "roaming noise reading");
    // The hang time after a call of ours, before the reply.
    SideHeard reply;
    reply.digital = true;
    reply.replyTime = true;
    CHECK(stay(reply) == "reply time");
    // The tail of an FM repeater after an over.
    reply.digital = false;
    CHECK(stay(reply) == "reply time");
}

TEST_CASE("a repeater's bursts count for the channel's slot only, once the slot timing is verified")
{
    using dmm::app::radio::logic::BurstSlot;
    using dmm::app::radio::logic::burstSlot;
    using dmm::app::radio::logic::verifiedSlot;
    // Direct: a burst has no slot of its own.
    CHECK(burstSlot(false, false, 2, 1) == BurstSlot::Channel);
    CHECK(burstSlot(false, true, 2, 1) == BurstSlot::Channel);
    // Through a repeater, by the verified numbering.
    CHECK(burstSlot(true, true, 1, 1) == BurstSlot::Channel);
    CHECK(burstSlot(true, true, 2, 1) == BurstSlot::Other);
    CHECK(burstSlot(true, true, 2, 2) == BurstSlot::Channel);
    CHECK(burstSlot(true, true, 1, 2) == BurstSlot::Other);
    // Before it is verified, the numbers may be the wrong way round.
    CHECK(burstSlot(true, false, 1, 1) == BurstSlot::Pending);
    CHECK(burstSlot(true, false, 2, 1) == BurstSlot::Pending);
    // A burst with no slot number is the channel's, as before.
    CHECK(burstSlot(true, true, 0, 1) == BurstSlot::Channel);
    // The verified timing tells whether the numbers until then were the
    // other way round.
    CHECK(verifiedSlot(1, false) == 1);
    CHECK(verifiedSlot(2, false) == 2);
    CHECK(verifiedSlot(1, true) == 2);
    CHECK(verifiedSlot(2, true) == 1);
}

TEST_CASE("a DMR call not read yet keeps the side while its embedded link control can still come")
{
    using dmm::app::radio::logic::callReadable;
    using dmm::app::radio::logic::CallReading;
    constexpr std::uint32_t VerifyMs = 720;
    constexpr std::uint32_t ReadMs = 820;
    CallReading r;
    r.repeater = true;
    // Nothing seen: nothing to read.
    CHECK_FALSE(callReadable(r, VerifyMs, ReadMs));
    // Through a repeater, while the timing may still be verified.
    r.seen = true;
    r.lookMs = VerifyMs - 1;
    CHECK(callReadable(r, VerifyMs, ReadMs));
    r.lookMs = VerifyMs;
    CHECK_FALSE(callReadable(r, VerifyMs, ReadMs));
    // Verified: from then on, however long the look has been.
    r.verified = true;
    r.lookMs = 5000;
    r.timingMs = ReadMs - 1;
    CHECK(callReadable(r, VerifyMs, ReadMs));
    r.timingMs = ReadMs;
    CHECK_FALSE(callReadable(r, VerifyMs, ReadMs));
    // Direct, from the timing seen.
    CallReading direct;
    direct.seen = true;
    direct.lookMs = 5000;
    direct.timingMs = ReadMs - 1;
    CHECK(callReadable(direct, VerifyMs, ReadMs));
    direct.timingMs = ReadMs;
    CHECK_FALSE(callReadable(direct, VerifyMs, ReadMs));
}

TEST_CASE("link control within a received call: a caller keeps its target within an over")
{
    using dmm::app::radio::logic::CallLink;
    using dmm::app::radio::logic::callLink;
    constexpr std::uint32_t Caller = 1234567;
    constexpr std::uint32_t Group = 91;
    // One bit of the target wrong.
    constexpr std::uint32_t Misread = Group | 0x200000;
    // The call in progress, in voice or a header.
    CHECK(callLink(Caller, Group, Caller, Group, true, true) == CallLink::Same);
    CHECK(callLink(Caller, Group, Caller, Group, false, true) == CallLink::Same);
    // Its caller with a target not for this radio, in voice: misread.
    CHECK(callLink(Caller, Group, Caller, Misread, true, false) == CallLink::Misread);
    // The same in a header: a new over.
    CHECK(callLink(Caller, Group, Caller, Misread, false, false) == CallLink::NewCall);
    // Its caller with another target for this radio: a new over.
    CHECK(callLink(Caller, Group, Caller, 244, true, true) == CallLink::NewCall);
    // Another caller, for this radio or not: a new over.
    CHECK(callLink(Caller, Group, 7654321, Group, true, true) == CallLink::NewCall);
    CHECK(callLink(Caller, Group, 7654321, Misread, true, false) == CallLink::NewCall);
}

TEST_CASE("a search under dual watch looks at the other side after two checks, or after a long one")
{
    using dmm::app::radio::logic::lookAfterCheck;
    CHECK_FALSE(lookAfterCheck(1, false));
    CHECK(lookAfterCheck(2, false));
    // A check that heard a carrier listened on for slot timing.
    CHECK(lookAfterCheck(1, true));
}
