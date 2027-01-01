// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Tommi Tauriainen

#pragma once

#include "dmm/app/app.h"
#include "dmm/lib/fn_ref.h"
#include "dmm/lib/format.h"
#include "dmm/os/os.h"
#include "dmm/services/codeplug.h"
#include "dmm/services/fm_transceiver.h"
#include "dmm/services/roaming.h"
#include "dmm/services/volume_range.h"

#include <cstdint>
#include <span>
#include <variant>

namespace dmm::app::radio {

/// Logs the baseband state.
struct Info
{
};
/// Powers the baseband off and starts it again.
struct Restart
{
};
/// A tone from the baseband itself, through the codec (console test).
struct ChipTone
{
    std::uint16_t hz;
    std::uint16_t ms;
};
/// Receive-audio level in the codec: 0 (muted)..15 within a range.
struct SpeakerVolume
{
    std::uint8_t step;
    services::VolumeRange range = services::VolumeRange::AllRound;
};
/// One of a chip's own console commands (console test).
struct ChipCommand
{
    enum class Chip : std::uint8_t
    {
        Fm,
        Baseband,
    };
    Chip chip;
    lib::StaticString<64> text;
};
/// Microphone on (unmuted) or muted.
struct Microphone
{
    bool on;
};
/// Microphone gain in dB (services::microphone_gain) on DMR and on FM
/// channels, from the next transmission. Logs both.
struct MicrophoneGain
{
    std::int8_t dmrDb;
    std::int8_t fmDb;
};
/// Receive FM at @c receiveHz; the squelch opens the speaker.
struct FmReceive
{
    std::uint32_t receiveHz;
    bool wide;
};
/// Stops FM receive.
struct FmIdle
{
};
/// Squelch level: 0 = always open, 1..5 = tighter and tighter.
struct FmSquelch
{
    std::uint8_t level;
};
/// Battery save: 0 = off; 1 or 2 = while the radio is idle, the receiver
/// looks for a signal once every 360 or 180 ms and sleeps in between, on
/// FM and DMR alike.
struct BatterySave
{
    std::uint8_t mode;
};
/// The transmitted voice shaped by the radio's equalizer (on) or flat.
struct VoiceEnhancement
{
    bool on;
};
/// Logs battery save's state and what keeps the radio awake.
struct BatterySaveStatus
{
};
/// Logs dual watch's state: the sides, where the receiver is and why.
struct DualWatchStatus
{
};
/// Logs the FM receiver's state and signal strength.
struct FmStatus
{
};
/// The PTT key or the channel in use changed (setPtt(), useChannel()):
/// makes the radio task look at once.
struct Nudge
{
};
/// PTT down for @c ms, then up again, from the radio task itself; for
/// console tests that must end even when the link drops while transmitting.
struct PttFor
{
    std::uint16_t ms;
};
/// Transmit frequency for the FM channel; 0 = the receive frequency.
struct FmTransmitFrequency
{
    std::uint32_t hz;
};
/// The tone sent with FM transmit, or listened for on receive (the
/// speaker then opens only for it).
struct FmTone
{
    bool transmit;
    services::Tone tone;
};
/// FM transmit power level.
struct FmPower
{
    services::PowerLevel level;
};
/// Longest FM transmission, in seconds; 0 = no limit.
struct FmTimeout
{
    std::uint16_t seconds;
};
/// Which microphone routes feed the transmitter (console test): both, only
/// through the baseband, or only straight to the transceiver.
struct FmTransmitAudio
{
    enum class Route : std::uint8_t
    {
        Both,
        Baseband,
        Direct,
    };
    Route route;
};
/// Receive DMR at @c receiveHz on colour code @c colourCode, slot 1 or 2
/// through a repeater, or both slots direct (@c slot 0).
struct DmrReceive
{
    std::uint32_t receiveHz;
    std::uint8_t colourCode;
    std::uint8_t slot;
};
/// DMR transmit for the session: whom to call (id 0 = the channel's own
/// contact) and the radio's own ID (0 = the channel's).
struct DmrTarget
{
    services::dmr::Target target;
};
struct DmrOwnId
{
    std::uint32_t id;
};
/// Works on @c channel from now on: receive, and transmit on PTT, with its
/// frequencies, width, tone and power. @c squelch is 0..5. This is the
/// main side; with dual watch the receiver also watches @c watch, the
/// other side, at @c watchSquelch, and never transmits there.
struct UseChannel
{
    services::Channel channel;
    std::uint8_t squelch;
    /// The user chose the channel; false when only its settings changed.
    bool chosen = true;
    /// The dual watch's other side became the main side: a roaming channel
    /// there goes on through the repeater in use.
    bool swapped = false;
    bool dualWatch = false;
    services::Channel watch = {};
    std::uint8_t watchSquelch = 0;
};
/// Looks for the best repeater of the roaming zone now.
struct RoamNow
{
};
/// When roaming looks for a better repeater by itself.
struct RoamingSetup
{
    services::RoamingSettings settings;
};
/// Logs the roaming state.
struct RoamStatus
{
};
/// Debug feature: takes zone position @p position as the repeater in use,
/// as a channel on its frequencies would.
struct RoamUse
{
    std::uint8_t position;
};
/// Debug feature: forgets every repeater heard, so that a search follows
/// the roaming zone's order.
struct RoamForget
{
};
/// Auto roaming on or off: whether the radio listens to the other repeaters
/// and moves to a better one by itself.
struct RoamAutomatic
{
    bool on;
};

/// Switches the GPS receiver's supply, which runs through the FM
/// transceiver's pins, and reports it back to the gps task.
struct GpsPower
{
    bool on;
};

using Message = std::variant<Info, Restart, ChipTone, SpeakerVolume, ChipCommand, Microphone, MicrophoneGain, FmReceive, FmIdle, FmSquelch, FmStatus, Nudge, PttFor, FmTransmitFrequency, FmTone, FmPower, FmTimeout, FmTransmitAudio, DmrReceive, DmrTarget, DmrOwnId, RoamNow, RoamingSetup, RoamStatus, RoamUse, RoamForget, RoamAutomatic, BatterySave, BatterySaveStatus, DualWatchStatus, VoiceEnhancement, GpsPower>;

/// Starts the radio task, which owns @p fm and @p baseband (nullptr on a
/// board without one) and brings them up.
void start(board::Fm &fm, board::Baseband *baseband);

/// Queues a message for the radio task; false when the queue is full or
/// the task has not started.
bool post(const Message &message);

/// The PTT key went down (transmit) or up (back to receive). The radio task
/// follows the key's latest state: a press released before it acts never
/// transmits, and a release is never lost. Any task may call it.
void setPtt(bool down);

/// The channel to work on. The radio task takes the latest one set: a
/// newer channel replaces one it has not taken yet, but a channel the user
/// chose stays chosen through settings changes posted over it. Any task may
/// call it.
void useChannel(const UseChannel &use);

/// Switches the radio off until it restarts: ends any transmission, a
/// DMR call with its terminator, stops receiving, puts the chips into
/// their lowest-power state, and from then on ignores PTT, channels and
/// every message but one switching the GPS receiver's supply off. The
/// radio task acts on its next turn; a call being set up never reaches
/// the air. Any task may call it.
void switchOff();

/// What the radio is doing on the air, for the status LEDs.
enum class Activity : std::uint8_t
{
    Idle,
    FmReceive,  // the speaker is open on an FM signal
    DmrReceive, // DMR is heard: a call, or any transmission whose slot timing is found
    Transmit,   // on the air, FM or DMR, a repeater wake-up included
};
/// Any task may ask.
Activity activity();
/// A carrier is heard on the channel's own frequency (the repeater in use's,
/// on a roaming channel): the receiver's squelch decision, steadied. Any
/// task may ask.
bool carrier();
/// The speaker is open on a call or a signal. Any task may ask.
bool speakerOn();
/// Logs each minute the lowest, middle and highest level read on a DMR
/// channel's own frequency. Off from start; any task may switch it.
void setLevelLog(bool on);
/// Logs each dual watch look as it ends: the side, how long, what kept the
/// receiver there and what it heard. Off from start; any task may switch
/// it.
void setWatchLog(bool on);

/// True once the radio's chips are up and it takes commands that reach the
/// air; false while they start or restart. Any task may ask.
bool ready();

/// The talkgroups heard besides the channel's own contact (the channel's
/// receive group list), of the main side or the dual watch's other side
/// (@p otherSide); set before posting the channel.
void setReceiveGroups(std::span<const std::uint32_t> ids, bool otherSide = false);

/// The roaming zone's repeaters, which @p fill writes and counts; set before
/// posting a roaming channel.
void setRoamingSites(lib::FnRef<std::size_t(std::span<services::RoamingSite>)> fill);

/// What roaming knows, for the roaming status screen.
struct RoamingView
{
    bool roaming = false; // a roaming channel is in use
    bool searching = false;
    int site = -1; // the repeater in use, -1 for none
    services::roaming::Health health = services::roaming::Health::NotHeard;
    std::uint8_t count = 0;
    // The repeater in use first, also when nothing was heard of it yet
    // (no level, no age), then the others.
    static constexpr std::size_t MaxEntries = services::roaming::HeardList::Capacity + 1;
    services::roaming::HeardList::Entry entries[MaxEntries];
    std::uint32_t receiveHz[MaxEntries] = {};
    // Listening to the other repeaters: a burst now, the next one in
    // burstInMs, or none planned.
    services::roaming::Listening::Bursts bursts = services::roaming::Listening::Bursts::None;
    std::uint32_t burstInMs = 0;
};
void roamingView(RoamingView &out);

/// The level of the signal last heard, for the screens: read while a
/// signal is there, never from the noise between signals.
struct SignalLevel
{
    bool known = false;
    int dbm = 0;
    os::Ticks atMs = 0;
};
SignalLevel signalLevel();

} // namespace dmm::app::radio
