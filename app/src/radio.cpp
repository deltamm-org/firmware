// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Tommi Tauriainen

#include "radio.h"

#include "audio.h"
#include "channel_use.h"
#include "gps.h"
#include "radio_internal.h"
#include "radio_logic.h"
#include "received_call.h"
#include "roaming.h"
#include "system.h"
#include "ui.h"

#include "dmm/lib/format.h"
#include "dmm/lib/variant.h"
#include "dmm/os/os.h"
#include "dmm/services/battery_saver.h"
#include "dmm/services/dual_watch.h"
#include "dmm/services/log.h"
#include "dmm/services/microphone_gain.h"
#include "dmm/services/power.h"
#include "dmm/services/roaming.h"
#include "dmm/services/squelch_gate.h"

#include <algorithm>
#include <atomic>
#include <span>
#include <string_view>

namespace dmm::app::radio {

namespace internal {

namespace log = services::log;
namespace power = services::power;

board::Fm *fm = nullptr;
board::Baseband *baseband = nullptr;

// The board's baseband, if it has one.
template <class F>
void withBaseband(F &&f)
{
    app::withBaseband(baseband, f);
}
// Room for the deepest path, a transmit start waiting for the repeater
// down to a baseband packet, with an interrupt on top and a margin.
os::Task<1024> radioTask;
os::Queue<Message, 8> inbox;
// What the UI asks for, as its latest state: the PTT key and the channel.
logic::PttKey pttKey;
logic::Latest<UseChannel> channelAsked;
// A nudge waits in the inbox; one is enough.
std::atomic<bool> nudged{false};
// The radio is to switch off (switchOff()); it never switches on again.
std::atomic<bool> offAsked{false};
// The channel taken from channelAsked, kept off the task's stack.
UseChannel channelTaken;
// What the radio does on the air, kept for other tasks.
std::atomic<Activity> airActivity{Activity::Idle};
// A carrier on the channel's own frequency, for the green LED.
std::atomic<bool> carrierShown{false};
std::atomic<bool> speakerShown{false};
bool onAir = false;
// The chips are up: set after the start or a restart of the baseband.
std::atomic<bool> chipsReady{false};
// The last speaker volume asked for, applied again after every start.
int speakerVolume = -1;
services::VolumeRange volumeRange = services::VolumeRange::AllRound;

// Half of full scale: loud enough to hear, short of clipping.
constexpr int ChipTonePercent = 50;

// FM receive: the channel, the squelch level and the speaker gate. A
// channel with a receive tone opens the speaker on the tone alone, else
// on the carrier; squelch level 0 forces only the carrier open.
constexpr os::Ticks FmPollMs = 10;
// On a DMR channel the receiver's carrier is read this often, and as
// often as on FM while battery save looks for a signal.
constexpr os::Ticks DmrCarrierPollMs = 50;
constexpr os::Ticks IdleWaitMs = 1000;
constexpr int DefaultSquelchLevel = 3;
services::FmChannel fmChannel;
int squelchLevel = DefaultSquelchLevel;
services::SquelchGate carrierGate;
// Polls before a tone counts as heard, and as gone: DCS words come slowly
// and drop out briefly, so DCS waits longer before closing.
constexpr int ToneOpenPolls = 5;
constexpr int CtcssClosePolls = 15;
constexpr int DcsClosePolls = 90;
services::SquelchGate toneGate(ToneOpenPolls, CtcssClosePolls);
bool speakerOpen = false;

// DMR receive: the channel's settings, whether it works through a
// repeater, and the call being heard, held through a short gap in its
// bursts.
services::dmr::ChannelSettings dmrSettings;
bool dmrRepeater = false;
ReceivedCall call;
bool timingFound = false;
// DMR transmit for the session: a target and own ID override the
// channel's when set.
services::dmr::Target targetOverride;
std::uint32_t ownIdOverride = 0;
services::dmr::FullLc callLc;
// The receive group lists' talkgroups of the main side [0] and the dual
// watch's other side [1], set by the UI task.
os::Mutex groupsLock;
std::uint32_t receiveGroupIds[2][services::CodeplugSource::MaxReceiveGroups];
std::size_t receiveGroupCount[2] = {};
// The call being left muted because it is not for this radio.
bool callIgnored = false;
constexpr std::uint32_t AllCallId = 0xFFFFFF;
// The repeater's carrier is heard now.
bool carrierHeard = false;
// When the DMR reception last started.
os::Ticks digitalSince = 0;
// A received call's slot lost its sync: the baseband looks afresh once the
// events at hand are handled, not from within their handling.
bool listenAfreshDue = false;
bool timingSeen = false;
// The level of the signal last heard, read twice a second while one is
// there; signalAt is 0 until the first.
constexpr os::Ticks SignalEveryMs = 500;
os::Ticks lastSignalRead = 0;
std::atomic<int> signalDbm{0};
std::atomic<os::Ticks> signalAt{0};
bool idleLogged = false;
// The colour code of the last burst heard, for roaming's checks and the
// transmit permit.
std::uint8_t burstColourCode = NoColourCode;
// The repeater's inbound channel on the channel's slot; with dual watch,
// the other side's repeater has its own, for the hang time of a
// conversation there.
logic::InboundSlot inbound;
logic::InboundSlot otherInbound;
// With dual watch, an FM over ended with its carrier still on: the
// repeater's tail, in which the conversation may go on.
bool fmTail = false;
os::Ticks fmTailSince = 0;
// A carrier heard on past this after an over is taken for another over or
// a steady carrier, not a repeater's tail: an assumption, not measured.
constexpr os::Ticks FmTailMaxMs = 10'000;
services::BatterySaver saver;
// Battery save: the receiver stays awake this long after the speaker
// closes, so a reply is not missed.
constexpr os::Ticks SaveHoldMs = 2200;
// A carrier that does not open the speaker keeps the receiver awake this
// long in each look: on FM, for a tone detector to lock; on DMR, twice a
// voice superframe, for the slot timing to be found.
constexpr os::Ticks SaveFmCarrierMs = 2200;
constexpr os::Ticks SaveDmrCarrierMs = 720;
// Dual watch keeps the receiver this long on a DMR side's call not read
// yet, from its slot timing: a call joined after its start is read from
// the link control embedded in its voice, which came 0.10-0.46 s after a
// repeater's verified slot timing (measured), and one lost to a bit error
// takes another superframe.
constexpr os::Ticks LateEntryMs = 820;
// One for each dual watch side [0 main, 1 other], so that a carrier that
// goes on while the receiver looks at the other side is the same one when
// it comes back, not a new one that holds it again.
services::CarrierHold saveCarrier[2];
// A direct DMR signal is on the air in bursts, one in each 60 ms frame,
// too short for the squelch gate. On a direct channel the receiver's
// carrier read in two frames in a row counts as heard while it lasts; a
// single read only lets the look go on for a frame.
constexpr os::Ticks DmrFrameMs = 60;
constexpr os::Ticks DmrBurstRepeatMs = DmrFrameMs / 2;
bool dmrBurstSeen = false;
os::Ticks dmrBurstFrom = 0;
os::Ticks dmrBurstAt = 0;
// When the slot timing was first seen, and verified, in this reception.
os::Ticks timingSeenAt = 0;
os::Ticks timingVerifiedAt = 0;
// A call's bursts numbered by a repeater's slot timing before it was
// verified, by that number [0 slot 1, 1 slot 2]: the verified timing tells
// whether they are the channel's.
services::dmr::Event pendingBurst[2];
bool burstPending[2] = {};
// A repeater's slot timing verified only after this many reports without
// may have its slots the other way round (seen by others on this receiver:
// slots went wrong after hunts of 18 or more reports, never after 7 or
// fewer); then a burst's slot is not trusted for that reception, and every
// burst is taken as the channel's.
constexpr int LongSlotHunt = 12;
int slotHunt = 0;
bool slotsTrusted = true;
// The repeater's slot numbering was verified on this carrier. A lost sync
// keeps it: the numbering stays right with the carrier until the baseband
// looks for the channel's slot again, and no new verification comes
// before that.
bool slotsKnown = false;
// What kept the receiver awake at the last step, for the status.
const char *saveAwakeFor = nullptr;
// At most this many events from before a sleep are dropped at the wake.
constexpr int MaxStaleEvents = 32;
// When battery save last woke the receiver, or dual watch tuned it to a
// side. Levels read sooner than SaveSettleMs after it may not have
// settled, and a PTT on FM waits for a whole look from then.
os::Ticks settlingSince = 0;
constexpr os::Ticks SaveSettleMs = 40;
// A side's carrier is known once the receiver has settled there and the
// squelch gate has had its three polls to open.
constexpr os::Ticks CarrierKnownMs = SaveSettleMs + 3 * FmPollMs;
// The digital reception waits to listen again until the woken receiver
// has settled.
bool listenPending = false;

// Dual watch: the receiver watches the main side, where PTT transmits,
// and the other side in turn. The main side's channel is usedChannel
// (below); the other side's is kept here. otherTuned while the receiver
// is on the other side. A channel refused there is not watched until
// another is set there.
services::DualWatch watch;
bool watchWanted = false;
services::Channel otherChannel;
std::uint8_t otherSquelch = 0;
bool otherTuned = false;
bool otherRefused = false;
// Roaming works for the other side's channel: with dual watch, the only
// one of the two that roams. Otherwise it works for the main side's.
bool roamOther = false;
// Where roaming last put the receiver: the repeater in use, or one it
// checks. With roaming on the other side the main side's set-up is not
// roaming's.
std::uint32_t roamHz = 0;
std::uint8_t roamColourCode = 0;
// The other side receives as the main side is tuned to (on DMR the
// frequency, colour code and slot; on FM the same set-up): it is heard
// alongside, with no retune.
bool otherAlongside = false;
// What kept the receiver on its side at the last step, for the status.
const char *watchHeldBy = nullptr;
// The receiver is being set up for a side as dual watch moves to it,
// several times a second: the set-up is not logged, a carrier's hold and
// the main side's slot state go on, the speaker closes with no hold for a
// reply, and a refusal is left to the next move.
bool watchMove = false;
// When the receiver last left each side [0 main, 1 other], and whether
// the side it moves to was left longer ago than DualWatch::CycleAwayMs.
os::Ticks leftAt[2] = {};
bool awayLong = false;
// The speaker is open for the other side, and the call heard is for the
// other side heard alongside.
bool heardOther = false;
bool callOther = false;
// Each side [0 main, 1 other] carries a DMR call for others, under a
// carrier that has not gone since: its traffic does not keep the receiver
// there again on the next look.
bool othersCall[2] = {};
// When the receiver was last set up: with dual watch moving, timing and
// bursts reported that soon after may still come from the side left.
os::Ticks movedAt = 0;
// The channel's slot carries a repeater's idle fill or a call's end:
// nothing for this radio there now.
bool slotIdle = false;
// The repeater's other slot carries a call: for roaming, one for others,
// as a call for others on the channel's slot is.
bool otherSlotCall = false;
// Dual watch moves between a DMR and an FM side (deferAnalog while one is
// made) leave the baseband set for DMR on the FM side (analogPending)
// until its squelch opens or it transmits. basebandDigital: the baseband
// was last set for DMR.
bool deferAnalog = false;
bool analogPending = false;
bool basebandDigital = false;

// The carrier hold of the side the receiver is on.
services::CarrierHold &carrierHold()
{
    return saveCarrier[otherTuned ? 1 : 0];
}

// A console PTT that releases itself.
bool pttTimed = false;
os::Ticks pttReleaseAt = 0;
// Who asks for the call being set up: the PTT key, the console's timed
// PTT, or nobody.
enum class CallBy : std::uint8_t
{
    Nobody,
    Key,
    Console,
};
CallBy callBy = CallBy::Nobody;
// Messages that came during a search, handled after it.
Message deferred[4];
std::size_t deferredCount = 0;

// FM transmit settings and state.
constexpr std::uint16_t DefaultTimeoutS = 30;
std::uint32_t transmitHz = 0; // 0 = the receive frequency
services::Tone transmitTone;
services::PowerLevel powerLevel = services::PowerLevel::Low;
std::uint16_t timeoutS = DefaultTimeoutS;
bool receiveOnly = false;
services::TransmitPermit transmitPermit = services::TransmitPermit::Always;
bool transmitting = false;
// The channel last taken in use and its squelch level; channelUsed is false
// once a receive set-up was refused, or a console command has tuned or set
// the receiver, or the transmit frequency, some other way.
services::Channel usedChannel;
std::uint8_t usedSquelch = 0;
bool channelUsed = false;
// Why the current channel's receive set-up was refused; nullptr while it
// receives, or when none was asked for. Meanwhile nothing is received and
// PTT is refused.
const char *receiveRefusal = nullptr;

// The baseband refused the receiver's last set-up, and the main side's
// last one.
bool setUpRefused = false;
bool mainRefused = false;
// While dual watch moves, what a look hears (carrier, timing, the first
// idle burst) is logged for one look a side every DetailLogMs, so the log
// keeps up; a reception set up whole logs it all.
constexpr os::Ticks DetailLogMs = 10000;
os::Ticks detailLoggedAt[2] = {};
bool lookLogged = true;
// Each look logged as it ends (setWatchLog), with the last thing that
// kept the receiver there.
std::atomic<bool> watchLog{false};
const char *lookHeldBy = nullptr;

// The baseband refused the receive set-up. A channel set is set up anew
// on the next channel change, as is the main side once dual watch stops
// moving; a dual watch move is made again at the next one. Refusals in a
// row restart the baseband.
void basebandRefused()
{
    setUpRefused = true;
    if (otherTuned) {
        return;
    }
    mainRefused = true;
    if (!watchMove) {
        channelUsed = false;
    }
}
// FM transmit audio takes the transceiver's own microphone input; adding
// the route through the baseband gives a delayed second copy.
FmTransmitAudio::Route transmitAudio = FmTransmitAudio::Route::Direct;
os::Ticks transmitStarted = 0;

// How long the end of a DMR transmission may take to go out.
constexpr os::Ticks DmrEndMs = 1000;
// Channel access through a repeater, as ETSI TS 102 361-1 has it: with a
// repeater already on the air (a beacon, the end of a call), wait for its
// timing up to T_TxCCSlot; else wake it with one block, then wait for its
// timing up to T_SyncWu, at most N_Wakeup times (RepeaterWakeTries).
constexpr os::Ticks FindSyncMs = 720;
constexpr os::Ticks RepeaterWakeMs = 360;
// A repeater on the air is never woken. With PTT held, the radio waits up to
// this long for its timing or the end of its carrier before refusing.
constexpr os::Ticks OnAirWaitMs = 2000;
// Reports this soon after a retune may still come from the frequency left.
constexpr os::Ticks StaleMs = 20;
// A carrier already on the air when a DMR reception starts is reported
// within this long.
constexpr os::Ticks CarrierReportMs = 100;
// A level is the mean of this many reads, far enough apart that in fading
// they differ.
constexpr int LevelReads = 3;
constexpr os::Ticks LevelEveryMs = 60;

std::uint32_t ownDmrId()
{
    return ownIdOverride != 0 ? ownIdOverride : dmrSettings.ownId;
}

bool transmitAllowed(std::uint32_t hz)
{
    return system::bandPlan().canTransmit(hz);
}

const char *routeName(FmTransmitAudio::Route route)
{
    constexpr const char *Names[] = {"both routes", "through the baseband only", "straight to the transceiver only"};
    return Names[static_cast<int>(route) % 3];
}

const char *powerName(services::PowerLevel level)
{
    constexpr const char *Names[] = {"low", "mid", "high", "turbo"};
    return Names[static_cast<int>(level) & 3];
}

// What the radio does on the air now. FM is heard while the squelch gate
// holds the speaker open; DMR also whenever its slot timing is found, a
// call or not: decoded DMR, not a bare carrier, which may be another
// signal.
void updateActivity()
{
    airActivity.store(onAir                                     ? Activity::Transmit
            : fmChannel.digital && (speakerOpen || timingFound) ? Activity::DmrReceive
            : speakerOpen                                       ? Activity::FmReceive
                                                                : Activity::Idle);
}

// The receiver's carrier decision, on the channel's own frequency only:
// a roaming check elsewhere shows nothing. While dual watch moves, a
// carrier heard lately on either side shows too, so it does not blink with
// each move, nor while the receiver settles or sleeps.
void showCarrier(bool heard)
{
    const os::Ticks now = os::nowMs();
    const bool lately = watch.on() && (saveCarrier[0].lately(now) || saveCarrier[1].lately(now));
    carrierShown.store(roam::home() && (heard || lately));
}

// The screen's and LEDs' transmit indication.
void showTransmitting(bool on)
{
    onAir = on;
    updateActivity();
    ui::post(ui::Transmitting{on});
}

// No beep may go out on the air: beeps are off from just before the
// transmitter is keyed until it is off again.
const char *keyTransmitter(const services::FmChannel &channel, services::PowerLevel power)
{
    audio::setTransmitting(true);
    return fm->transmit(channel, power);
}

const char *keyTransmitter(const services::FmChannel &channel)
{
    return keyTransmitter(channel, powerLevel);
}

void unkeyTransmitter()
{
    fm->endTransmit();
    audio::setTransmitting(false);
}

// The baseband modulates every DMR transmission (a call, a wake-up) and FM
// audio on its own microphone route. Not running (its start failed or it
// is switched off), the transmitter would send a bare carrier: it is not
// keyed.
bool basebandRunning()
{
    bool running = false;
    withBaseband([&running](auto &b) { running = b.running(); });
    return running;
}

void basebandAnalogReceive(bool afterMove = false);

[[gnu::noinline, gnu::cold]] void logAnalogSwitch(os::Ticks ms)
{
    log::info("baseband") << "set for FM as the squelch opened, in " << ms << " ms";
}

// Kept on, the speaker amplifier stays connected to the receive audio, so
// the baseband mutes that while the speaker is closed.
[[gnu::noinline]] void muteClosedSpeaker()
{
    const bool muted = audio::amplifierKept() && !speakerOpen;
    withBaseband([muted](auto &b) {
        if (!b.muteSpeaker(muted) && b.running()) {
            log::warning("baseband") << "speaker not " << (muted ? "muted" : "unmuted");
        }
    });
}

void setSpeaker(bool open)
{
    if (open == speakerOpen) {
        return;
    }
    speakerOpen = open;
    speakerShown.store(open);
    updateActivity();
    if (open) {
        heardOther = otherTuned || callOther;
    } else if (!watchMove) {
        // A reply may follow, on the same side. A dual watch move closes
        // the speaker only as it leaves a side.
        saver.holdFor(os::nowMs(), SaveHoldMs);
        watch.holdFor(os::nowMs(), SaveHoldMs);
        fmTail = watch.on() && !fmChannel.digital && carrierGate.heard();
        fmTailSince = os::nowMs();
    }
    ui::post(ui::Receiving{open, heardOther});
    // On FM the baseband passes audio only while told of a carrier; on DMR
    // it does its own carrier detection. One left set for DMR by a dual
    // watch move is set for FM now.
    if (!fmChannel.digital && open && analogPending) {
        const os::Ticks from = os::nowMs();
        basebandAnalogReceive(true);
        logAnalogSwitch(os::nowMs() - from);
    } else if (!fmChannel.digital) {
        withBaseband([open](auto &b) { b.setCarrier(open); });
    }
    muteClosedSpeaker();
    audio::post(audio::ReceiveAudio{open});
}

// Log lines of the receive set-up are built in their own frames, kept out
// of the deep path down to the chips.
[[gnu::noinline, gnu::cold]] void logAnalogRefused()
{
    log::warning("baseband") << "analog receive set-up not accepted";
}

// The baseband's analog FM mode for the current channel, receiving;
// @p afterMove: a dual watch move left it for now.
void basebandAnalogReceive(bool afterMove)
{
    analogPending = false;
    basebandDigital = false;
    withBaseband([afterMove](auto &b) {
        const bool ok = b.setAnalog(fmChannel.wide) && b.setWorkMode(services::BasebandWorkMode::Receive) &&
            b.setCarrier(speakerOpen);
        if (!ok) {
            if (!afterMove) {
                basebandRefused();
            }
            logAnalogRefused();
        }
    });
}

// "CTCSS 88.5 Hz", "DCS 023N", "no tone"; for the log.
lib::StaticString<20> toneText(const services::Tone &tone)
{
    lib::StaticString<20> text;
    switch (tone.kind) {
    case services::Tone::Kind::None:
        text << "no tone";
        break;
    case services::Tone::Kind::Ctcss:
        text << "CTCSS " << tone.value / 10 << '.' << static_cast<char>('0' + tone.value % 10) << " Hz";
        break;
    case services::Tone::Kind::Dcs:
        text << "DCS " << static_cast<char>('0' + (tone.value >> 6 & 7)) << static_cast<char>('0' + (tone.value >> 3 & 7))
             << static_cast<char>('0' + (tone.value & 7)) << (tone.inverted ? 'I' : 'N');
        break;
    }
    return text;
}

bool toneSquelch()
{
    return fmChannel.receiveTone.kind != services::Tone::Kind::None;
}

// MHz with three decimals, four when the frequency needs them, for the
// log.
// The frequency a DMR call goes out on.
std::uint32_t callChannelHz()
{
    return transmitHz != 0 ? transmitHz : fmChannel.receiveHz;
}

lib::StaticString<12> mhz(std::uint32_t hz)
{
    const std::uint32_t tenthKhz = hz / 100;
    const std::uint32_t frac = tenthKhz % 10000;
    lib::StaticString<12> text;
    text << tenthKhz / 10000 << '.' << static_cast<char>('0' + frac / 1000) << static_cast<char>('0' + frac / 100 % 10)
         << static_cast<char>('0' + frac / 10 % 10);
    if (frac % 10 != 0) {
        text << static_cast<char>('0' + frac % 10);
    }
    return text;
}

void report()
{
    if constexpr (!HasBaseband) {
        log::info("baseband") << "none on this radio";
    }
    withBaseband([](auto &b) {
        const services::BasebandInfo i = b.info();
        if (!i.running) {
            log::info("baseband") << "not running: " << (i.problem != nullptr ? i.problem : "not started")
                                  << "; data line " << (i.dataWaiting ? "waiting" : "idle");
            return;
        }
        log::info("baseband") << "running: product " << i.product << ", hardware " << i.hardware << ", software "
                              << i.software << "; data line " << (i.dataWaiting ? "waiting" : "idle");
    });
}

// Resets the FM transceiver: idle, microphone muted (it reaches the
// speaker otherwise), every RF switch off.
void startFm()
{
    if (!fm->start()) {
        log::error("fm") << "no answer from the FM transceiver";
        return;
    }
    log::info("fm") << "transceiver found; microphone muted, idle";
}

[[gnu::noinline, gnu::cold]] void logReceiveRefused(const char *problem)
{
    log::error("fm") << "receive refused at " << mhz(fmChannel.receiveHz).view() << " MHz: " << problem;
}

// The notice is built in its own frame, kept out of the channel change.
[[gnu::noinline, gnu::cold]] void showReceiveRefused()
{
    ui::post(ui::Notice{"RX refused"});
}

// A refused receive set-up leaves nothing received, not even the channel
// before: the transceiver and the baseband idle, the speaker closed and no
// carrier shown.
void refuseReceive(const char *problem)
{
    receiveRefusal = problem;
    channelUsed = channelUsed && otherTuned;
    fm->idle();
    setSpeaker(false);
    showCarrier(false);
    withBaseband([](auto &b) { b.stopReceiving(); });
    logReceiveRefused(problem);
}

[[gnu::noinline]] void logReceiving()
{
    log::info("fm") << "receiving " << mhz(fmChannel.receiveHz).view() << " MHz, " << (fmChannel.wide ? "25" : "12.5")
                    << " kHz, squelch " << squelchLevel << (toneSquelch() ? ", opens on " : ", opens on the carrier")
                    << (toneSquelch() ? toneText(fmChannel.receiveTone).view() : std::string_view());
}

// The squelch is off: the speaker is open with no signal. Not while dual
// watch moves, where a side with the speaker always open would keep the
// receiver for good: there it opens on a carrier, as at the lowest level.
bool squelchOff()
{
    return squelchLevel == 0 && !watch.on();
}

// The speaker's gate for the current channel. A refused channel's gate is
// never open, not even with the squelch forced open.
bool gateOpen()
{
    return receiveRefusal == nullptr && (toneSquelch() ? toneGate.open() : carrierGate.open());
}

void fmReceive()
{
    if (system::calibration() == nullptr) {
        refuseReceive("no calibration loaded");
        return;
    }
    const int level = squelchLevel < 1 ? 1 : squelchLevel;
    // A dual watch move logs nothing of its set-up: it was logged when the
    // side was set.
    const char *problem = fm->receive(fmChannel, level, !watchMove);
    saver.lookFrom(os::nowMs());
    if (!watchMove) {
        carrierHold().reset();
    }
    carrierGate.reset();
    carrierGate.setForcedOpen(squelchOff());
    toneGate.reset();
    const bool dcs = fmChannel.receiveTone.kind == services::Tone::Kind::Dcs;
    toneGate.setCounts(ToneOpenPolls, dcs ? DcsClosePolls : CtcssClosePolls);
    if (problem != nullptr) {
        refuseReceive(problem);
        return;
    }
    receiveRefusal = nullptr;
    if (deferAnalog && basebandDigital) {
        // A dual watch look on FM between DMR ones: the baseband stays set
        // for DMR, not listening, until the squelch opens. Switching it
        // between the two takes longer than a look.
        analogPending = true;
        withBaseband([](auto &b) { b.stopListening(); });
    } else {
        basebandAnalogReceive();
    }
    // The look starts once the baseband listens too.
    saver.lookFrom(os::nowMs());
    if (!watchMove) {
        logReceiving();
    }
    setSpeaker(gateOpen());
}

[[gnu::noinline]] void logCallEnd(const char *why, os::Ticks ms)
{
    log::info("dmr") << "call " << why << " after " << ms / 100 / 10 << "." << ms / 100 % 10 << " s";
}

[[gnu::noinline]] void logDmrReceiving(bool ok)
{
    auto line = log::info("dmr");
    line << "receiving " << mhz(fmChannel.receiveHz).view() << " MHz, colour code " << dmrSettings.colourCode;
    if (dmrRepeater) {
        line << ", slot " << static_cast<int>(dmrSettings.slot);
    } else {
        line << ", both slots direct";
    }
    line << (ok ? "" : "; baseband refused");
}

// Whether a call is for this radio on a side: to its channel's talkgroup
// @p contact or the chosen one, one in its receive group list (the other
// side's for @p other), its own ID or everyone. With no talkgroup or ID
// set at all (console listening) every call on the side tuned to is
// heard.
[[gnu::noinline]] bool forSide(const services::dmr::FullLc &lc, const services::dmr::Target &contact, bool other)
{
    using services::dmr::CallType;
    // The side's own ID: the other side heard alongside has its channel's.
    const bool alongside = other && !otherTuned;
    const std::uint32_t ownId = alongside && ownIdOverride == 0 ? otherChannel.dmr.ownId : ownDmrId();
    if (lc.destination == AllCallId) {
        return true;
    }
    if (lc.privateCall()) {
        return ownId == 0 || lc.destination == ownId;
    }
    if (!lc.groupCall()) {
        return true;
    }
    const auto talkgroup = [&lc](const services::dmr::Target &t) {
        return t.id != 0 && t.type == CallType::Group && t.id == lc.destination;
    };
    if (talkgroup(contact) || talkgroup(targetOverride)) {
        return true;
    }
    const std::size_t list = other ? 1 : 0;
    groupsLock.lock();
    const std::size_t groups = receiveGroupCount[list];
    const std::uint32_t *ids = receiveGroupIds[list];
    const bool listed = std::find(ids, ids + groups, lc.destination) != ids + groups;
    groupsLock.unlock();
    const bool tuned = other == otherTuned;
    return listed || (tuned && contact.id == 0 && targetOverride.id == 0 && groups == 0);
}

// Whether a call is for this radio: for the side tuned to, or for the
// other side heard alongside the main one; @p other says which.
bool forUs(const services::dmr::FullLc &lc, bool &other)
{
    other = otherTuned;
    if (forSide(lc, dmrSettings.contact, otherTuned)) {
        return true;
    }
    other = otherAlongside && !otherTuned && forSide(lc, otherChannel.dmr.contact, true);
    return other;
}

// Who PTT calls: the console's target when set, else the channel's.
services::dmr::Target callTarget()
{
    return targetOverride.id != 0 ? targetOverride : dmrSettings.contact;
}

void endCall(const char *why)
{
    // The gap between overs counts from the call's end, also when it ends
    // without a terminator; a call for others leaves none. A call on the
    // side roaming does not work for is not its repeater's.
    if (call.active() && (!roamOther || otherTuned)) {
        roam::callHeard();
    }
    callIgnored = false;
    if (!call.active()) {
        return;
    }
    logCallEnd(why, call.lengthMs(os::nowMs()));
    call.end();
    ui::post(ui::DmrCall{false, false, 0, 0, heardOther});
    setSpeaker(false);
    callOther = false;
}

[[gnu::noinline]] void logCallGap(const char *what, os::Ticks ms)
{
    log::info("dmr") << "call " << what << ms / 100 / 10 << "." << ms / 100 % 10 << " s";
}

// The call's signal is gone: the call is held, still in progress, the
// speaker left open for its bursts to come back.
void holdCall()
{
    if (call.lost(os::nowMs())) {
        logCallGap("signal lost, held for ", ReceivedCall::HoldMs);
    }
}

// The DMR channel's transmit frequency: its own, else the receive one.
std::uint32_t dmrTransmitHz()
{
    return fmChannel.transmitHz != 0 ? fmChannel.transmitHz : fmChannel.receiveHz;
}

// The slot state of the repeater on the side tuned to.
logic::InboundSlot &sideInbound()
{
    return otherTuned ? otherInbound : inbound;
}

// The repeater's slot numbering is verified afresh: a call's bursts wait
// for it.
void forgetSlots()
{
    burstPending[0] = burstPending[1] = false;
    slotHunt = 0;
    slotsTrusted = true;
    slotsKnown = false;
}

// Nothing heard on the DMR reception yet: the carrier, the repeater's
// timing and its inbound channel are reported afresh.
void forgetHeard()
{
    carrierHeard = false;
    timingFound = false;
    updateActivity();
    timingSeen = false;
    slotIdle = false;
    otherSlotCall = false;
    forgetSlots();
    // Each side's slot state goes on over a dual watch move, as its
    // repeater's hang time is still the conversation's when the receiver
    // is back, unless it was away long enough to miss another over.
    // Anything else starts it afresh.
    if (watchMove) {
        sideInbound().retuned(awayLong);
    } else {
        sideInbound().reset();
    }
    burstColourCode = NoColourCode;
    listenAfreshDue = false;
}

// The baseband reports a call's bursts again only once it looks afresh:
// after the call's slot lost its sync, it stops and looks again at once,
// so a call that goes on comes back within its hold. One that lost its
// set-up gets it anew. True when the reception looks afresh.
bool listenAfresh()
{
    bool afresh = false;
    withBaseband([&afresh](auto &b) {
        if (!b.info().running) {
            return;
        }
        b.stopListening();
        if (b.listenAgain()) {
            log::debug("dmr") << "listening afresh after the lost sync";
            afresh = true;
            return;
        }
        forgetHeard();
        afresh = b.setDigital(dmrSettings, fmChannel.receiveHz, dmrTransmitHz(), dmrRepeater);
        log::warning("dmr") << "listening " << (afresh ? "set up anew" : "not restarted") << " after the lost sync";
    });
    digitalSince = os::nowMs();
    return afresh;
}

// The fresh look a lost sync asked for, if one is due.
void listenAfreshIfDue()
{
    // Looking afresh, the baseband numbers the slots afresh too, maybe the
    // other way round until verified.
    if (listenAfreshDue) {
        listenAfreshDue = false;
        if (listenAfresh()) {
            forgetSlots();
        }
    }
}

// Tunes to the DMR channel and lets the baseband listen. The reception
// starts with nothing heard; the baseband drops what it heard before.
void dmrReceive()
{
    endCall("left");
    setSpeaker(false);
    forgetHeard();
    if (system::calibration() == nullptr) {
        refuseReceive("no calibration loaded");
        return;
    }
    const char *problem = fm->receive(fmChannel, 1, !watchMove);
    saver.lookFrom(os::nowMs());
    if (!watchMove) {
        carrierHold().reset();
    }
    carrierGate.reset();
    toneGate.reset();
    dmrBurstSeen = false;
    if (problem != nullptr) {
        refuseReceive(problem);
        return;
    }
    receiveRefusal = nullptr;
    analogPending = false;
    basebandDigital = true;
    bool ok = !HasBaseband;
    withBaseband([&ok](auto &b) { ok = b.setDigital(dmrSettings, fmChannel.receiveHz, dmrTransmitHz(), dmrRepeater); });
    digitalSince = os::nowMs();
    // The look starts once the baseband listens too.
    saver.lookFrom(digitalSince);
    if (!ok) {
        basebandRefused();
    }
    if (!watchMove || !ok) {
        logDmrReceiving(ok);
    }
}

// Receive on the current channel, FM or DMR. A DMR call, held or not,
// ends on leaving DMR.
void receive()
{
    // Switching off, the receiver is not tuned again.
    if (offAsked.load()) {
        return;
    }
    // A new reception is set up whole; nothing waits to listen again.
    listenPending = false;
    setUpRefused = false;
    if (!otherTuned) {
        mainRefused = false;
    }
    if (!watchMove) {
        lookLogged = true;
    }
    if (fmChannel.digital) {
        dmrReceive();
    } else {
        endCall("left");
        fmReceive();
    }
    // It gets a whole look before dual watch moves on, and the reports from
    // the reception left are not taken for it.
    movedAt = os::nowMs();
    watch.lookFrom(movedAt);
    fmTail = false;
}

// A burst on the channel's slot.
void channelBurst(const services::dmr::Event &e)
{
    using services::dmr::DataType;
    // The repeater's idle fill on the channel's slot, or a call's end in
    // its hang time: no call there now. Before the slot numbering is
    // verified a burst may be the other slot's.
    if (e.colourCode == dmrSettings.colourCode) {
        slotIdle = slotsKnown && !e.voice && (e.type == DataType::Idle || e.type == DataType::TerminatorWithLc);
    }
    // Anything but the repeater's idle fill and a call's end is someone
    // on the air, decoded or not: our hang time is over. A burst with
    // another colour code is not the repeater's, or not read right.
    if (slotsKnown && e.colourCode == dmrSettings.colourCode &&
        (e.voice || (e.type != DataType::Idle && e.type != DataType::TerminatorWithLc))) {
        sideInbound().otherCallHeard();
    }
    const bool lcBurst = e.voice || e.type == DataType::VoiceLcHeader || e.type == DataType::TerminatorWithLc;
    const auto lc = lcBurst ? services::dmr::FullLc::decode(e.payload()) : std::nullopt;
    // Only the channel's colour code carries calls for us; a weak
    // burst can also come with a wrong one.
    if (!lc || e.colourCode != dmrSettings.colourCode) {
        return;
    }
    if (!e.voice && e.type == DataType::TerminatorWithLc) {
        // The hang time after a call for us is kept for our reply, and
        // for the conversation on the other side.
        if (call.active()) {
            sideInbound().ourCallEnded(logic::replyTo(*lc));
        }
        endCall("ended");
        return;
    }
    // Other link control (talker alias, position) carries no caller.
    if (!lc->groupCall() && !lc->privateCall()) {
        return;
    }
    // Overs can follow each other without a terminator heard between
    // them: a new caller or target is a new call, unless it is the call's
    // own caller misread within the over.
    if (call.active()) {
        bool other = false;
        const logic::CallLink link =
            logic::callLink(call.source(), call.destination(), lc->source, lc->destination, e.voice, forUs(*lc, other));
        if (link == logic::CallLink::NewCall) {
            endCall("ended");
        } else if (link == logic::CallLink::Misread) {
            log::debug("dmr") << "call from " << lc->source << " read as to " << lc->destination << ": not taken";
        }
    }
    // A burst of the call in progress carries it on and ends a hold.
    if (call.active()) {
        const os::Ticks gap = call.heldMs(os::nowMs());
        if (call.heard()) {
            logCallGap("back after being held for ", gap);
        }
        return;
    }
    bool other = false;
    if (!forUs(*lc, other)) {
        if (!callIgnored) {
            callIgnored = true;
            othersCall[otherTuned ? 1 : 0] = true;
            log::info("dmr") << "call from " << lc->source << " to " << lc->destination << ": not for us";
        }
        return;
    }
    callOther = other && !otherTuned;
    call.start(lc->source, lc->destination, os::nowMs());
    log::info("dmr") << (lc->groupCall() ? "group call" : lc->privateCall() ? "private call"
                                                                            : "call")
                     << " from "
                     << lc->source << " to " << lc->destination << ", colour code " << e.colourCode
                     << (lc->emergency() ? ", emergency" : "") << (other ? ", other side" : "");
    ui::post(ui::DmrCall{true, lc->groupCall(), lc->source, lc->destination, other});
    setSpeaker(true);
}

// A burst of the repeater's other slot: a call there goes on until its
// end or the slot's idle fill.
void otherSlotBurst(const services::dmr::Event &e)
{
    using services::dmr::DataType;
    otherSlotCall = e.voice || (e.type != DataType::Idle && e.type != DataType::TerminatorWithLc);
}

// A repeater's slot timing is verified: the call bursts that came before,
// numbered then, are taken if they were the channel's slot's, or all if
// the slots are not trusted.
void takePendingBursts(bool inverted)
{
    for (std::uint8_t i = 0; i < 2; ++i) {
        if (!burstPending[i]) {
            continue;
        }
        burstPending[i] = false;
        const std::uint8_t slot = logic::verifiedSlot(static_cast<std::uint8_t>(i + 1), inverted);
        if (!slotsTrusted ||
            logic::burstSlot(dmrRepeater, true, slot, dmrSettings.slot) == logic::BurstSlot::Channel) {
            channelBurst(pendingBurst[i]);
        } else {
            otherSlotBurst(pendingBurst[i]);
        }
    }
}

void onDmrEvent(const services::dmr::Event &e)
{
    using Kind = services::dmr::Event::Kind;
    using services::dmr::DataType;
    switch (e.kind) {
    case Kind::SlotFound:
        roam::slotTiming();
        // Before the slot numbering is verified, the slot numbers may still
        // be the wrong way round.
        if (e.baseStation && (slotsKnown || e.verified) && e.nextSlot == dmrSettings.slot) {
            sideInbound().report(e.inboundBusy);
        }
        if (lookLogged) {
            log::debug("dmr") << "timing: " << (e.baseStation ? "repeater" : "direct")
                              << (e.verified ? ", verified" : "") << (e.inverted ? ", inverted" : "")
                              << (e.inboundBusy ? ", busy" : "") << ", next slot " << e.nextSlot;
        }
        if (!slotsKnown && !e.verified && slotHunt < LongSlotHunt) {
            ++slotHunt;
        }
        if (!timingFound && e.verified) {
            timingFound = true;
            if (!slotsKnown) {
                slotsKnown = true;
                slotsTrusted = slotHunt < LongSlotHunt;
            }
            timingVerifiedAt = os::nowMs();
            if (!timingSeen) {
                timingSeenAt = timingVerifiedAt;
            }
            updateActivity();
            const int dbm = fm->status().rssiDbm;
            roam::level(dbm);
            if (lookLogged) {
                log::info("dmr") << (e.baseStation ? "repeater" : "direct") << " timing found, " << dbm << " dBm"
                                 << (e.inboundBusy ? ", inbound busy" : "");
            }
            takePendingBursts(e.inverted);
        } else if (!timingFound && !timingSeen) {
            timingSeen = true;
            timingSeenAt = os::nowMs();
            if (lookLogged) {
                log::info("dmr") << (e.baseStation ? "repeater" : "direct") << " timing seen, not yet verified";
            }
        }
        break;
    case Kind::Burst: {
        burstColourCode = e.colourCode;
        const logic::BurstSlot where =
            logic::burstSlot(dmrRepeater && slotsTrusted, slotsKnown, e.slot, dmrSettings.slot);
        // Roaming hears the repeater in every burst; a call's counts once it
        // is known to be on the channel's slot.
        roam::burst(e.colourCode, (e.voice || e.type != DataType::Idle) && where == logic::BurstSlot::Channel,
            fm->status().rssiDbm);
        // Idle bursts repeat the same fill; the first of each transmission
        // is enough for the log.
        if (e.type != DataType::Idle || (!idleLogged && lookLogged)) {
            idleLogged = idleLogged || e.type == DataType::Idle;
            lib::StaticString<40> bytes;
            for (std::size_t i = 0; i < e.length; ++i) {
                bytes << lib::hex(e.data[i], 2);
            }
            log::debug("dmr") << "burst " << lib::hex(e.raw, 2) << ", colour code " << e.colourCode << ", "
                              << fm->status().rssiDbm << " dBm: " << bytes.view();
        }
        // A repeater's other slot carries nothing of the channel's: neither
        // its calls, nor their ends, nor its idle fill. A call's burst whose
        // slot is not known yet waits for the verified timing.
        switch (where) {
        case logic::BurstSlot::Channel:
            channelBurst(e);
            break;
        case logic::BurstSlot::Pending:
            if (e.voice || e.type == DataType::VoiceLcHeader || e.type == DataType::TerminatorWithLc) {
                pendingBurst[e.slot - 1] = e;
                burstPending[e.slot - 1] = true;
            }
            break;
        case logic::BurstSlot::Other:
            otherSlotBurst(e);
            break;
        }
        break;
    }
    case Kind::SyncLost: {
        // Through a repeater a call is on the channel's slot. Direct, the
        // call's slot is not known: the call is left to its terminator and
        // the carrier. A call heard is held while the baseband looks
        // afresh; a held call's slot is searched for again like a slot
        // without a call.
        const bool callHeard = call.active() && !call.held();
        if (callHeard && !dmrRepeater) {
            break;
        }
        const bool ownSlot = !dmrRepeater || e.slot == dmrSettings.slot;
        if (ownSlot) {
            timingFound = false;
            updateActivity();
            timingSeen = false;
            // Whether the slot is busy is reported afresh; the hang time
            // after a call of ours goes on until another over or the
            // carrier's end.
            sideInbound().retuned();
        } else {
            otherSlotCall = false;
        }
        if (callHeard && ownSlot) {
            holdCall();
            listenAfreshDue = true;
            break;
        }
        // A slot without a call: its timing is searched for again. A search
        // of the channel's slot numbers the slots afresh, maybe the other
        // way round until verified.
        bool searched = false;
        withBaseband([&e, &searched](auto &b) {
            searched = b.searchSlot(e.slot);
            if (!searched) {
                log::debug("dmr") << "slot " << e.slot << " search not taken";
            }
        });
        if (searched && ownSlot) {
            forgetSlots();
        }
        break;
    }
    case Kind::CarrierFound:
        idleLogged = false;
        carrierHeard = true;
        [[fallthrough]];
    case Kind::CarrierLost:
        if (lookLogged) {
            log::debug("dmr") << (e.kind == Kind::CarrierFound ? "carrier found" : "carrier lost");
        }
        if (e.kind == Kind::CarrierLost) {
            // A repeater that went quiet must be woken again before a call.
            forgetHeard();
            // A call for others is over with the carrier; one for us is
            // held.
            callIgnored = false;
            holdCall();
        }
        break;
    case Kind::AllSent:
        break;
    case Kind::Other: {
        lib::StaticString<64> bytes;
        for (std::size_t i = 0; i < e.length; ++i) {
            bytes << lib::hex(e.data[i], 2) << ' ';
        }
        log::debug("dmr") << "report " << lib::hex(e.raw, 2) << ": " << bytes.view();
        break;
    }
    }
}

// One pass over what the baseband heard.
// The level summary: every reading of a minute on a DMR channel's own
// frequency, in 1 dB steps, then the lowest tenth, the middle and the
// highest logged. Shows the noise and a signal such as a beacon apart.
std::atomic<bool> levelLog{false};
constexpr int LevelLowestDbm = -140;
constexpr std::size_t LevelSteps = 100;
constexpr os::Ticks LevelPeriodMs = 60'000;

void noteLevel(int dbm)
{
    static std::uint16_t counts[LevelSteps] = {};
    static unsigned readings = 0;
    static os::Ticks started = 0;
    if (!levelLog.load(std::memory_order_relaxed)) {
        readings = 0;
        return;
    }
    if (readings == 0) {
        std::fill(std::begin(counts), std::end(counts), 0);
        started = os::nowMs();
    }
    const int step = std::clamp(dbm - LevelLowestDbm, 0, static_cast<int>(LevelSteps) - 1);
    ++counts[step];
    ++readings;
    if (os::nowMs() - started < LevelPeriodMs) {
        return;
    }
    // The level at which @p share of the readings lie at or below.
    auto at = [&](unsigned share) {
        unsigned seen = 0;
        for (std::size_t i = 0; i < LevelSteps; ++i) {
            seen += counts[i];
            if (seen * 100 >= readings * share) {
                return static_cast<int>(i) + LevelLowestDbm;
            }
        }
        return LevelLowestDbm + static_cast<int>(LevelSteps) - 1;
    };
    log::info("dmr") << "level over " << (os::nowMs() - started) / 1000 << " s: low " << at(10) << ", middle " << at(50)
                     << ", high " << at(100) << " dBm, " << readings << " readings";
    readings = 0;
}

void listenWhenSettled();

void pollDmr()
{
    listenWhenSettled();
    // The carrier for the green LED: read less often than on FM, unless
    // battery save cycles without timing or a call, and a look must find
    // it quickly.
    static os::Ticks carrierPolled = 0;
    const bool looking = (saver.active() || watch.on()) && !timingFound && !call.active();
    if (os::nowMs() - carrierPolled >= (looking ? FmPollMs : DmrCarrierPollMs)) {
        carrierPolled = os::nowMs();
        const services::FmReceiveStatus s = fm->status();
        carrierGate.update(s.carrier);
        showCarrier(carrierGate.heard());
        if (s.carrier && !dmrRepeater && carrierPolled - settlingSince >= SaveSettleMs) {
            if (!dmrBurstSeen || carrierPolled - dmrBurstAt >= DmrFrameMs) {
                dmrBurstFrom = carrierPolled;
            }
            dmrBurstSeen = true;
            dmrBurstAt = carrierPolled;
        }
        if (os::nowMs() - settlingSince >= SaveSettleMs) {
            if (!otherTuned) {
                noteLevel(s.rssiDbm);
            }
            // With dual watch, a carrier on the air is reported only so long
            // after the receiver came: until then the channel is not taken
            // for quiet. Roaming reads the noise on its own side.
            if (otherTuned == roamOther && !carrierHeard &&
                (!watch.on() || os::nowMs() - movedAt >= CarrierReportMs)) {
                roam::quiet(s.rssiDbm);
            }
        }
    }
    // Timing and bursts reported soon after a dual watch move may come
    // from the side left; a carrier report comes from the side tuned to,
    // as the set-up restarts the carrier detection.
    const bool stale = watch.on() && os::nowMs() - movedAt < StaleMs;
    withBaseband([stale](auto &b) {
        using Kind = services::dmr::Event::Kind;
        services::dmr::Event e;
        for (int i = 0; i < 8 && b.nextEvent(e); ++i) {
            if (stale && e.kind != Kind::CarrierFound && e.kind != Kind::CarrierLost) {
                continue;
            }
            onDmrEvent(e);
        }
    });
    listenAfreshIfDue();
    if (call.expired(os::nowMs())) {
        endCall("lost");
    }
}

void fmStatus()
{
    if (!fm->receiving()) {
        log::info("fm") << "idle";
        return;
    }
    const services::FmReceiveStatus s = fm->status();
    lib::StaticString<96> what;
    what << mhz(fmChannel.receiveHz).view() << " MHz, carrier " << (s.carrier ? "yes" : "no") << ", tone "
         << (!toneSquelch() ? "not needed" : s.toneHeard ? "heard"
                                                         : "not heard")
         << ", speaker "
         << (speakerOpen ? "open" : "closed");
    fm->logStatus(what.view());
}

// One squelch poll while receiving.
void pollFm()
{
    const services::FmReceiveStatus s = fm->status();
    carrierGate.update(s.carrier);
    showCarrier(carrierGate.heard());
    toneGate.update(s.toneHeard);
    const bool open = gateOpen();
    if (open != speakerOpen) {
        const char *what = toneSquelch() ? (open ? "squelch open, tone heard" : "squelch closed, tone gone")
                                         : (open ? "squelch open" : "squelch closed");
        fm->logStatus(what);
        setSpeaker(open);
    }
}

// Waits up to @p ms for the baseband event @p kind, handling every other
// event as usual. True if it came.
bool awaitDmrEvent(services::dmr::Event::Kind kind, os::Ticks ms)
{
    bool seen = false;
    const os::Ticks start = os::nowMs();
    while (!seen && os::nowMs() - start < ms) {
        withBaseband([&](auto &b) {
            services::dmr::Event e;
            while (!seen && b.nextEvent(e)) {
                onDmrEvent(e);
                // Slot timing counts once it is verified.
                seen = kind == services::dmr::Event::Kind::SlotFound ? timingFound : e.kind == kind;
            }
        });
        listenAfreshIfDue();
        if (!seen) {
            os::sleepMs(10);
        }
    }
    return seen;
}

bool carrierOnAir()
{
    if (!carrierHeard && fm->receiving() && fm->status().carrier) {
        carrierHeard = true;
        log::debug("dmr") << "carrier on the air";
    }
    return carrierHeard;
}

bool awaitCarrier(os::Ticks ms)
{
    const os::Ticks start = os::nowMs();
    while (!carrierOnAir() && os::nowMs() - start < ms) {
        awaitDmrEvent(services::dmr::Event::Kind::CarrierFound, 10);
    }
    return carrierHeard;
}

void dropStaleReports(os::Ticks ms)
{
    const os::Ticks start = os::nowMs();
    while (os::nowMs() - start < ms) {
        withBaseband([](auto &b) {
            services::dmr::Event e;
            while (b.nextEvent(e)) {
            }
        });
        os::sleepMs(5);
    }
}

// The carrier where the receiver was just tuned, for something done there.
// Reports that may come from the frequency left are dropped, the new
// carrier's own maybe with them, so the transceiver's status tells: read
// once the receiver has settled, and only several in a row count. The
// baseband never reports the end of a carrier that was not there, and a
// call would wait for its timing and be refused.
void carrierAfterMove()
{
    constexpr int Reads = 3;
    dropStaleReports(StaleMs);
    while (os::nowMs() - movedAt < SaveSettleMs) {
        os::sleepMs(5);
    }
    for (int i = 1; i < Reads; ++i) {
        if (!fm->receiving() || !fm->status().carrier) {
            return;
        }
        os::sleepMs(FmPollMs);
    }
    carrierOnAir();
}

// The call being set up is no longer asked for: its PTT went up, the
// console's timed PTT ran out, or the radio is switching off. Nothing may
// go on the air for it then; a search ends early.
bool pttReleasedMeanwhile()
{
    if (offAsked.load()) {
        return true;
    }
    switch (callBy) {
    case CallBy::Key:
        return pttKey.released();
    case CallBy::Console:
        return static_cast<std::int32_t>(os::nowMs() - pttReleaseAt) >= 0;
    case CallBy::Nobody:
        break;
    }
    return false;
}

// The call or wake-up being set up is no longer asked for: its PTT went up,
// or another channel was asked for, not just a change of its squelch or
// power. Nothing may go on the air on this channel for it then; the next
// loop turn takes the new channel.
bool setUpCancelled()
{
    if (pttReleasedMeanwhile()) {
        return true;
    }
    if (!channelAsked.waiting()) {
        return false;
    }
    const bool newZone = roam::newZoneWaiting();
    return channelAsked.waitingAnd([newZone](const UseChannel &u) {
        return !callGoesOn(channelUsed, newZone, usedChannel, u.channel, u.chosen);
    });
}

// Waits up to @p ms for the slot timing of what is on the air: shorter when
// its carrier ends or the set-up is stopped. True once the timing is found.
// Inline, as it runs on the radio task's deepest call path.
[[gnu::always_inline]] inline bool awaitTiming(os::Ticks ms)
{
    const os::Ticks start = os::nowMs();
    while (!timingFound && carrierHeard && !setUpCancelled() && os::nowMs() - start < ms) {
        awaitDmrEvent(services::dmr::Event::Kind::SlotFound, DmrCarrierPollMs);
    }
    return timingFound;
}

// Messages that end a search early; the call a search was for then stays
// off the air.
bool cutsSearch(const Message &m)
{
    return std::holds_alternative<PttFor>(m) || std::holds_alternative<RoamNow>(m) ||
        std::holds_alternative<FmReceive>(m) || std::holds_alternative<DmrReceive>(m) ||
        std::holds_alternative<FmIdle>(m) || std::holds_alternative<Restart>(m);
}

// Messages that come during a search wait for its end; a PTT change, a
// channel change or another search end it early, as does a full wait list.
bool searchInterrupted()
{
    if (pttKey.changed() || pttReleasedMeanwhile() || channelAsked.waiting()) {
        return true;
    }
    Message m;
    while (deferredCount < std::size(deferred) && inbox.receive(m, 0)) {
        if (std::holds_alternative<Nudge>(m)) {
            nudged.store(false);
            continue;
        }
        deferred[deferredCount++] = m;
        if (cutsSearch(m)) {
            return true;
        }
    }
    return deferredCount == std::size(deferred) || pttKey.changed() || channelAsked.waiting();
}

bool canRoam()
{
    return !transmitting && !call.active() && otherTuned == roamOther && deferredCount == 0 && !pttKey.changed() &&
        !channelAsked.waiting() && (fm->receiving() || receiveRefusal != nullptr);
}

[[gnu::noinline]] void logWakeTry(int attempt, bool sent, bool slow, bool answered)
{
    const char *what = "no answer";
    if (!sent) {
        what = "not sent";
    } else if (answered) {
        what = "answered";
    } else if (slow) {
        what = "carrier, no timing";
    }
    log::info("dmr") << "repeater wake-up " << attempt << ": " << what;
}

// A refused PTT: the reason to the log, a short one on the screen.
[[gnu::noinline]] void refused(const char *tag, const char *why, const char *shown)
{
    log::info(tag) << "PTT: " << why;
    ui::post(ui::Notice{shown});
}

void logDmrRefused(const char *why, const char *shown)
{
    refused("dmr", why, shown);
}

[[gnu::noinline]] void logDmrTransmitting()
{
    log::info("dmr") << "transmitting " << mhz(callChannelHz()).view() << " MHz, slot " << dmrSettings.slot << ", "
                     << (callLc.groupCall() ? "TG " : "private ") << callLc.destination << " from " << callLc.source
                     << ", power " << powerName(powerLevel);
}

enum class CallStart : std::uint8_t
{
    Started,
    Refused,
    NoRepeater, // the repeater did not answer its wake-up
};

// What is heard on the DMR channel now, for its transmit permit. Through a
// repeater only the channel's slot is received.
logic::ChannelUse dmrChannelUse()
{
    logic::ChannelUse use;
    use.inUse = call.active() || callIgnored ||
        (dmrRepeater ? inbound.inUse(services::dmr::FullLc::voiceCall(callTarget(), 0)) : carrierHeard);
    if (burstColourCode != NoColourCode) {
        use.match = burstColourCode == dmrSettings.colourCode ? logic::ChannelUse::Match::Same
                                                              : logic::ChannelUse::Match::Other;
    }
    return use;
}

// A call refused because the channel is in use; a call heard goes on
// being heard.
CallStart refusedBusy(const char *why)
{
    logDmrRefused(why, "Channel busy");
    setSpeaker(call.active());
    return CallStart::Refused;
}

// PTT went up or the channel changed while the call was being set up:
// nothing goes on the air. @p retune: a wake-up left the receiver, which is
// tuned back. A call or carrier heard goes on being heard.
[[gnu::noinline]] CallStart stoppedBeforeCall(bool retune)
{
    log::info(fmChannel.digital ? "dmr" : "fm")
        << "PTT: " << (pttReleasedMeanwhile() ? "released" : "channel changed") << " before the call started";
    if (retune) {
        receive();
    }
    setSpeaker(fmChannel.digital ? call.active() : fm->receiving() && gateOpen());
    return CallStart::Refused;
}

CallStart startDigitalTransmit(services::FmChannel channel)
{
    if (!HasBaseband) {
        logDmrRefused("no baseband", "No DMR");
        return CallStart::Refused;
    }
    if (!basebandRunning()) {
        logDmrRefused(BasebandNotRunning, "No DMR");
        return CallStart::Refused;
    }
    if (!transmitAllowed(channel.transmitHz)) {
        logDmrRefused("outside the radio's transmit bands", "TX not allowed");
        return CallStart::Refused;
    }
    // A reception just started, or woken from battery save, has not
    // reported a carrier on the air yet: the channel counts as quiet only
    // once it had time to.
    while (listenPending) {
        os::sleepMs(FmPollMs);
        listenWhenSettled();
    }
    const os::Ticks listened = os::nowMs() - digitalSince;
    if (!timingFound && !carrierHeard && listened < CarrierReportMs) {
        awaitDmrEvent(services::dmr::Event::Kind::CarrierFound, CarrierReportMs - listened);
    }
    // Stopped during that wait: nothing is refused for the channel left.
    if (setUpCancelled()) {
        return stoppedBeforeCall(false);
    }
    if (!logic::transmitPermitted(transmitPermit, dmrChannelUse())) {
        return refusedBusy("the channel is busy");
    }
    if (dmrRepeater && channel.transmitHz == fmChannel.receiveHz) {
        logDmrRefused("no repeater input frequency (fm tx <kHz>)", "No TX frequency");
        return CallStart::Refused;
    }
    const services::dmr::Target target = callTarget();
    const std::uint32_t ownId = ownDmrId();
    if (target.id == 0 && target.type != services::dmr::CallType::All) {
        logDmrRefused("no contact to call (dmr tg <id>)", "No contact");
        return CallStart::Refused;
    }
    if (ownId == 0) {
        logDmrRefused("no own DMR ID (dmr id <id>)", "No own DMR ID");
        return CallStart::Refused;
    }
    callLc = services::dmr::FullLc::voiceCall(target, ownId);
    setSpeaker(false);
    // A repeater on the air without known timing yet: its timing comes
    // soon. It is not woken: the radio waits for its timing or the end of
    // its carrier.
    if (dmrRepeater && !timingFound && carrierHeard) {
        awaitTiming(OnAirWaitMs);
        log::info("dmr") << "repeater on the air: timing "
                         << (timingFound ? "found" : carrierHeard ? "not found"
                                                                  : "not found, carrier gone");
    }
    if (setUpCancelled()) {
        return stoppedBeforeCall(false);
    }
    if (dmrRepeater && !timingFound && carrierHeard) {
        return refusedBusy("the repeater is on the air, its timing not found");
    }
    // An idle repeater is woken first, then its timing awaited.
    if (dmrRepeater && !timingFound) {
        const char *problem = nullptr;
        const Wake w = wakeRepeater(RepeaterWakeTries, problem);
        if (setUpCancelled()) {
            return stoppedBeforeCall(w != Wake::Answered);
        }
        if (w == Wake::Refused) {
            logDmrRefused(problem, "TX refused");
            receive();
            return CallStart::Refused;
        }
        if (w == Wake::NoAnswer) {
            // On a roaming channel a silent repeater starts a search instead.
            if (roam::channel() && !roamOther) {
                log::info("dmr") << "PTT: the repeater did not answer";
            } else {
                logDmrRefused("the repeater did not answer", "No repeater");
            }
            receive();
            return CallStart::NoRepeater;
        }
    }
    // The repeater's timing reports may show its slot busy by now.
    if (!logic::transmitPermitted(transmitPermit, dmrChannelUse())) {
        return refusedBusy("the channel is busy");
    }
    const char *problem = keyTransmitter(channel);
    if (problem != nullptr) {
        unkeyTransmitter();
        logDmrRefused(problem, "TX refused");
        receive();
        return CallStart::Refused;
    }
    // On the air from here.
    showTransmitting(true);
    bool ok = false;
    // timingFound is cleared as soon as the repeater's carrier goes, so it
    // is never stale here.
    withBaseband([&](auto &b) {
        ok = b.startDigitalCall(dmrSettings, callLc, channel.transmitHz, dmrRepeater && timingFound, powerLevel);
    });
    if (!ok) {
        unkeyTransmitter();
        logDmrRefused("the baseband refused", "TX refused");
        showTransmitting(false);
        receive();
        return CallStart::Refused;
    }
    transmitting = true;
    power::hold(power::AwakeReason::Transmit);
    transmitStarted = os::nowMs();
    logDmrTransmitting();
    return CallStart::Started;
}

[[gnu::noinline]] void logReceiveKept()
{
    log::info("radio") << "channel set, receive unchanged";
}

// Takes channel @p c in use where it differs from the one in use only in
// how it transmits: receive goes on untouched.
void keepReceiving(const services::Channel &c, std::uint8_t squelch)
{
    // On the other side the receiver's set-up is that side's; the main
    // side's is made from usedChannel when the receiver comes back.
    if (c.analog() && !otherTuned) {
        fmChannel.transmitHz = c.transmitHz;
        fmChannel.transmitTone = c.transmitTone;
        dmrSettings = c.dmr;
    }
    if (c.analog()) {
        transmitHz = c.transmitHz;
    }
    if (!otherTuned) {
        squelchLevel = squelch;
    }
    transmitTone = c.transmitTone;
    powerLevel = c.power;
    receiveOnly = c.receiveOnly;
    transmitPermit = c.transmitPermit;
    usedChannel = c;
    usedSquelch = squelch;
    logReceiveKept();
}

[[gnu::noinline]] void logTransmitKept()
{
    log::info("radio") << "channel settings set, transmission goes on";
}

// Takes channel @p c in use where it differs from the one transmitting only
// in its squelch or power: the squelch applies from the next receive, the
// power from the next transmission.
void keepTransmitting(const services::Channel &c, std::uint8_t squelch)
{
    const bool toneSquelch = services::opensOnTone(c.squelchMode) && c.analog();
    fmChannel.receiveTone = toneSquelch ? c.receiveTone : services::Tone{};
    powerLevel = c.power;
    squelchLevel = squelch;
    usedChannel = c;
    usedSquelch = squelch;
    logTransmitKept();
}

// The current channel as a call goes out on it.
services::FmChannel callChannel()
{
    services::FmChannel channel = fmChannel;
    channel.transmitHz = transmitHz != 0 ? transmitHz : fmChannel.receiveHz;
    return channel;
}

// ---- Radio operations for roaming (radio_internal.h)

void useRepeater(std::uint32_t receiveHz, std::uint32_t transmitHzIn, std::uint8_t colourCode)
{
    roamHz = receiveHz;
    roamColourCode = colourCode;
    // Roaming sets the receiver only while it is on roaming's side, and for
    // the other side never the main side's transmission; a side takes the
    // repeater in use at its next set-up.
    if (roamOther != otherTuned) {
        return;
    }
    fmChannel.receiveHz = receiveHz;
    fmChannel.transmitHz = transmitHzIn;
    dmrSettings.colourCode = colourCode;
    if (!roamOther) {
        transmitHz = fmChannel.transmitHz;
    }
    dmrRepeater = fmChannel.receiveHz != fmChannel.transmitHz;
}

std::uint32_t tunedHz()
{
    return roamOther || otherTuned ? roamHz : fmChannel.receiveHz;
}

std::uint8_t tunedColourCode()
{
    return roamOther || otherTuned ? roamColourCode : dmrSettings.colourCode;
}

void leaveCall()
{
    endCall("left");
    setSpeaker(false);
}

Heard listenHere(os::Ticks carrierMs, os::Ticks timingMs, os::Ticks burstMs)
{
    Heard h;
    dmrReceive();
    dropStaleReports(StaleMs);
    h.cut = searchInterrupted();
    h.refused = receiveRefusal != nullptr;
    if (h.refused) {
        return h;
    }
    h.carrier = !h.cut && awaitCarrier(carrierMs);
    if (h.carrier && awaitDmrEvent(services::dmr::Event::Kind::SlotFound, timingMs)) {
        burstColourCode = NoColourCode;
        awaitDmrEvent(services::dmr::Event::Kind::Burst, burstMs);
        h.colourCode = burstColourCode;
    }
    if (h.colourCode != NoColourCode) {
        h.level = readLevel();
    }
    h.rssiDbm = h.level.count() > 0 ? h.level.dbm() : fm->status().rssiDbm;
    return h;
}

OnAir onAirHere(os::Ticks carrierMs)
{
    dmrReceive();
    if (receiveRefusal != nullptr) {
        return OnAir::Nothing;
    }
    awaitDmrEvent(services::dmr::Event::Kind::CarrierFound, carrierMs);
    if (carrierHeard && awaitDmrEvent(services::dmr::Event::Kind::SlotFound, FindSyncMs)) {
        return OnAir::Repeater;
    }
    // The carrier may have gone meanwhile.
    return carrierHeard ? OnAir::Other : OnAir::Nothing;
}

[[gnu::noinline, gnu::cold]] void logWakeNotSent(const char *why)
{
    log::info("dmr") << "repeater wake-up not sent: " << why;
}

// Each try keys the transmitter for one wake-up block, the carrier on
// through it as there is no slot timing yet, then listens for the
// repeater's timing. A carrier without timing yet is a repeater slower to
// start: it gets as long as one already on the air, and the time of the
// tries left, as none transmits over it.
Wake wakeRepeater(int tries, const char *&problem)
{
    problem = nullptr;
    // A repeater whose answer cannot be received is not keyed.
    if (receiveRefusal != nullptr) {
        logWakeNotSent("its frequency is not received");
        return Wake::NoAnswer;
    }
    // The callers check first; this is the last guard before a key-up. Only
    // the radio task starts or stops the baseband, so it does not change
    // during the tries.
    if (!basebandRunning()) {
        problem = BasebandNotRunning;
        logWakeNotSent(problem);
        return Wake::Refused;
    }
    services::FmChannel wake = callChannel();
    services::PowerLevel power = powerLevel;
    // A search for the other side wakes the repeater tuned to there, on its
    // input and as that side's channel transmits; the main side's
    // transmission is not touched. Nothing is sent on a receive-only
    // channel: a search there only listens.
    if (otherTuned ? otherChannel.receiveOnly : receiveOnly) {
        problem = "the channel is receive only";
        logWakeNotSent(problem);
        return Wake::Refused;
    }
    if (otherTuned) {
        wake.transmitHz = dmrTransmitHz();
        power = otherChannel.power;
    }
    if (!transmitAllowed(wake.transmitHz)) {
        problem = "outside the radio's transmit bands";
        logWakeNotSent(problem);
        return Wake::Refused;
    }
    wake.continuous = true;
    const std::uint32_t id = ownDmrId();
    bool answered = false;
    withBaseband([&](auto &b) {
        for (int t = 0; t < tries && !answered && !carrierHeard && !setUpCancelled(); ++t) {
            problem = keyTransmitter(wake, power);
            if (problem != nullptr) {
                unkeyTransmitter();
                return;
            }
            showTransmitting(true);
            const bool sent = b.wakeRepeater(dmrSettings, id) && awaitDmrEvent(services::dmr::Event::Kind::AllSent, DmrEndMs);
            unkeyTransmitter();
            showTransmitting(false);
            // The new reception reports a carrier afresh.
            carrierHeard = false;
            const bool listening = sent && b.setDigital(dmrSettings, fmChannel.receiveHz, dmrTransmitHz(), dmrRepeater) &&
                fm->receive(fmChannel, 1) == nullptr;
            answered = listening && awaitDmrEvent(services::dmr::Event::Kind::SlotFound, RepeaterWakeMs);
            const bool slow = listening && !answered && carrierHeard;
            if (slow) {
                answered = awaitTiming(FindSyncMs * static_cast<os::Ticks>(tries - t));
            }
            logWakeTry(t + 1, sent, slow, answered);
        }
    });
    if (answered) {
        return Wake::Answered;
    }
    if (problem != nullptr) {
        return Wake::Refused;
    }
    return setUpCancelled() ? Wake::Stopped : Wake::NoAnswer;
}

services::roaming::LevelMean readLevel()
{
    services::roaming::LevelMean mean;
    int dbm = fm->status().rssiDbm;
    bool lost = false;
    for (int r = 1; r < LevelReads && !lost; ++r) {
        lost = awaitDmrEvent(services::dmr::Event::Kind::CarrierLost, LevelEveryMs);
        if (!lost) {
            mean.add(dbm);
            dbm = fm->status().rssiDbm;
        }
    }
    // Read close to the end of the carrier, the newest may be of no signal.
    if (!lost || mean.count() == 0) {
        mean.add(dbm);
    }
    return mean;
}

void backHere()
{
    carrierHeard = false;
    receive();
    carrierAfterMove();
}

// A call on a roaming channel goes through the repeater in use. With none,
// or when it does not answer, the radio searches for one and the call gets
// one more try.
void startRoamingCall()
{
    // Without a running baseband no repeater can be woken or heard, so a
    // search would only tune through the zone: PTT is refused here as on
    // any other DMR channel. A board with no baseband at all goes on to
    // its own "no baseband" refusal.
    if (HasBaseband && !basebandRunning()) {
        logDmrRefused(BasebandNotRunning, "No DMR");
        return;
    }
    const bool known = roam::inUse() >= 0;
    if (known && startDigitalTransmit(callChannel()) != CallStart::NoRepeater) {
        return;
    }
    if (known) {
        roam::unanswered();
    }
    if (!roam::search(roam::SearchCause::Ptt, known) || pttReleasedMeanwhile() || channelAsked.waiting() ||
        std::any_of(deferred, deferred + deferredCount, cutsSearch)) {
        return;
    }
    if (startDigitalTransmit(callChannel()) == CallStart::NoRepeater) {
        roam::unanswered();
        ui::post(ui::Notice{"No repeater answered"});
    }
}

// Through the baseband only, its microphone is the sole audio: refused
// while it is not running. Out of line, off startTransmit()'s frame.
[[gnu::noinline]] bool fmRouteRefused()
{
    if (transmitAudio != FmTransmitAudio::Route::Baseband || basebandRunning()) {
        return false;
    }
    refused("fm", HasBaseband ? BasebandNotRunning : "no baseband", "TX refused");
    return true;
}

[[gnu::noinline, gnu::cold]] void logPttNotReceived()
{
    log::info("fm") << "PTT: the channel is not received (" << receiveRefusal << ")";
}

void startTransmit()
{
    if (transmitting) {
        return;
    }
    // Taking the channel or waking the receiver may have taken a while. A
    // set-up stopped by then is not refused for the channel being left.
    if (setUpCancelled()) {
        stoppedBeforeCall(false);
        return;
    }
    if (receiveRefusal != nullptr) {
        logPttNotReceived();
        showReceiveRefused();
        return;
    }
    if (!fm->receiving() || system::calibration() == nullptr) {
        refused("fm", "no FM channel set (fm rx first)", "No channel");
        return;
    }
    services::FmChannel channel = fmChannel;
    channel.transmitHz = transmitHz != 0 ? transmitHz : fmChannel.receiveHz;
    if (fmChannel.digital) {
        if (receiveOnly) {
            logDmrRefused("this channel is receive only", "Receive only");
        } else if (roam::channel() && !roamOther) {
            startRoamingCall();
        } else {
            startDigitalTransmit(channel);
        }
        return;
    }
    if (receiveOnly) {
        refused("fm", "this channel is receive only", "Receive only");
        return;
    }
    if (!transmitAllowed(channel.transmitHz)) {
        log::warning("fm") << "PTT: " << mhz(channel.transmitHz).view() << " MHz is outside the radio's transmit bands";
        ui::post(ui::Notice{"TX not allowed"});
        return;
    }
    // Just woken from battery save, or back from dual watch's other side,
    // the squelch has not had a look yet: the channel counts as quiet only
    // once it had. A channel that transmits whatever is heard does not wait.
    while (transmitPermit != services::TransmitPermit::Always &&
        os::nowMs() - settlingSince < services::BatterySaver::LookMs) {
        if (pttReleasedMeanwhile()) {
            log::info("fm") << "PTT: released before transmitting";
            return;
        }
        os::sleepMs(FmPollMs);
        pollFm();
    }
    using Match = logic::ChannelUse::Match;
    // Without tone squelch the receive tone is not listened for: the
    // carrier's tone is not known.
    const Match tone = !toneSquelch() ? Match::Unknown : toneGate.open() ? Match::Same
                                                                         : Match::Other;
    const logic::ChannelUse use{carrierGate.heard(), tone};
    if (!logic::transmitPermitted(transmitPermit, use)) {
        refused("fm", "the channel is busy", "Channel busy");
        return;
    }
    if (fmRouteRefused()) {
        return;
    }
    // A baseband a dual watch move left set for DMR is set for FM first.
    if (analogPending) {
        basebandAnalogReceive(true);
    }
    setSpeaker(false);
    withBaseband([](auto &b) {
        b.setMicrophone(transmitAudio != FmTransmitAudio::Route::Direct);
        b.setWorkMode(services::BasebandWorkMode::Transmit);
    });
    channel.transmitTone = transmitTone;
    const char *problem = keyTransmitter(channel);
    if (problem != nullptr) {
        unkeyTransmitter();
        withBaseband([](auto &b) { b.setMicrophone(false); });
        log::error("fm") << "transmit refused at " << mhz(channel.transmitHz).view() << " MHz: " << problem;
        ui::post(ui::Notice{"TX refused"});
        receive();
        return;
    }
    if (transmitAudio == FmTransmitAudio::Route::Baseband) {
        fm->setMicrophoneMuted(true);
    }
    transmitting = true;
    power::hold(power::AwakeReason::Transmit);
    showTransmitting(true);
    transmitStarted = os::nowMs();
    log::info("fm") << "transmitting " << mhz(channel.transmitHz).view() << " MHz, power " << powerName(powerLevel)
                    << ", " << toneText(transmitTone).view() << ", timeout " << timeoutS << " s, audio "
                    << routeName(transmitAudio);
}

void stopTransmit(const char *why)
{
    if (!transmitting) {
        return;
    }
    if (fmChannel.digital) {
        // The terminator goes out before the RF path drops.
        bool sent = false;
        withBaseband([&sent](auto &b) { sent = b.endDigitalCall(dmrSettings, callLc); });
        if (sent && !awaitDmrEvent(services::dmr::Event::Kind::AllSent, DmrEndMs)) {
            log::warning("dmr") << "the terminator did not finish in time";
        }
    }
    unkeyTransmitter();
    withBaseband([](auto &b) { b.setMicrophone(false); });
    transmitting = false;
    // A reply may follow: the gap between overs counts from here. A
    // transmission goes out on the main side, not through roaming's
    // repeater when roaming works for the other side.
    if (!roamOther) {
        roam::callHeard();
    }
    power::release(power::AwakeReason::Transmit);
    showTransmitting(false);
    log::info("fm") << "transmit off (" << why << ") after " << (os::nowMs() - transmitStarted) / 100 / 10 << "."
                    << (os::nowMs() - transmitStarted) / 100 % 10 << " s";
    receive();
    // A reply comes on the main side: dual watch stays there for it, on FM
    // also through the repeater's tail, once the carrier can be known.
    watch.holdFor(os::nowMs(), SaveHoldMs);
    fmTail = watch.on() && !fmChannel.digital;
    fmTailSince = os::nowMs();
    // The repeater's hang time that follows is ours: the next call to the
    // same party may go out.
    inbound.ourCallEnded(callLc);
}

void bringUp()
{
    chipsReady.store(false);
    // The set-up below is for a receiver that receives; the baseband's own
    // set-up follows its restart.
    if (fm->receiverAsleep()) {
        fm->wakeReceiver();
        settlingSince = os::nowMs();
    }
    listenPending = false;
    // The restarted chip knows nothing of the timing or call found before.
    if (fmChannel.digital) {
        endCall("restarted");
        forgetHeard();
        carrierHold().reset();
    }
    withBaseband([](auto &b) {
        log::info("baseband") << "starting";
        const os::Ticks started = os::nowMs();
        b.start();
        log::info("baseband") << "start took " << (os::nowMs() - started) << " ms";
        report();
        if (speakerVolume >= 0) {
            b.setSpeakerVolume(speakerVolume, volumeRange);
        }
        // A restart forgets the analog or digital set-up.
        if (fm->receiving() && system::calibration() != nullptr) {
            if (fmChannel.digital) {
                forgetHeard();
                analogPending = false;
                basebandDigital = true;
                b.setDigital(dmrSettings, fmChannel.receiveHz, dmrTransmitHz(), dmrRepeater);
                digitalSince = os::nowMs();
            } else {
                basebandAnalogReceive();
            }
        }
    });
    chipsReady.store(true);
    // A cycle running goes on with a whole look at the new set-up.
    saver.lookFrom(os::nowMs());
    log::info("radio") << "ready";
}

// The baseband can stop taking commands and stay so until it restarts;
// after this many in a row it is started again.
constexpr int RefusedBeforeRestart = 10;

void restartIfRefusing()
{
    int refused = 0;
    withBaseband([&refused](auto &b) { refused = b.info().refusedInRow; });
    if (refused < RefusedBeforeRestart) {
        return;
    }
    log::warning("baseband") << refused << " commands in a row not taken; restarting it";
    if (transmitting) {
        stopTransmit("baseband restart");
    }
    bringUp();
}

const char *saveModeText(std::uint8_t mode)
{
    constexpr const char *Texts[] = {"off", "on, 360 ms cycle", "on, 180 ms cycle"};
    return Texts[mode <= 2 ? mode : 1];
}

void saveStatus()
{
    lib::StaticString<64> reasons;
    for (unsigned i = 0; i < static_cast<unsigned>(power::AwakeReason::Count); ++i) {
        const auto reason = static_cast<power::AwakeReason>(i);
        // The display does not count for the receiver.
        if (reason != power::AwakeReason::Display && power::isHeld(reason)) {
            reasons << (reasons.view().empty() ? "" : ", ") << power::name(reason);
        }
    }
    if (saveAwakeFor != nullptr) {
        reasons << (reasons.view().empty() ? "" : ", ") << saveAwakeFor;
    }
    if (saver.held()) {
        reasons << (reasons.view().empty() ? "" : ", ") << "a signal lately";
    }
    log::info("power") << "battery save " << saveModeText(saver.mode()) << "; "
                       << (saver.active() ? (saver.asleep() ? "receiver asleep" : "looking") : "awake") << ", "
                       << saver.cycles() << " sleeps so far; awake for: "
                       << (reasons.view().empty() ? std::string_view("nothing") : reasons.view()) << ", idle "
                       << power::idleForMs(power::AwakeReason::Display) / 1000 << " s";
}

// What keeps the receiver as it is now; nullptr for nothing. Battery
// save keeps it awake (awake) for: an open speaker; a burst of roaming
// passes; on DMR slot timing or any call, and timing not verified yet or
// a call for others while their carrier lasts; a carrier, debounced (on
// DMR also the baseband's carrier report, a timing seen or direct
// bursts), for a while from when it is first heard; a squelch or tone
// gate counting up to open, or a direct burst waiting for the next frame.
// Dual watch keeps it on its side (stay) only for what may be for this
// radio: logic::watchStay() says what.
struct Holds
{
    const char *awake = nullptr;
    const char *stay = nullptr;
};

Holds heldBy(os::Ticks now)
{
    const bool digital = fmChannel.digital;
    const bool burstNow = digital && dmrBurstSeen && now - dmrBurstAt < DmrFrameMs;
    const bool burst = burstNow && dmrBurstAt - dmrBurstFrom >= DmrBurstRepeatMs;
    const bool carrier = carrierGate.heard() || (digital && (carrierHeard || burst));
    // The hold follows the carrier all the time, also while something
    // else keeps the receiver awake. Just tuned to a side, whether its
    // carrier is on is not known until the receiver has settled and the
    // gate could open: a carrier heard there before is not taken for gone
    // meanwhile, nor one heard again for new.
    const os::Ticks window = digital ? SaveDmrCarrierMs : SaveFmCarrierMs;
    const bool heard = carrier || (digital && timingSeen);
    services::CarrierHold &hold = carrierHold();
    bool &others = othersCall[otherTuned ? 1 : 0];
    // While dual watch moves, a DMR carrier that goes on is read again
    // every SaveHoldMs, as a new one: a call for this radio may follow one
    // for others, or the idle fill after a reply, with no gap in it, and a
    // look alone is too short to find the slots' timing.
    if (watch.on() && digital && hold.present() && now - hold.sinceMs() >= SaveHoldMs) {
        hold.reset();
        others = false;
    }
    const bool known = now - settlingSince >= CarrierKnownMs;
    const bool carrierHolds = heard || known ? hold.update(now, heard, window) : hold.holds(now, window);
    // A call for others on a side is over once its carrier has gone or the
    // repeater's idle fill follows it. Back after a long time away, the
    // carrier is a new one: another call may have followed meanwhile.
    if (!hold.present() || hold.started() || slotIdle) {
        others = false;
    }
    // A burst still waiting for the next frame; once it came, the carrier
    // holds only its window.
    const bool rising = carrierGate.rising() || (!digital && toneGate.rising()) || (burstNow && !burst);
    logic::SideHeard side;
    side.digital = digital;
    side.speaker = speakerOpen;
    side.call = call.active();
    side.carrierHolds = carrierHolds;
    // A call on the slot not read yet, as one that began while the
    // receiver was away, is read from its voice: nothing is reported of
    // the slot until then.
    logic::CallReading reading;
    reading.repeater = dmrRepeater;
    reading.seen = timingSeen || timingFound;
    reading.verified = timingFound;
    reading.lookMs = now - settlingSince;
    reading.timingMs = now - (timingFound ? timingVerifiedAt : timingSeenAt);
    side.traffic = carrier && logic::callReadable(reading, SaveDmrCarrierMs, LateEntryMs);
    side.notForUs = callIgnored || others || slotIdle ||
        (burstColourCode != NoColourCode && burstColourCode != dmrSettings.colourCode);
    side.rising = rising;
    // The conversation on a side keeps the receiver between its overs. On
    // DMR through the repeater's hang time after a call of ours: a call is
    // known only from its start, and the carrier goes on with no gap
    // before it. On FM through the repeater's tail after an over, and a
    // reply's time once it drops.
    const bool tailGone = now - movedAt >= CarrierKnownMs && !carrierGate.heard();
    if (fmTail && (digital || !watch.on() || tailGone || now - fmTailSince >= FmTailMaxMs)) {
        fmTail = false;
        saver.holdFor(now, SaveHoldMs);
        watch.holdFor(now, SaveHoldMs);
    }
    side.replyTime = digital ? dmrRepeater && carrier && sideInbound().ours() : fmTail;
    Holds h;
    if (watch.on()) {
        const bool roamSide = otherTuned == roamOther;
        side.roamReading = roamSide && roam::readingStarting(SaveDmrCarrierMs);
        // Roaming's noise reading waits until a carrier on the air has been
        // reported after the move; when one is due, the look lasts so long.
        side.roamNoise = roamSide && digital && !carrierHeard &&
            now - movedAt < CarrierReportMs + FmPollMs && roam::noiseDue();
        h.stay = logic::watchStay(side);
    }
    if (speakerOpen) {
        h.awake = "speaker";
    } else if (roam::inBurst()) {
        h.awake = "roaming";
    } else if (digital && timingFound) {
        h.awake = "timing";
    } else if (digital && call.active()) {
        h.awake = "call";
    } else if (digital && callIgnored && carrier) {
        h.awake = "call for others";
    } else if (digital && timingSeen && carrier) {
        h.awake = "timing unverified";
    } else if (watch.on() && side.replyTime) {
        h.awake = "reply time";
    } else if (carrierHolds) {
        h.awake = "carrier";
    } else if (rising) {
        h.awake = "squelch";
    }
    return h;
}

// The dual watch look at the side the receiver is on ends: @p then says
// how.
[[gnu::noinline]] void logLook(const char *then)
{
    const char *held = lookHeldBy;
    lookHeldBy = nullptr;
    if (!watchLog.load(std::memory_order_relaxed)) {
        return;
    }
    lib::StaticString<120> what;
    what << (otherTuned ? "other" : "main") << " side " << os::nowMs() - settlingSince << " ms, held by "
         << (held != nullptr ? held : "nothing");
    if (fmChannel.digital) {
        if (timingFound) {
            what << ", timing +" << static_cast<int>(timingVerifiedAt - settlingSince) << " ms"
                 << (slotsTrusted ? "" : ", slots not trusted");
        } else if (timingSeen) {
            what << ", timing not verified";
        } else if (carrierHeard) {
            what << ", carrier";
        }
        if (slotIdle) {
            what << ", slot quiet";
        }
        if (callIgnored || othersCall[otherTuned ? 1 : 0]) {
            what << ", others' call";
        }
    } else if (carrierGate.heard()) {
        what << ", carrier";
    }
    log::debug("watch") << what.view() << "; " << then;
}

void saveSleep()
{
    if (watch.on()) {
        logLook("asleep");
    }
    // The digital reception stops looking first; otherwise the sleeping
    // receiver passes for a carrier. One still waiting to listen again
    // was never told to.
    if (fmChannel.digital && !listenPending) {
        withBaseband([](auto &b) {
            if (b.info().running && !b.stopListening()) {
                log::debug("dmr") << "carrier not taken away before the sleep";
            }
        });
    }
    // The baseband rests with the receiver; the wake or the next command
    // wakes it. Its audio path stays powered while the speaker amplifier is
    // kept on, which would play each switch as a pop.
    withBaseband([](auto &b) {
        if (b.info().running && !b.rest(audio::amplifierKept())) {
            log::debug("power") << "baseband did not rest";
        }
    });
    listenPending = false;
    fm->sleepReceiver();
    // Nothing is heard while asleep; the next look starts afresh.
    carrierGate.reset();
    toneGate.reset();
    dmrBurstSeen = false;
    if (fmChannel.digital) {
        forgetHeard();
    }
    callIgnored = false;
    // With dual watch a side's carrier goes on over a sleep, as over a look
    // at the other side; one not heard for a cycle is a new one. Without,
    // each look starts afresh.
    if (!watch.on()) {
        for (services::CarrierHold &hold : saveCarrier) {
            hold.reset();
        }
        othersCall[0] = othersCall[1] = false;
    }
    showCarrier(false);
    // The next cycle starts on this side and looks at both again.
    watch.slept();
}

[[gnu::noinline, gnu::cold]] void logListening(bool setUp)
{
    if (setUp) {
        log::debug("power") << "digital reception set up anew after sleep";
    } else {
        log::warning("power") << "digital reception not restarted after sleep";
    }
}

// Wakes a receiver battery save put to sleep, with the baseband rested
// beside it. A DMR reception then looks for a carrier again once the
// receiver has settled, as it was off meanwhile.
void saveWake()
{
    if (!fm->receiverAsleep()) {
        return;
    }
    // On FM the baseband wakes first, so its audio path is on before the
    // squelch can open; a DMR reception wakes it as it listens again.
    if (!fmChannel.digital) {
        withBaseband([](auto &b) {
            if (b.info().running && !b.wake()) {
                log::debug("power") << "baseband did not wake";
            }
        });
    }
    fm->wakeReceiver();
    settlingSince = os::nowMs();
    listenPending = fmChannel.digital;
    watch.lookFrom(settlingSince);
}

// Has the digital reception listen again SaveSettleMs after the wake: told
// sooner, the baseband takes the settling receiver's output for a signal.
void listenWhenSettled()
{
    if (!listenPending || os::nowMs() - settlingSince < SaveSettleMs) {
        return;
    }
    listenPending = false;
    // What the baseband reported around the sleep is stale. One that lost
    // its set-up meanwhile gets it anew; one that is not running has
    // nothing to resume, as its start sets it up.
    withBaseband([](auto &b) {
        if (!b.info().running) {
            return;
        }
        services::dmr::Event e;
        for (int i = 0; i < MaxStaleEvents && b.nextEvent(e); ++i) {
        }
        if (!b.listenAgain()) {
            logListening(b.setDigital(dmrSettings, fmChannel.receiveHz, dmrTransmitHz(), dmrRepeater));
        }
    });
    // Listening starts afresh: a carrier on the air is reported within
    // CarrierReportMs from here.
    digitalSince = os::nowMs();
}

// ---- Dual watch

// The receive set-up of channel @p c at squelch level @p squelch, for the
// next receive(); the transmit settings stay as they are.
void setUpReceive(const services::Channel &c, std::uint8_t squelch)
{
    const bool toneSquelch = services::opensOnTone(c.squelchMode) && c.analog();
    fmChannel = services::FmChannel{c.receiveHz, c.transmitHz, c.wide && c.analog(),
        toneSquelch ? c.receiveTone : services::Tone{}, c.analog() ? c.transmitTone : services::Tone{}, c.digital()};
    dmrSettings = c.dmr;
    dmrRepeater = !c.direct();
    squelchLevel = squelch;
}

// What the other side receives on: its channel's own frequencies and
// colour code, or the repeater in use's for a roaming channel while the
// main side roams.
roam::Through otherThrough()
{
    const services::Channel &c = otherChannel;
    return roam::through(c).value_or(roam::Through{c.receiveHz, c.transmitHz, c.dmr.colourCode});
}

// Whether the other side receives as the main side is tuned to now: on
// DMR the same frequency and colour code, and through a repeater the same
// slot; on FM the same receive set-up. It is then heard alongside, with no
// retune.
bool alongsideMain()
{
    if (!fmChannel.digital && !otherChannel.digital()) {
        return receivesAlike(usedChannel, usedSquelch, otherChannel, otherSquelch);
    }
    if (!fmChannel.digital || !otherChannel.digital()) {
        return false;
    }
    const roam::Through t = otherThrough();
    const bool repeater = t.receiveHz != t.transmitHz;
    return t.receiveHz == fmChannel.receiveHz && t.colourCode == dmrSettings.colourCode && repeater == dmrRepeater &&
        (!repeater || otherChannel.dmr.slot == dmrSettings.slot);
}

[[gnu::noinline, gnu::cold]] void logOtherRefused()
{
    log::warning("radio") << "dual watch: the other side, " << mhz(fmChannel.receiveHz).view()
                          << " MHz, is not received (" << receiveRefusal << "); watching the main side only";
    ui::post(ui::Notice{"Other side: no RX"});
    ui::post(ui::WatchRefused{true});
}

void tuneMain();

// Whether the look starting now on the side tuned to logs what it hears.
void noteLook(os::Ticks now)
{
    const int s = otherTuned ? 1 : 0;
    lookLogged = !watch.on() || now - detailLoggedAt[s] >= DetailLogMs;
    if (lookLogged) {
        detailLoggedAt[s] = now;
    }
}

// Sets the receiver up for the side set in fmChannel and dmrSettings, as
// a dual watch move.
void moveReceiver()
{
    const os::Ticks now = os::nowMs();
    const int to = otherTuned ? 1 : 0;
    leftAt[1 - to] = now;
    awayLong = now - leftAt[to] > services::DualWatch::CycleAwayMs;
    noteLook(now);
    watchMove = true;
    receive();
    watchMove = false;
    settlingSince = os::nowMs();
}

// Tunes the receiver to the other side. One the receiver refuses is not
// watched from then on, until another channel is set there.
void tuneOther()
{
    otherTuned = true;
    // Roaming hears nothing off its side; on it, it hears again once a call
    // on the side left has ended below.
    if (!roamOther) {
        roam::watchingOther(true);
    }
    setUpReceive(otherChannel, otherSquelch);
    const roam::Through t = otherThrough();
    fmChannel.receiveHz = t.receiveHz;
    fmChannel.transmitHz = t.transmitHz;
    dmrSettings.colourCode = t.colourCode;
    dmrRepeater = t.receiveHz != t.transmitHz;
    moveReceiver();
    if (roamOther) {
        roam::watchingOther(false);
    }
    if (receiveRefusal != nullptr) {
        otherRefused = true;
        logOtherRefused();
        watch.setOn(false);
        tuneMain();
    }
}

// Tunes the receiver back to the main side, as its channel was set up,
// through the repeater in use on a roaming channel.
void tuneMain()
{
    otherTuned = false;
    if (roamOther) {
        roam::watchingOther(true);
    }
    setUpReceive(usedChannel, usedSquelch);
    roam::retune();
    moveReceiver();
    // Roaming hears again once a call on the other side has ended above.
    if (!roamOther) {
        roam::watchingOther(false);
    }
}

// The receiver back on the main side, for something done there, with a
// whole look; a hold for the other side ends.
void toMain()
{
    if (!otherTuned) {
        return;
    }
    // Just woken, the receiver settles before the main side listens.
    while (listenPending && os::nowMs() - settlingSince < SaveSettleMs) {
        os::sleepMs(5);
    }
    watch.tuneTo(services::DualWatch::Side::Main, os::nowMs());
    tuneMain();
    // Something is done there: what it hears is logged, and reports from
    // the side left are not taken for it.
    lookLogged = true;
    if (fmChannel.digital) {
        carrierAfterMove();
    }
}

[[gnu::noinline]] void logWatch()
{
    if (!watchWanted) {
        log::info("radio") << "dual watch off";
        return;
    }
    const services::Channel &c = otherChannel;
    log::info("radio") << "dual watch on, the other side: " << (c.name[0] != '\0' ? c.name : "VFO") << ", "
                       << mhz(c.receiveHz).view() << " MHz" << (c.digital() ? ", DMR" : ", FM");
}

// What the receiver's set-up receives: on FM the frequency, width, tone
// and squelch; on DMR both frequencies, the colour code and slot.
struct Tuned
{
    std::uint32_t receiveHz = 0;
    std::uint32_t transmitHz = 0;
    bool digital = false;
    bool wide = false;
    services::Tone tone;
    int squelch = 0;
    std::uint8_t colourCode = 0;
    std::uint8_t slot = 0;
    bool repeater = false;

    bool operator==(const Tuned &) const = default;
};

Tuned tunedNow()
{
    Tuned t;
    t.receiveHz = fmChannel.receiveHz;
    t.digital = fmChannel.digital;
    if (t.digital) {
        t.transmitHz = fmChannel.transmitHz;
        t.colourCode = dmrSettings.colourCode;
        t.slot = dmrSettings.slot;
        t.repeater = dmrRepeater;
    } else {
        t.wide = fmChannel.wide;
        t.tone = fmChannel.receiveTone;
        t.squelch = squelchLevel;
    }
    return t;
}

// Takes the other side from @p u. A channel set anew there is tried
// again, even where one before was refused. True when it changed.
bool takeWatch(const UseChannel &u)
{
    const bool changed = u.dualWatch != watchWanted ||
        (u.dualWatch && !receivesAlike(otherChannel, otherSquelch, u.watch, u.watchSquelch));
    watchWanted = u.dualWatch;
    otherChannel = u.watch;
    otherSquelch = u.watchSquelch;
    if (changed) {
        if (otherRefused) {
            otherRefused = false;
            ui::post(ui::WatchRefused{false});
        }
        saveCarrier[1].reset();
        othersCall[1] = false;
        otherInbound.reset();
        logWatch();
    }
    return changed;
}

// Moves the receiver between the sides as dual watch asks, and back to
// the main side when dual watch stops. Dual watch runs while the main
// side's channel is in use and the other side is received apart from it.
// True when the receiver moved: the new side gets a whole look before
// battery save goes on.
bool watchStep(const Holds &h, os::Ticks now)
{
    const bool usable = watchWanted && !otherRefused && channelUsed && chipsReady.load();
    // Roaming for the other side works only with the receiver there: that
    // side is never taken as heard alongside.
    if (!otherTuned) {
        otherAlongside = usable && !roamOther && alongsideMain();
    }
    const bool runs = usable && !otherAlongside;
    if (runs != watch.on()) {
        watch.setOn(runs);
        watch.lookFrom(now);
        if (!fmChannel.digital) {
            carrierGate.setForcedOpen(squelchOff());
        }
        const bool moved = !runs && otherTuned;
        if (moved) {
            tuneMain();
        }
        if (!runs) {
            lookLogged = true;
        }
        // No move sets up a refused main side again: a channel change does.
        if (!runs && mainRefused) {
            channelUsed = false;
        }
        if (moved) {
            return true;
        }
    }
    if (!runs || transmitting || !fm->receiving()) {
        return false;
    }
    // A search pass waits for a look at the other watched side: the look at
    // roaming's side, which going back to the repeater in use began, ends.
    if (roam::wantsLook() && otherTuned == roamOther) {
        watch.endLook();
    }
    if (watch.update(now, h.stay != nullptr, saver.sleepDue(now, h.awake != nullptr)) !=
        services::DualWatch::Action::Switch) {
        return false;
    }
    logLook("moved");
    deferAnalog = true;
    if (watch.side() == services::DualWatch::Side::Other) {
        tuneOther();
    } else {
        tuneMain();
    }
    deferAnalog = false;
    return true;
}

void watchStatus()
{
    const char *state = !watchWanted ? "off"
        : otherRefused               ? "on, the other side not received"
        : otherAlongside             ? "on, the other side heard alongside the main one"
        : watch.on()                 ? "on"
                                     : "on, waiting for the main side's channel";
    const char *held = watchHeldBy != nullptr ? watchHeldBy : "nothing";
    if (watchHeldBy == nullptr && watch.held()) {
        held = "a signal lately";
    }
    log::info("radio") << "dual watch " << state << "; on the " << (otherTuned ? "other" : "main") << " side, "
                       << watch.switches() << " moves so far; held by: " << held;
}

// Sleeps or wakes the receiver as battery save asks; @p awake is what
// keeps it awake now.
void saveStep(bool receiverOn, const char *awake, os::Ticks now)
{
    const bool wasActive = saver.active();
    // The display does not concern the receiver: a lit screen does not
    // keep it awake.
    const os::Ticks idle = power::idleForMs(power::AwakeReason::Display);
    saveAwakeFor = awake;
    switch (saver.update(now, idle, receiverOn, saveAwakeFor != nullptr)) {
    case services::BatterySaver::Action::Sleep:
        saveSleep();
        break;
    case services::BatterySaver::Action::Wake:
        saveWake();
        saver.lookFrom(os::nowMs());
        break;
    case services::BatterySaver::Action::None:
        break;
    }
    if (saver.active() != wasActive) {
        if (saver.active()) {
            log::info("power") << "battery save: " << services::BatterySaver::periodMs(saver.mode()) << " ms cycle, looks "
                               << services::BatterySaver::LookMs << " ms";
        } else {
            log::info("power") << "battery save ended after " << saver.cycles() << " sleeps so far";
        }
    }
}

// Dual watch, then battery save, on the side the receiver is on.
void receiverStep()
{
    const os::Ticks now = os::nowMs();
    const bool receiverOn = !transmitting && (fm->receiving() || fm->receiverAsleep());
    const Holds h = receiverOn ? heldBy(now) : Holds{};
    watchHeldBy = h.stay;
    if (h.stay != nullptr) {
        lookHeldBy = h.stay;
    }
    if (watchStep(h, now)) {
        saveAwakeFor = h.awake;
        return;
    }
    saveStep(receiverOn, h.awake, now);
}

// Every command finds the receiver awake. It does not end the cycle: the
// receiver gets a whole look after it, then cycles on.
void wakeForCommand()
{
    saveWake();
    saver.lookFrom(os::nowMs());
}

// Ends what is heard on the side the receiver leaves, as a move does: no
// hold for a reply there.
void leaveHeard()
{
    watchMove = true;
    leaveCall();
    watchMove = false;
}

// Back on the main side from the other side, which the main side's
// set-up below replaces. What was heard there ends before roaming hears
// again.
void leaveOther()
{
    watch.tuneTo(services::DualWatch::Side::Main, os::nowMs());
    leaveHeard();
    otherTuned = false;
    roam::watchingOther(roamOther);
}

// The sides swapped: each side's times go with it.
void swapSideTimes()
{
    std::swap(leftAt[0], leftAt[1]);
    std::swap(detailLoggedAt[0], detailLoggedAt[1]);
}

// The sides were swapped with the receiver on the other side, or hearing
// it alongside, and the new main side's settings taken: when the
// receiver is tuned as they ask (@p tuned), what it hears goes on, now on
// the main side. True then.
bool keepSwapped(const Tuned &tuned)
{
    const bool kept = tunedNow() == tuned && receiveRefusal == nullptr && !setUpRefused;
    if (!kept) {
        if (otherTuned) {
            leaveOther();
        }
        return false;
    }
    if (otherTuned) {
        // The look and a hold for a reply go on.
        watch.relabel(services::DualWatch::Side::Main);
        otherTuned = false;
        swapSideTimes();
        roam::watchingOther(roamOther);
        heardOther = false;
        callOther = false;
    } else {
        // Heard alongside, what was one side's is the other's now.
        callOther = call.active() && !callOther;
        heardOther = speakerOpen && !heardOther;
    }
    mainRefused = false;
    if (speakerOpen) {
        ui::post(ui::Receiving{true, heardOther});
    }
    logReceiveKept();
    return true;
}

// The sides were swapped with the receiver on the main side, kept there
// by what it hears: that goes on, now on the other side. The new main
// side is set up when the receiver moves there.
void keepOnOther()
{
    watch.relabel(services::DualWatch::Side::Other);
    otherTuned = true;
    swapSideTimes();
    roam::watchingOther(!roamOther);
    heardOther = speakerOpen;
    callOther = false;
    mainRefused = false;
    if (speakerOpen) {
        ui::post(ui::Receiving{true, heardOther});
    }
    logReceiveKept();
}

void applyChannel(const UseChannel &u)
{
    wakeForCommand();
    // Sides swapped while the receiver is on the other side, or hears it
    // alongside: it may be tuned to the new main side already, and what it
    // hears there goes on.
    // A roaming other side is never taken as alongside while dual watch
    // runs, for roaming to work there; for a swap it may still be.
    const bool alongside = otherAlongside || (roamOther && !otherTuned && channelUsed && alongsideMain());
    const bool swapTuned = u.swapped && (alongside || (otherTuned && receivesAlike(otherChannel, otherSquelch, u.channel, u.squelch)));
    // Sides swapped while the receiver is on the main side, kept there by
    // a call, the time for a reply or a signal: it is tuned to the new
    // other side already, and what it hears goes on there.
    const bool heardHere = speakerOpen || call.active() || watch.held() || watchHeldBy != nullptr;
    const bool swapKept = u.swapped && !alongside && !otherTuned && watch.on() && u.dualWatch && heardHere &&
        receiveRefusal == nullptr && !setUpRefused && receivesAlike(usedChannel, usedSquelch, u.watch, u.watchSquelch);
    // What each side heard goes with it.
    const bool sidesSwap = (swapTuned && otherTuned) || swapKept;
    const Tuned tuned = tunedNow();
    const services::CarrierHold mainHold = saveCarrier[0];
    const bool mainOthers = othersCall[0];
    const logic::InboundSlot mainInbound = inbound;
    if (sidesSwap) {
        saveCarrier[0] = saveCarrier[1];
        othersCall[0] = othersCall[1];
        inbound = otherInbound;
    }
    const bool watchChanged = takeWatch(u);
    // The main side before is the other side now.
    if (sidesSwap) {
        saveCarrier[1] = mainHold;
        othersCall[1] = mainOthers;
        otherInbound = mainInbound;
    }
    const services::Channel &c = u.channel;
    // Roaming works for the main side's channel, or with dual watch for the
    // other side's when only that one roams. Roaming is told of its
    // channel when that changes; the main side's set-up below tells it of
    // the main side's.
    const bool mainRoams = c.roams();
    const bool roamOtherNow = !mainRoams && watchWanted && otherChannel.roams();
    const bool roamMoved = roamOtherNow != roamOther;
    roamOther = roamOtherNow;
    // A swap kept as tuned leaves the receiver on the new main side, one
    // kept as heard on the new other side.
    if (roamMoved) {
        roam::watchingOther((swapKept || (otherTuned && !swapTuned)) != roamOther);
    }
    // On the other side, a repeater in use set anew needs the receiver
    // tuned again: it leaves that side.
    const bool roamTold = roamOther && (roamMoved || watchChanged || roam::newZoneWaiting());
    if (roamTold) {
        roam::useChannel(otherChannel, false, u.swapped);
        roam::show(false);
    } else if (roamMoved && !mainRoams) {
        // Neither side roams now.
        roam::useChannel(c, false, false);
    }
    const bool alike = channelUsed && !roam::newZoneWaiting() && receivesAlike(usedChannel, usedSquelch, c, u.squelch);
    // A main side that receives alike needs no retune, and the receiver
    // stays where it is. When the other side changed, it comes back to the
    // main side as it was, which keeps its call and slot state; otherwise
    // the main side is set up whole below.
    const bool stayOther = otherTuned && alike && !watchChanged && !mainRefused && !roamTold;
    if (otherTuned && alike && !stayOther) {
        toMain();
    } else if (otherTuned && !alike && !swapTuned) {
        leaveOther();
    }
    if (transmitting) {
        if (callGoesOn(channelUsed, roam::newZoneWaiting(), usedChannel, c, u.chosen)) {
            keepTransmitting(c, u.squelch);
            return;
        }
        stopTransmit("channel change");
    }
    // A transmission has ended above, and battery save has woken the
    // receiver. A main side refused on its way back is set up whole.
    if (alike && !mainRefused && fm->receiving()) {
        keepReceiving(c, u.squelch);
        return;
    }
    if (!swapTuned && !swapKept) {
        othersCall[0] = false;
    }
    usedChannel = c;
    usedSquelch = u.squelch;
    channelUsed = true;
    // Kept on the other side, the receiver keeps that side's set-up.
    if (!swapKept) {
        setUpReceive(c, u.squelch);
    }
    transmitHz = c.transmitHz;
    transmitTone = c.transmitTone;
    powerLevel = c.power;
    receiveOnly = c.receiveOnly;
    transmitPermit = c.transmitPermit;
    // Kept on the other side, the receiver is there before roaming takes
    // the main side's channel, whose repeater in use waits for the main
    // side's next set-up.
    if (swapKept) {
        keepOnOther();
    }
    if (!roamOther) {
        roam::useChannel(c, u.chosen, u.swapped);
    }
    if (!swapKept && (!swapTuned || !keepSwapped(tuned))) {
        receive();
    }
    if (receiveRefusal != nullptr) {
        showReceiveRefused();
    }
    roam::show(false);
}

// The receiver on the side roaming works for, for a search or a repeater
// asked for there; a channel change waiting comes first. False when the
// other side, where roaming works, is not received now.
bool toRoamingSide()
{
    if (channelAsked.take(channelTaken)) {
        applyChannel(channelTaken);
    }
    if (!roamOther) {
        toMain();
        return true;
    }
    if (!otherTuned && watch.on()) {
        // Just woken, the receiver settles before it moves.
        while (listenPending && os::nowMs() - settlingSince < SaveSettleMs) {
            os::sleepMs(5);
        }
        watch.tuneTo(services::DualWatch::Side::Other, os::nowMs());
        tuneOther();
        lookLogged = true;
        if (otherTuned && fmChannel.digital) {
            carrierAfterMove();
        }
    }
    if (!otherTuned) {
        log::info("roam") << "the other side, where roaming works, is not received now";
        ui::post(ui::Notice{"Not roaming"});
    }
    return otherTuned;
}

// While the other side is heard, a channel change of the main side waits
// for the receiver's next move there, or for PTT, which takes it at once:
// what is heard goes on. A swap, and a change of the other side or of
// dual watch, do not wait.
bool mainChangeWaits()
{
    const bool otherHeard = (otherTuned && (speakerOpen || call.active())) || callOther;
    if (!otherHeard) {
        return false;
    }
    return channelAsked.waitingAnd([](const UseChannel &u) {
        return !u.swapped && u.dualWatch == watchWanted &&
            receivesAlike(otherChannel, otherSquelch, u.watch, u.watchSquelch);
    });
}

// Acts on the PTT key's latest state, @p action from pttKey.next().
void followPtt(logic::PttKey::Action action)
{
    switch (action) {
    case logic::PttKey::Action::None:
        return;
    case logic::PttKey::Action::Stop:
        stopTransmit("PTT released");
        return;
    case logic::PttKey::Action::Start:
        break;
    }
    wakeForCommand();
    if (!chipsReady.load()) {
        log::info("radio") << "PTT: not ready yet";
        return;
    }
    // PTT transmits on the main side only.
    toMain();
    callBy = CallBy::Key;
    startTransmit();
    callBy = CallBy::Nobody;
}

void handle(Message &message)
{
    // Every command finds the receiver awake; battery save's own messages
    // leave it as it is.
    const bool saveMessage = std::get_if<BatterySave>(&message) != nullptr ||
        std::get_if<BatterySaveStatus>(&message) != nullptr || std::get_if<DualWatchStatus>(&message) != nullptr;
    if (!saveMessage) {
        wakeForCommand();
    }
    if (logic::needsMainSide(message)) {
        // A main side's channel change that waited for the receiver comes
        // first.
        if (channelAsked.take(channelTaken)) {
            applyChannel(channelTaken);
        }
        toMain();
    }
    if (transmitting && logic::endsTransmission(message)) {
        stopTransmit("another command");
    }
    lib::visit(lib::Overload{
                   [](const Info &) { report(); },
                   [](const Restart &) { bringUp(); },
                   [](const ChipTone &t) {
                       withBaseband([&t](auto &b) {
                           const bool ok = b.playTone(t.hz, t.ms, ChipTonePercent);
                           log::info("baseband") << "tone " << t.hz << " Hz, " << t.ms << " ms: " << (ok ? "accepted" : "refused");
                       });
                   },
                   [](const SpeakerVolume &v) {
                       speakerVolume = v.step;
                       volumeRange = v.range;
                       muteClosedSpeaker();
                       withBaseband([&v](auto &b) {
                           const bool ok = b.setSpeakerVolume(v.step, v.range);
                           log::info("baseband") << "speaker volume " << v.step << ": " << (ok ? "set" : "refused");
                       });
                   },
                   [](const FmReceive &r) {
                       channelUsed = false;
                       const services::Tone receiveTone = fmChannel.receiveTone;
                       fmChannel = services::FmChannel{r.receiveHz, r.receiveHz, r.wide, {}, {}, false};
                       dmrSettings = {};
                       transmitPermit = services::TransmitPermit::Always;
                       roam::leave();
                       // Roaming takes a side again at the next channel set;
                       // the receiver is on the main side.
                       roamOther = false;
                       roam::watchingOther(false);
                       fmChannel.receiveTone = receiveTone;
                       receive();
                   },
                   [](const FmIdle &) {
                       channelUsed = false;
                       receiveRefusal = nullptr;
                       endCall("left");
                       fm->idle();
                       setSpeaker(false);
                       withBaseband([](auto &b) { b.setWorkMode(services::BasebandWorkMode::Idle); });
                       log::info("fm") << "idle";
                   },
                   [](const FmSquelch &s) {
                       channelUsed = false;
                       squelchLevel = s.level;
                       if (fm->receiving()) {
                           receive();
                       } else {
                           log::info("fm") << "squelch " << squelchLevel;
                       }
                   },
                   [](const FmStatus &) { fmStatus(); },
                   [](const PttFor &p) {
                       if (!chipsReady.load()) {
                           log::info("radio") << "PTT: not ready yet";
                           return;
                       }
                       log::info("radio") << "console PTT for " << p.ms << " ms";
                       pttReleaseAt = os::nowMs() + p.ms;
                       pttTimed = true;
                       callBy = CallBy::Console;
                       startTransmit();
                       callBy = CallBy::Nobody;
                   },
                   [](const Nudge &) {},
                   [](const FmTransmitFrequency &f) {
                       channelUsed = false;
                       transmitHz = f.hz;
                       log::info("fm") << "transmit on "
                                       << (f.hz != 0 ? mhz(f.hz).view() : std::string_view("the receive frequency"))
                                       << (f.hz != 0 ? " MHz" : "");
                   },
                   [](const FmTone &t) {
                       if (t.transmit) {
                           transmitTone = t.tone;
                           log::info("fm") << "transmit " << toneText(transmitTone).view();
                           return;
                       }
                       channelUsed = false;
                       fmChannel.receiveTone = t.tone;
                       log::info("fm") << "receive " << toneText(t.tone).view();
                       if (fm->receiving()) {
                           receive();
                       }
                   },
                   [](const FmPower &p) {
                       powerLevel = p.level;
                       log::info("fm") << "transmit power " << powerName(powerLevel);
                   },
                   [](const FmTransmitAudio &a) {
                       transmitAudio = a.route;
                       log::info("fm") << "transmit audio: " << routeName(a.route);
                   },
                   [](const FmTimeout &t) {
                       timeoutS = t.seconds;
                       log::info("fm") << "transmit timeout " << timeoutS << " s";
                   },
                   [](const DmrReceive &r) {
                       channelUsed = false;
                       fmChannel = services::FmChannel{r.receiveHz, r.receiveHz, false, {}, {}, true};
                       dmrSettings = {};
                       transmitPermit = services::TransmitPermit::Always;
                       roam::leave();
                       // Roaming takes a side again at the next channel set;
                       // the receiver is on the main side.
                       roamOther = false;
                       roam::watchingOther(false);
                       dmrSettings.colourCode = r.colourCode;
                       dmrSettings.slot = r.slot == 2 ? 2 : 1;
                       dmrRepeater = r.slot != 0;
                       // Direct: transmit where it receives. Through a
                       // repeater the input frequency comes from fm tx.
                       transmitHz = r.slot == 0 ? r.receiveHz : 0;
                       dmrReceive();
                   },
                   [](const DmrTarget &t) {
                       targetOverride = t.target;
                       if (t.target.id == 0) {
                           log::info("dmr") << "calling the channel's contact";
                       } else {
                           log::info("dmr") << "calling " << (t.target.type == services::dmr::CallType::Group ? "TG " : "private ")
                                            << t.target.id;
                       }
                   },
                   [](const DmrOwnId &o) {
                       ownIdOverride = o.id;
                       log::info("dmr") << "own ID " << o.id << (o.id == 0 ? " (the channel's)" : "");
                   },
                   [](const RoamNow &) {
                       if (toRoamingSide()) {
                           roam::searchNow();
                       }
                   },
                   [](const RoamAutomatic &r) { roam::setAutomatic(r.on); },
                   [](const RoamingSetup &r) { roam::setup(r.settings); },
                   [](const RoamStatus &) { roam::logStatus(); },
                   [](const RoamUse &r) {
                       if (toRoamingSide()) {
                           roam::use(r.position);
                       }
                   },
                   [](const RoamForget &) { roam::forget(); },
                   [](const BatterySave &s) {
                       saver.setMode(s.mode);
                       log::info("power") << "battery save " << saveModeText(saver.mode());
                   },
                   [](const BatterySaveStatus &) { saveStatus(); },
                   [](const DualWatchStatus &) { watchStatus(); },
                   [](const VoiceEnhancement &v) {
                       withBaseband([&v](auto &b) {
                           const bool ok = b.setVoiceEnhancement(v.on);
                           log::info("baseband") << "voice enhancement " << (v.on ? "on" : "off") << (ok ? "" : ": refused");
                       });
                   },
                   [](const Microphone &m) {
                       fm->setMicrophoneMuted(!m.on);
                       log::info("fm") << "microphone " << (m.on ? "on" : "muted");
                   },
                   [](const MicrophoneGain &g) {
                       const int dmrDb = services::microphone_gain::clampDigital(g.dmrDb);
                       const int fmDb = services::microphone_gain::clampFm(g.fmDb);
                       fm->setMicrophoneGain(fmDb);
                       withBaseband([&](auto &b) { b.setMicrophoneGain(dmrDb, fmDb); });
                       log::info("radio") << "microphone gain: DMR +" << dmrDb << " dB, FM +" << fmDb << " dB";
                   },
                   [](const ChipCommand &c) {
                       bool known = false;
                       if (c.chip == ChipCommand::Chip::Fm) {
                           known = fm->debugCommand(c.text.view());
                       } else {
                           withBaseband([&](auto &b) { known = b.debugCommand(c.text.view()); });
                       }
                       if (!known) {
                           log::info("console") << "unknown command";
                       }
                   },
                   [](const GpsPower &g) {
                       fm->setGpsPower(g.on);
                       log::info("gps") << "receiver power " << (g.on ? "on" : "off");
                       gps::post(gps::Supply{g.on});
                   },
               },
        message);
    // A command does not end the cycle: the receiver gets a whole look
    // after it, then cycles on.
    if (!saveMessage) {
        saver.lookFrom(os::nowMs());
    }
}

// Switched off, the radio takes only a GPS supply switch-off.
void takeWhileOff(const Message &m)
{
    if (!logic::takenWhileOff(m)) {
        return;
    }
    fm->setGpsPower(false);
    log::info("gps") << "receiver power off";
    gps::post(gps::Supply{false});
}

// Ends any transmission and puts the chips into their lowest-power state;
// from then on the radio takes no command that reaches them but a GPS
// supply switch-off. Only a restart brings it back.
[[gnu::noinline]] void switchOffForGood()
{
    // A receiver battery save put to sleep wakes to be switched off; the
    // cycle is not stepped again.
    if (fm->receiverAsleep()) {
        fm->wakeReceiver();
    }
    pttTimed = false;
    stopTransmit("switching off");
    endCall("switched off");
    setSpeaker(false);
    fm->switchOff();
    bool basebandOff = true;
    withBaseband([&basebandOff](auto &b) { basebandOff = b.switchOff(); });
    chipsReady.store(false);
    channelUsed = false;
    forgetHeard();
    showCarrier(false);
    log::info("radio") << "switched off: receiver and transmitter off, PTT ignored"
                       << (basebandOff ? "" : "; the baseband did not take its low-power mode");
    for (std::size_t i = 0; i < deferredCount; ++i) {
        takeWhileOff(deferred[i]);
    }
    deferredCount = 0;
    while (!os::stopRequested()) {
        Message m;
        if (inbox.receive(m, IdleWaitMs)) {
            takeWhileOff(m);
        }
    }
}

void radioMain(void *)
{
    startFm();
    bringUp();
    os::Ticks lastPoll = os::nowMs();
    while (!os::stopRequested()) {
        const bool busy = fm->receiving() || transmitting;
        os::Ticks wait = busy ? FmPollMs : IdleWaitMs;
        if (saver.asleep()) {
            const auto left = static_cast<std::int32_t>(saver.nextChangeMs() - os::nowMs());
            wait = left > 0 ? static_cast<os::Ticks>(left) : 0;
        }
        Message m;
        bool got = false;
        if (deferredCount > 0) {
            m = deferred[0];
            std::move(deferred + 1, deferred + deferredCount, deferred);
            --deferredCount;
            got = true;
        } else {
            got = inbox.receive(m, wait);
        }
        // A nudge is cleared before the state it points at is read: a change
        // made from here on posts a new one.
        if (got && std::holds_alternative<Nudge>(m)) {
            nudged.store(false);
        }
        if (offAsked.load()) {
            if (got) {
                takeWhileOff(m);
            }
            switchOffForGood();
            return;
        }
        // The channel asked for before the message: what the UI posts
        // after a channel change finds that channel in use.
        if (!mainChangeWaits() && channelAsked.take(channelTaken)) {
            applyChannel(channelTaken);
        }
        if (got) {
            handle(m);
        }
        // The UI asks for the channel shown before it presses PTT: one asked
        // for since the channel above was taken is taken before a press, so
        // that the call goes out on the channel shown, not the previous one.
        const logic::PttKey::Action ptt = pttKey.next();
        if (ptt == logic::PttKey::Action::Start && channelAsked.take(channelTaken)) {
            applyChannel(channelTaken);
        }
        followPtt(ptt);
        if (pttTimed && static_cast<std::int32_t>(os::nowMs() - pttReleaseAt) >= 0) {
            pttTimed = false;
            stopTransmit("console PTT time");
        }
        // Roaming holds back for a call for this radio and for its own
        // transmission, not for a call for others.
        // With roaming on the other side, only calls heard there count.
        const bool roamCall = roamOther ? call.active() && otherTuned : call.active() || transmitting;
        if (roamCall) {
            roam::callHeard();
        } else if ((callIgnored || otherSlotCall) && (!roamOther || otherTuned)) {
            roam::otherCall();
        }
        roam::step(watch.on());
        restartIfRefusing();
        if (transmitting && timeoutS != 0 && os::nowMs() - transmitStarted >= static_cast<os::Ticks>(timeoutS) * 1000) {
            stopTransmit("timeout");
        }
        if (fm->receiving() && os::nowMs() - lastPoll >= FmPollMs) {
            lastPoll = os::nowMs();
            if (fmChannel.digital) {
                pollDmr();
            } else {
                pollFm();
            }
            fm->keepLocked();
        }
        // After the poll, so a look's last reports count before it ends.
        receiverStep();
        // A level only from a signal: the DMR carrier, or the FM carrier
        // the squelch heard; never the noise between signals.
        const bool signal = fmChannel.digital ? carrierHeard : carrierGate.heard();
        if (fm->receiving() && signal && !otherTuned && os::nowMs() - lastSignalRead >= SignalEveryMs &&
            os::nowMs() - settlingSince >= SaveSettleMs) {
            lastSignalRead = os::nowMs();
            signalDbm.store(fm->status().rssiDbm);
            signalAt.store(lastSignalRead);
        }
    }
}

} // namespace internal

using namespace internal;

void start(board::Fm &f, board::Baseband *b)
{
    fm = &f;
    baseband = b;
    radioTask.start("radio", 7, radioMain, nullptr);
}

SignalLevel signalLevel()
{
    SignalLevel l;
    l.atMs = signalAt.load();
    l.known = l.atMs != 0;
    l.dbm = signalDbm.load();
    return l;
}
void setReceiveGroups(std::span<const std::uint32_t> ids, bool otherSide)
{
    const std::size_t list = otherSide ? 1 : 0;
    groupsLock.lock();
    receiveGroupCount[list] = std::min(ids.size(), std::size(receiveGroupIds[list]));
    std::copy_n(ids.begin(), receiveGroupCount[list], receiveGroupIds[list]);
    groupsLock.unlock();
}

Activity activity()
{
    return airActivity.load();
}

bool carrier()
{
    return carrierShown.load();
}

bool speakerOn()
{
    return speakerShown.load();
}

void setWatchLog(bool on)
{
    watchLog.store(on, std::memory_order_relaxed);
}

void setLevelLog(bool on)
{
    levelLog.store(on, std::memory_order_relaxed);
}

bool ready()
{
    return chipsReady.load();
}

bool post(const Message &message)
{
    return fm != nullptr && inbox.send(message);
}

namespace {

// Wakes the radio task to look at the PTT key and the channel. A nudge
// that finds the inbox full is not needed: the task looks on every turn.
void nudge()
{
    if (fm != nullptr && !nudged.exchange(true) && !inbox.send(Nudge{})) {
        nudged.store(false);
    }
}

} // namespace

void setPtt(bool down)
{
    if (down) {
        pttKey.press();
    } else {
        pttKey.release();
    }
    nudge();
}

void switchOff()
{
    offAsked.store(true);
    nudge();
}

void useChannel(const UseChannel &use)
{
    // A settings change posted before a chosen channel was taken keeps it
    // chosen, so the channel still starts on its own repeater.
    // So does a swap of the dual watch's sides, until a channel is chosen;
    // two swaps swap nothing.
    channelAsked.set(use, [](UseChannel &waiting, const UseChannel &next) {
        const bool chosen = waiting.chosen || next.chosen;
        const bool swapped = waiting.swapped != next.swapped && !next.chosen;
        waiting = next;
        waiting.chosen = chosen;
        waiting.swapped = swapped;
    });
    nudge();
}

} // namespace dmm::app::radio
