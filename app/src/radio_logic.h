// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Tommi Tauriainen

#pragma once

// Decisions of the radio task that need no hardware, apart so that host
// tests reach them.

#include "radio.h"

#include "dmm/lib/variant.h"
#include "dmm/os/os.h"

#include <atomic>
#include <cstdint>

namespace dmm::app::radio::logic {

/// The PTT key as the radio task follows it. The UI task sets the key's
/// latest state; the radio task acts on that state when it looks, never on
/// each press and release, so nothing is replayed and a release cannot be
/// lost.
class PttKey
{
public:
    enum class Action : std::uint8_t
    {
        None,
        Start, // a press not acted on yet, the key still down
        Stop,  // the key is up: no transmission by it goes on
    };

    /// UI task.
    void press()
    {
        // Down before the count: a press the radio task sees counted is
        // down unless already released.
        m_down.store(true);
        m_presses.fetch_add(1);
    }
    void release() { m_down.store(false); }

    /// Radio task: what to do now. A press already released when the task
    /// looks is skipped.
    Action next()
    {
        const std::uint32_t presses = m_presses.load();
        const bool down = m_down.load();
        if (presses != m_taken) {
            m_taken = presses;
            m_held = down;
            return down ? Action::Start : Action::Stop;
        }
        if (m_held && !down) {
            m_held = false;
            return Action::Stop;
        }
        return Action::None;
    }

    /// Radio task: the press last acted on is over (released, or released
    /// and pressed again): a call it asked for must not go on the air.
    bool released() const { return m_held && (!m_down.load() || m_presses.load() != m_taken); }

    /// Radio task: next() has something to do.
    bool changed() const { return m_presses.load() != m_taken || (m_held && !m_down.load()); }

private:
    std::atomic<bool> m_down{false};
    std::atomic<std::uint32_t> m_presses{0};
    // The radio task's own.
    std::uint32_t m_taken = 0;
    bool m_held = false;
};

/// The latest value one task sets for another: a newer one replaces one
/// not taken yet.
template <class T>
class Latest
{
public:
    void set(const T &value)
    {
        m_lock.lock();
        m_value = value;
        m_waiting.store(true);
        m_lock.unlock();
    }

    /// Sets @p value; when one is still waiting, @p combine(waiting, value)
    /// sets the waiting one to @p value instead, keeping what it must keep.
    template <typename Combine>
    void set(const T &value, Combine combine)
    {
        m_lock.lock();
        if (m_waiting.load()) {
            combine(m_value, value);
        } else {
            m_value = value;
        }
        m_waiting.store(true);
        m_lock.unlock();
    }

    /// The value set since the last take, if any.
    bool take(T &out)
    {
        if (!m_waiting.load()) {
            return false;
        }
        m_lock.lock();
        out = m_value;
        m_waiting.store(false);
        m_lock.unlock();
        return true;
    }

    bool waiting() const { return m_waiting.load(); }

    /// Whether a value is waiting and @p test(value) holds for it; nothing
    /// is taken.
    template <typename Test>
    bool waitingAnd(Test test)
    {
        if (!m_waiting.load()) {
            return false;
        }
        m_lock.lock();
        const bool yes = m_waiting.load() && test(m_value);
        m_lock.unlock();
        return yes;
    }

private:
    os::Mutex m_lock;
    T m_value{};
    std::atomic<bool> m_waiting{false};
};

/// Whether the radio, switched off, still takes @p message: only one that
/// switches the GPS receiver's supply off. Nothing else may power a part
/// up or reach the air again.
inline bool takenWhileOff(const Message &message)
{
    const auto *gps = std::get_if<GpsPower>(&message);
    return gps != nullptr && !gps->on;
}

/// Whether @p message ends a transmission in progress before it is
/// handled. Every message type is listed, so a new one does not build until
/// it is placed here.
inline bool endsTransmission(const Message &message)
{
    return lib::visit(
        lib::Overload{
            // Retune, restart or idle the radio, or search: the
            // transmission cannot go on through them.
            [](const Restart &) { return true; },
            [](const FmReceive &) { return true; },
            [](const FmIdle &) { return true; },
            [](const FmSquelch &) { return true; },
            [](const FmTone &t) { return !t.transmit; }, // a receive tone retunes the receiver
            [](const DmrReceive &) { return true; },
            [](const RoamNow &) { return true; },
            [](const RoamUse &) { return true; },
            [](const RoamingSetup &) { return true; },
            // Console tests that drive the chips or PTT themselves.
            [](const PttFor &) { return true; },
            [](const ChipTone &) { return true; },
            [](const ChipCommand &) { return true; },
            // Rewrites the transmit voice shaping, which is not changed
            // in the middle of an over.
            [](const VoiceEnhancement &) { return true; },
            // Applied with the transmission going on: the speaker volume
            // (the speaker stays off), the GPS receiver's supply, the
            // microphone, settings for the next transmission, battery
            // save and roaming switches, and status requests.
            [](const SpeakerVolume &) { return false; },
            [](const GpsPower &) { return false; },
            [](const Microphone &) { return false; },
            [](const FmMicrophoneLevel &) { return false; },
            [](const FmTransmitFrequency &) { return false; },
            [](const FmPower &) { return false; },
            [](const FmTimeout &) { return false; },
            [](const FmTransmitAudio &) { return false; },
            [](const DmrTarget &) { return false; },
            [](const DmrOwnId &) { return false; },
            [](const BatterySave &) { return false; },
            [](const RoamAutomatic &) { return false; },
            [](const RoamForget &) { return false; },
            [](const Nudge &) { return false; },
            [](const Info &) { return false; },
            [](const FmStatus &) { return false; },
            [](const RoamStatus &) { return false; },
            [](const BatterySaveStatus &) { return false; },
            [](const DualWatchStatus &) { return false; },
        },
        message);
}

/// What dual watch hears on the side the receiver is on now.
struct SideHeard
{
    bool digital = false;
    /// The speaker is open.
    bool speaker = false;
    /// A DMR call for this radio goes on.
    bool call = false;
    /// A carrier's window runs: one heard anew there, which may be for
    /// this radio.
    bool carrierHolds = false;
    /// DMR slot timing under a carrier, with a call on the channel's slot
    /// not read yet that can still be read: see callReadable().
    bool traffic = false;
    /// The DMR heard is not for this radio: a call for others, now or
    /// earlier under the same carrier; the repeater's idle fill or a
    /// call's end on the channel's slot; or another colour code.
    bool notForUs = false;
    /// A squelch or tone gate, or a direct burst, counting up to open.
    bool rising = false;
    /// Roaming's reading of the repeater in use has just begun: it needs
    /// the bursts of a while for a level.
    bool roamReading = false;
    /// Roaming's noise reading of the channel is due, once a carrier on
    /// the air would have been reported.
    bool roamNoise = false;
    /// The conversation goes on between overs: on DMR the repeater's hang
    /// time after a call of ours, where only a reply's start tells whom it
    /// is for; on FM the repeater's tail after an over.
    bool replyTime = false;
};

/// What keeps dual watch's receiver on its side now, for the status; nullptr
/// for nothing, and it may move on.
inline const char *watchStay(const SideHeard &s)
{
    const bool notForUs = s.digital && s.notForUs;
    if (s.speaker) {
        return "speaker";
    }
    if (s.digital && s.call) {
        return "call";
    }
    if (s.replyTime) {
        return "reply time";
    }
    if (s.carrierHolds && !notForUs) {
        return "carrier";
    }
    if (s.digital && s.traffic && !notForUs) {
        return "DMR traffic";
    }
    if (s.digital && s.roamReading) {
        return "roaming reading";
    }
    if (s.digital && s.roamNoise) {
        return "roaming noise reading";
    }
    if (s.rising) {
        return "squelch";
    }
    return nullptr;
}

/// Where a received DMR burst belongs. A repeater's output carries both
/// slots, and the receiver reports the bursts of both, numbered by the
/// slot timing; until that is verified the numbers may still be the wrong
/// way round. On a direct channel a burst has no slot of its own.
enum class BurstSlot : std::uint8_t
{
    Channel, // the channel's slot, or a direct channel's
    Other,   // the repeater's other slot: nothing of the channel's
    Pending, // known once the slot timing is verified
};

/// Where a burst numbered @p slot belongs on a channel on @p channelSlot,
/// through a repeater or not, with its slot timing @p verified or not yet.
inline BurstSlot burstSlot(bool repeater, bool verified, std::uint8_t slot, std::uint8_t channelSlot)
{
    if (!repeater || (slot != 1 && slot != 2)) {
        return BurstSlot::Channel;
    }
    if (!verified) {
        return BurstSlot::Pending;
    }
    return slot == (channelSlot == 2 ? 2 : 1) ? BurstSlot::Channel : BurstSlot::Other;
}

/// The slot of a burst numbered @p slot before a repeater's slot timing
/// was verified, by the verified numbering: @p inverted when the numbers
/// until then were the other way round.
inline std::uint8_t verifiedSlot(std::uint8_t slot, bool inverted)
{
    return inverted && (slot == 1 || slot == 2) ? static_cast<std::uint8_t>(3 - slot) : slot;
}

/// What link control read while a DMR call is received says of that call.
enum class CallLink : std::uint8_t
{
    Same,    // the call in progress
    Misread, // the call's caller with a target not for this radio: the call goes on
    NewCall, // another over: the call in progress ends
};

/// Link control from @p source to @p destination, @p embedded in voice or
/// not (a header), for this radio or not (@p forUs), read while the call
/// from @p callSource to @p callDestination is received. A caller does not
/// change its target within an over, so link control embedded in its voice
/// naming another target, not for this radio, is a misread one (seen on
/// the air, one bit of the target wrong for a superframe or more), and the
/// call goes on. A header, another caller, or a target for this radio is a
/// new over.
inline CallLink callLink(std::uint32_t callSource, std::uint32_t callDestination, std::uint32_t source,
    std::uint32_t destination, bool embedded, bool forUs)
{
    if (source == callSource && destination == callDestination) {
        return CallLink::Same;
    }
    return embedded && source == callSource && !forUs ? CallLink::Misread : CallLink::NewCall;
}

/// Where the reading of a DMR call not read yet stands on a side.
struct CallReading
{
    bool repeater = false;
    /// Slot timing seen, verified or not.
    bool seen = false;
    /// The slot timing verified.
    bool verified = false;
    /// Since the receiver came to the side.
    std::uint32_t lookMs = 0;
    /// Since the slot timing was verified, or seen on a direct channel.
    std::uint32_t timingMs = 0;
};

/// Whether a call not read yet can still be read: a call joined after its
/// start is read from the link control embedded in its voice, which takes
/// up to @p readMs from the slot timing; through a repeater only from its
/// verified timing, when a burst's slot is known, which takes up to
/// @p verifyMs from the receiver's coming.
inline bool callReadable(const CallReading &r, std::uint32_t verifyMs, std::uint32_t readMs)
{
    if (r.verified || (r.seen && !r.repeater)) {
        return r.timingMs < readMs;
    }
    return r.seen && r.lookMs < verifyMs;
}

/// Checks of other repeaters a search makes in a row while dual watch
/// shares the receiver, before the other watched side gets a look: each
/// check leaves that side unwatched for a tenth of a second or more.
constexpr int ChecksBetweenLooks = 2;

/// Whether a search pass breaks off for a look at the other watched side
/// after a check: @p checks made in a row since the last look, the last of
/// which @p listenedOn for slot timing after a carrier, which made it long.
inline bool lookAfterCheck(int checks, bool listenedOn)
{
    return listenedOn || checks >= ChecksBetweenLooks;
}

/// Whether @p message needs the receiver on the main side, where the
/// channel in use is set up, before it is handled; with dual watch it may
/// be on the other side. Every message type is listed, as above.
inline bool needsMainSide(const Message &message)
{
    return lib::visit(
        lib::Overload{
            // Change the main side's receive set-up, or transmit, which
            // works through the main side's channel.
            [](const FmReceive &) { return true; },
            [](const FmIdle &) { return true; },
            [](const FmSquelch &) { return true; },
            [](const FmTone &) { return true; },
            [](const FmTransmitFrequency &) { return true; },
            [](const DmrReceive &) { return true; },
            [](const PttFor &) { return true; },
            // A search, or a repeater asked for, goes to the side roaming
            // works for, which may be the other side.
            [](const RoamNow &) { return false; },
            [](const RoamUse &) { return false; },
            // A restart sets up again the side tuned to; statuses only
            // read, and the chips' own commands, settings for the next
            // transmission and the rest do not concern the side.
            [](const FmStatus &) { return false; },
            [](const RoamStatus &) { return false; },
            [](const Restart &) { return false; },
            [](const ChipTone &) { return false; },
            [](const ChipCommand &) { return false; },
            [](const VoiceEnhancement &) { return false; },
            [](const SpeakerVolume &) { return false; },
            [](const GpsPower &) { return false; },
            [](const Microphone &) { return false; },
            [](const FmMicrophoneLevel &) { return false; },
            [](const FmPower &) { return false; },
            [](const FmTimeout &) { return false; },
            [](const FmTransmitAudio &) { return false; },
            [](const DmrTarget &) { return false; },
            [](const DmrOwnId &) { return false; },
            [](const BatterySave &) { return false; },
            [](const RoamAutomatic &) { return false; },
            [](const RoamingSetup &) { return false; },
            [](const RoamForget &) { return false; },
            [](const Nudge &) { return false; },
            [](const Info &) { return false; },
            [](const BatterySaveStatus &) { return false; },
            [](const DualWatchStatus &) { return false; },
        },
        message);
}

/// What is heard on the channel when PTT asks to transmit.
struct ChannelUse
{
    enum class Match : std::uint8_t
    {
        Unknown,
        Same,  // DMR: the channel's colour code; FM: the receive tone
        Other, // DMR: another colour code; FM: a carrier without the tone
    };
    bool inUse = false; // DMR: a call or the inbound channel busy; FM: a carrier
    Match match = Match::Unknown;
};

/// Whether the channel's transmit permit lets PTT transmit now.
inline bool transmitPermitted(services::TransmitPermit permit, const ChannelUse &use)
{
    using services::TransmitPermit;
    if (!use.inUse) {
        return true;
    }
    switch (permit) {
    case TransmitPermit::Always:
        return true;
    case TransmitPermit::ChannelFree:
        return false;
    case TransmitPermit::OtherColourCode:
        return use.match == ChannelUse::Match::Other;
    case TransmitPermit::SameColourCode:
    case TransmitPermit::MatchingTone:
        return use.match == ChannelUse::Match::Same;
    }
    return false;
}

/// A reply to the call @p lc heard: to its group, or to the radio that
/// called.
inline services::dmr::FullLc replyTo(const services::dmr::FullLc &lc)
{
    using services::dmr::CallType;
    using services::dmr::Target;
    return services::dmr::FullLc::voiceCall(
        lc.privateCall() ? Target{CallType::Private, lc.source} : Target{CallType::Group, lc.destination}, 0);
}

/// A repeater's inbound channel on the channel's slot, as its timing
/// reports show it. The repeater also reports it busy through the hang
/// time after a call, where it keeps the slot for that call's replies: in
/// the hang time after a call of ours (sent, or heard for us) a busy report
/// is that conversation, not another call, for a call to the same party.
class InboundSlot
{
public:
    void report(bool busy)
    {
        m_busy = busy;
        if (!busy) {
            m_ours = false;
        }
    }
    /// A call of ours ended; a reply goes to @p party (a group, or the
    /// radio that called).
    void ourCallEnded(const services::dmr::FullLc &party)
    {
        m_ours = true;
        m_party = party;
    }
    /// Another transmission is heard on the slot: the hang time is over.
    void otherCallHeard() { m_ours = false; }
    /// The hang time after a call of ours may still run.
    bool ours() const { return m_ours; }
    /// The receiver was tuned elsewhere and back: whether the slot is busy
    /// is not known until reported again. A call of ours that just ended
    /// stays ours unless the receiver was away long enough to miss another
    /// station's over (@p awayLong).
    void retuned(bool awayLong = false)
    {
        m_busy = false;
        if (awayLong) {
            m_ours = false;
        }
    }
    void reset()
    {
        m_busy = false;
        m_ours = false;
    }
    /// Busy with something other than our own conversation with the party
    /// of @p call.
    bool inUse(const services::dmr::FullLc &call) const
    {
        const bool sameParty =
            call.privateCall() == m_party.privateCall() && call.destination == m_party.destination;
        return m_busy && !(m_ours && sameParty);
    }

private:
    bool m_busy = false;
    bool m_ours = false;
    services::dmr::FullLc m_party;
};

} // namespace dmm::app::radio::logic
