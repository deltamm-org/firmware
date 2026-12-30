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
// The receive group list's talkgroups, set by the UI task.
os::Mutex groupsLock;
std::uint32_t receiveGroupIds[services::CodeplugSource::MaxReceiveGroups];
std::size_t receiveGroupCount = 0;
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
// The repeater's inbound channel on the channel's slot.
logic::InboundSlot inbound;
services::BatterySaver saver;
// Battery save: the receiver stays awake this long after the speaker
// closes, so a reply is not missed.
constexpr os::Ticks SaveHoldMs = 2200;
// A carrier that does not open the speaker keeps the receiver awake this
// long in each look: on FM, for a tone detector to lock; on DMR, twice a
// voice superframe, for the slot timing to be found.
constexpr os::Ticks SaveFmCarrierMs = 2200;
constexpr os::Ticks SaveDmrCarrierMs = 720;
services::CarrierHold saveCarrier;
// A direct DMR signal is on the air in bursts, one in each 60 ms frame,
// too short for the squelch gate. On a direct channel the receiver's
// carrier read in two frames in a row counts as heard while it lasts; a
// single read only lets the look go on for a frame.
constexpr os::Ticks DmrFrameMs = 60;
constexpr os::Ticks DmrBurstRepeatMs = DmrFrameMs / 2;
bool dmrBurstSeen = false;
os::Ticks dmrBurstFrom = 0;
os::Ticks dmrBurstAt = 0;
// What kept the receiver awake at the last step, for the status.
const char *saveAwakeFor = nullptr;
// At most this many events from before a sleep are dropped at the wake.
constexpr int MaxStaleEvents = 32;
// When battery save last woke the receiver. Levels read sooner than
// SaveSettleMs after it may not have settled.
os::Ticks saveWokeAt = 0;
constexpr os::Ticks SaveSettleMs = 40;
// The digital reception waits to listen again until the woken receiver
// has settled.
bool listenPending = false;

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
// a roaming check elsewhere shows nothing.
void showCarrier(bool heard)
{
    carrierShown.store(roam::home() && heard);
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
const char *keyTransmitter(const services::FmChannel &channel)
{
    audio::setTransmitting(true);
    return fm->transmit(channel, powerLevel);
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
    if (!open) {
        saver.holdFor(os::nowMs(), SaveHoldMs);
    }
    ui::post(ui::Receiving{open});
    // On FM the baseband passes audio only while told of a carrier; on DMR
    // it does its own carrier detection.
    if (!fmChannel.digital) {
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

// The baseband's analog FM mode for the current channel, receiving.
void basebandAnalogReceive()
{
    withBaseband([](auto &b) {
        const bool ok = b.setAnalog(fmChannel.wide) && b.setWorkMode(services::BasebandWorkMode::Receive) &&
            b.setCarrier(speakerOpen);
        if (!ok) {
            channelUsed = false;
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
    channelUsed = false;
    fm->idle();
    setSpeaker(false);
    showCarrier(false);
    withBaseband([](auto &b) { b.stopReceiving(); });
    logReceiveRefused(problem);
}

[[gnu::noinline]] void logReceiving()
{
    log::info("fm") << "receiving " << mhz(fmChannel.receiveHz).view() << " MHz, " << (fmChannel.wide ? "25" : "12.5")
                    << " kHz, squelch " << squelchLevel
                    << (toneSquelch() ? ", opens on " : ", opens on the carrier")
                    << (toneSquelch() ? toneText(fmChannel.receiveTone).view() : std::string_view());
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
    const char *problem = fm->receive(fmChannel, level);
    saver.lookFrom(os::nowMs());
    saveCarrier.reset();
    carrierGate.reset();
    carrierGate.setForcedOpen(squelchLevel == 0);
    toneGate.reset();
    const bool dcs = fmChannel.receiveTone.kind == services::Tone::Kind::Dcs;
    toneGate.setCounts(ToneOpenPolls, dcs ? DcsClosePolls : CtcssClosePolls);
    if (problem != nullptr) {
        refuseReceive(problem);
        return;
    }
    receiveRefusal = nullptr;
    basebandAnalogReceive();
    // The look starts once the baseband listens too.
    saver.lookFrom(os::nowMs());
    logReceiving();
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

// Whether a call is for this radio: to the channel's or chosen
// talkgroup, one in the receive group list, its own ID or everyone. With
// no talkgroup or ID set at all (console listening) every call is heard.
[[gnu::noinline]] bool forUs(const services::dmr::FullLc &lc)
{
    using services::dmr::CallType;
    const std::uint32_t ownId = ownDmrId();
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
    if (talkgroup(dmrSettings.contact) || talkgroup(targetOverride)) {
        return true;
    }
    groupsLock.lock();
    const std::size_t groups = receiveGroupCount;
    const bool listed = std::find(receiveGroupIds, receiveGroupIds + groups, lc.destination) != receiveGroupIds + groups;
    groupsLock.unlock();
    return listed || (dmrSettings.contact.id == 0 && targetOverride.id == 0 && groups == 0);
}

// Who PTT calls: the console's target when set, else the channel's.
services::dmr::Target callTarget()
{
    return targetOverride.id != 0 ? targetOverride : dmrSettings.contact;
}

void endCall(const char *why)
{
    // The gap between overs counts from the call's end, also when it ends
    // without a terminator; a call for others leaves none.
    if (call.active()) {
        roam::callHeard();
    }
    callIgnored = false;
    if (!call.active()) {
        return;
    }
    logCallEnd(why, call.lengthMs(os::nowMs()));
    call.end();
    ui::post(ui::DmrCall{false, false, 0, 0});
    setSpeaker(false);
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

// Nothing heard on the DMR reception yet: the carrier, the repeater's
// timing and its inbound channel are reported afresh.
void forgetHeard()
{
    carrierHeard = false;
    timingFound = false;
    updateActivity();
    timingSeen = false;
    inbound.reset();
    burstColourCode = NoColourCode;
    listenAfreshDue = false;
}

// The baseband reports a call's bursts again only once it looks afresh:
// after the call's slot lost its sync, it stops and looks again at once,
// so a call that goes on comes back within its hold. One that lost its
// set-up gets it anew.
void listenAfresh()
{
    withBaseband([](auto &b) {
        if (!b.info().running) {
            return;
        }
        b.stopListening();
        if (b.listenAgain()) {
            log::debug("dmr") << "listening afresh after the lost sync";
            return;
        }
        forgetHeard();
        const bool setUp = b.setDigital(dmrSettings, fmChannel.receiveHz, dmrTransmitHz(), dmrRepeater);
        log::warning("dmr") << "listening " << (setUp ? "set up anew" : "not restarted") << " after the lost sync";
    });
    digitalSince = os::nowMs();
}

// The fresh look a lost sync asked for, if one is due.
void listenAfreshIfDue()
{
    if (listenAfreshDue) {
        listenAfreshDue = false;
        listenAfresh();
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
    const char *problem = fm->receive(fmChannel, 1);
    saver.lookFrom(os::nowMs());
    saveCarrier.reset();
    carrierGate.reset();
    toneGate.reset();
    dmrBurstSeen = false;
    if (problem != nullptr) {
        refuseReceive(problem);
        return;
    }
    receiveRefusal = nullptr;
    bool ok = !HasBaseband;
    withBaseband([&ok](auto &b) { ok = b.setDigital(dmrSettings, fmChannel.receiveHz, dmrTransmitHz(), dmrRepeater); });
    digitalSince = os::nowMs();
    // The look starts once the baseband listens too.
    saver.lookFrom(digitalSince);
    if (!ok) {
        channelUsed = false;
    }
    logDmrReceiving(ok);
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
    if (fmChannel.digital) {
        dmrReceive();
    } else {
        endCall("left");
        fmReceive();
    }
}

void onDmrEvent(const services::dmr::Event &e)
{
    using Kind = services::dmr::Event::Kind;
    using services::dmr::DataType;
    switch (e.kind) {
    case Kind::SlotFound:
        roam::slotTiming();
        // Before the timing is verified, the slot numbers may still be the
        // wrong way round.
        if (e.baseStation && (timingFound || e.verified) && e.nextSlot == dmrSettings.slot) {
            inbound.report(e.inboundBusy);
        }
        log::debug("dmr") << "timing: " << (e.baseStation ? "repeater" : "direct") << (e.verified ? ", verified" : "")
                          << (e.inverted ? ", inverted" : "") << (e.inboundBusy ? ", busy" : "") << ", next slot "
                          << e.nextSlot;
        if (!timingFound && e.verified) {
            timingFound = true;
            updateActivity();
            const int dbm = fm->status().rssiDbm;
            roam::level(dbm);
            log::info("dmr") << (e.baseStation ? "repeater" : "direct") << " timing found, " << dbm << " dBm"
                             << (e.inboundBusy ? ", inbound busy" : "");
        } else if (!timingFound && !timingSeen) {
            timingSeen = true;
            log::info("dmr") << (e.baseStation ? "repeater" : "direct") << " timing seen, not yet verified";
        }
        break;
    case Kind::Burst: {
        burstColourCode = e.colourCode;
        roam::burst(e.colourCode, e.voice || e.type != DataType::Idle, fm->status().rssiDbm);
        const bool lcBurst = e.voice || e.type == DataType::VoiceLcHeader || e.type == DataType::TerminatorWithLc;
        const auto lc = lcBurst ? services::dmr::FullLc::decode(e.payload()) : std::nullopt;
        // Idle bursts repeat the same fill; the first of each transmission
        // is enough for the log.
        if (e.type != DataType::Idle || !idleLogged) {
            idleLogged = idleLogged || e.type == DataType::Idle;
            lib::StaticString<40> bytes;
            for (std::size_t i = 0; i < e.length; ++i) {
                bytes << lib::hex(e.data[i], 2);
            }
            log::debug("dmr") << "burst " << lib::hex(e.raw, 2) << ", colour code " << e.colourCode << ", "
                              << fm->status().rssiDbm << " dBm: " << bytes.view();
        }
        // Anything but the repeater's idle fill and a call's end is someone
        // on the air, decoded or not: our hang time is over.
        if (e.voice || (e.type != DataType::Idle && e.type != DataType::TerminatorWithLc)) {
            inbound.otherCallHeard();
        }
        // Only the channel's colour code carries calls for us; a weak
        // burst can also come with a wrong one.
        if (!lc || e.colourCode != dmrSettings.colourCode) {
            break;
        }
        if (!e.voice && e.type == DataType::TerminatorWithLc) {
            // The hang time after a call for us is kept for our reply.
            if (call.active()) {
                inbound.ourCallEnded(logic::replyTo(*lc));
            }
            endCall("ended");
            break;
        }
        // Other link control (talker alias, position) carries no caller.
        if (!lc->groupCall() && !lc->privateCall()) {
            break;
        }
        // Overs can follow each other without a terminator heard between
        // them: a new caller or target is a new call.
        if (call.active() && !call.same(lc->source, lc->destination)) {
            endCall("ended");
        }
        // A burst of the call in progress carries it on and ends a hold.
        if (call.active()) {
            const os::Ticks gap = call.heldMs(os::nowMs());
            if (call.heard()) {
                logCallGap("back after being held for ", gap);
            }
            break;
        }
        if (!forUs(*lc)) {
            if (!callIgnored) {
                callIgnored = true;
                log::info("dmr") << "call from " << lc->source << " to " << lc->destination << ": not for us";
            }
            break;
        }
        call.start(lc->source, lc->destination, os::nowMs());
        log::info("dmr") << (lc->groupCall() ? "group call" : lc->privateCall() ? "private call"
                                                                                : "call")
                         << " from "
                         << lc->source << " to " << lc->destination << ", colour code " << e.colourCode
                         << (lc->emergency() ? ", emergency" : "");
        ui::post(ui::DmrCall{true, lc->groupCall(), lc->source, lc->destination});
        setSpeaker(true);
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
            inbound.reset();
        }
        if (callHeard && ownSlot) {
            holdCall();
            listenAfreshDue = true;
            break;
        }
        // A slot without a call: its timing is searched for again.
        withBaseband([&e](auto &b) {
            if (!b.searchSlot(e.slot)) {
                log::debug("dmr") << "slot " << e.slot << " search not taken";
            }
        });
        break;
    }
    case Kind::CarrierFound:
        idleLogged = false;
        carrierHeard = true;
        [[fallthrough]];
    case Kind::CarrierLost:
        log::debug("dmr") << (e.kind == Kind::CarrierFound ? "carrier found" : "carrier lost");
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
    const bool looking = saver.active() && !timingFound && !call.active();
    if (os::nowMs() - carrierPolled >= (looking ? FmPollMs : DmrCarrierPollMs)) {
        carrierPolled = os::nowMs();
        const services::FmReceiveStatus s = fm->status();
        carrierGate.update(s.carrier);
        showCarrier(carrierGate.heard());
        if (s.carrier && !dmrRepeater && carrierPolled - saveWokeAt >= SaveSettleMs) {
            if (!dmrBurstSeen || carrierPolled - dmrBurstAt >= DmrFrameMs) {
                dmrBurstFrom = carrierPolled;
            }
            dmrBurstSeen = true;
            dmrBurstAt = carrierPolled;
        }
        if (os::nowMs() - saveWokeAt >= SaveSettleMs) {
            noteLevel(s.rssiDbm);
            if (!carrierHeard) {
                roam::quiet(s.rssiDbm);
            }
        }
    }
    withBaseband([](auto &b) {
        services::dmr::Event e;
        for (int i = 0; i < 8 && b.nextEvent(e); ++i) {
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
    return !transmitting && !call.active() && deferredCount == 0 && !pttKey.changed() && !channelAsked.waiting() &&
        (fm->receiving() || receiveRefusal != nullptr);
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
            if (roam::channel()) {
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
    if (c.analog()) {
        fmChannel.transmitHz = c.transmitHz;
        fmChannel.transmitTone = c.transmitTone;
        transmitHz = c.transmitHz;
        dmrSettings = c.dmr;
    }
    transmitTone = c.transmitTone;
    powerLevel = c.power;
    receiveOnly = c.receiveOnly;
    transmitPermit = c.transmitPermit;
    squelchLevel = squelch;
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
    fmChannel.receiveHz = receiveHz;
    fmChannel.transmitHz = transmitHzIn;
    dmrSettings.colourCode = colourCode;
    transmitHz = fmChannel.transmitHz;
    dmrRepeater = fmChannel.receiveHz != fmChannel.transmitHz;
}

std::uint32_t tunedHz()
{
    return fmChannel.receiveHz;
}

std::uint8_t tunedColourCode()
{
    return dmrSettings.colourCode;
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
    if (!h.cut && awaitCarrier(carrierMs) && awaitDmrEvent(services::dmr::Event::Kind::SlotFound, timingMs)) {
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
    // Nothing is sent on a receive-only channel: a search there only
    // listens.
    if (receiveOnly) {
        problem = "the channel is receive only";
        logWakeNotSent(problem);
        return Wake::Refused;
    }
    services::FmChannel wake = callChannel();
    wake.continuous = true;
    const std::uint32_t id = ownDmrId();
    bool answered = false;
    withBaseband([&](auto &b) {
        for (int t = 0; t < tries && !answered && !carrierHeard && !setUpCancelled(); ++t) {
            problem = keyTransmitter(wake);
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
    dropStaleReports(StaleMs);
    carrierOnAir();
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
        } else if (roam::channel()) {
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
    // Just woken from battery save, the squelch has not had a look yet:
    // the channel counts as quiet only once it had.
    while (os::nowMs() - saveWokeAt < services::BatterySaver::LookMs) {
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
    // A reply may follow: the gap between overs counts from here.
    roam::callHeard();
    power::release(power::AwakeReason::Transmit);
    showTransmitting(false);
    log::info("fm") << "transmit off (" << why << ") after " << (os::nowMs() - transmitStarted) / 100 / 10 << "."
                    << (os::nowMs() - transmitStarted) / 100 % 10 << " s";
    receive();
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
        saveWokeAt = os::nowMs();
    }
    listenPending = false;
    // The restarted chip knows nothing of the timing or call found before.
    if (fmChannel.digital) {
        endCall("restarted");
        forgetHeard();
        saveCarrier.reset();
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

// What keeps the receiver awake in battery save now, or nullptr: an open
// speaker; a burst of roaming passes; on DMR slot timing or any call, and
// timing not verified yet or a call for others while their carrier lasts;
// a carrier, debounced (on DMR also the baseband's carrier report, a
// timing seen or direct bursts), for a while from when it is first
// heard; a squelch or tone gate counting up to open, or a direct burst
// waiting for the next frame.
const char *saveSignal()
{
    const bool digital = fmChannel.digital;
    const os::Ticks now = os::nowMs();
    const bool burstNow = digital && dmrBurstSeen && now - dmrBurstAt < DmrFrameMs;
    const bool burst = burstNow && dmrBurstAt - dmrBurstFrom >= DmrBurstRepeatMs;
    const bool carrier = carrierGate.heard() || (digital && (carrierHeard || burst));
    // The hold follows the carrier all the time, also while something
    // else keeps the receiver awake.
    const os::Ticks window = digital ? SaveDmrCarrierMs : SaveFmCarrierMs;
    const bool carrierHolds = saveCarrier.update(now, carrier || (digital && timingSeen), window);
    if (speakerOpen) {
        return "speaker";
    }
    if (roam::inBurst()) {
        return "roaming";
    }
    if (digital && timingFound) {
        return "timing";
    }
    if (digital && call.active()) {
        return "call";
    }
    if (digital && callIgnored && carrier) {
        return "call for others";
    }
    if (digital && timingSeen && carrier) {
        return "timing unverified";
    }
    if (carrierHolds) {
        return "carrier";
    }
    // A burst still waiting for the next frame; once it came, the carrier
    // holds only its window.
    if (carrierGate.rising() || (!digital && toneGate.rising()) || (burstNow && !burst)) {
        return "squelch";
    }
    return nullptr;
}

void saveSleep()
{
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
    saveCarrier.reset();
    showCarrier(false);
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
    saveWokeAt = os::nowMs();
    listenPending = fmChannel.digital;
}

// Has the digital reception listen again SaveSettleMs after the wake: told
// sooner, the baseband takes the settling receiver's output for a signal.
void listenWhenSettled()
{
    if (!listenPending || os::nowMs() - saveWokeAt < SaveSettleMs) {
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

// Sleeps or wakes the receiver as battery save asks.
void saveStep()
{
    const bool receiverOn = !transmitting && (fm->receiving() || fm->receiverAsleep());
    const bool wasActive = saver.active();
    // The display does not concern the receiver: a lit screen does not
    // keep it awake.
    const os::Ticks idle = power::idleForMs(power::AwakeReason::Display);
    saveAwakeFor = receiverOn ? saveSignal() : nullptr;
    switch (saver.update(os::nowMs(), idle, receiverOn, saveAwakeFor != nullptr)) {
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

// Every command finds the receiver awake. It does not end the cycle: the
// receiver gets a whole look after it, then cycles on.
void wakeForCommand()
{
    saveWake();
    saver.lookFrom(os::nowMs());
}

void applyChannel(const UseChannel &u)
{
    wakeForCommand();
    const services::Channel &c = u.channel;
    if (transmitting) {
        if (callGoesOn(channelUsed, roam::newZoneWaiting(), usedChannel, c, u.chosen)) {
            keepTransmitting(c, u.squelch);
            return;
        }
        stopTransmit("channel change");
    }
    // A transmission has ended above, and battery save has woken the
    // receiver.
    if (channelUsed && fm->receiving() && !roam::newZoneWaiting() &&
        receivesAlike(usedChannel, usedSquelch, c, u.squelch)) {
        keepReceiving(c, u.squelch);
        return;
    }
    usedChannel = c;
    usedSquelch = u.squelch;
    channelUsed = true;
    const bool toneSquelch = services::opensOnTone(c.squelchMode) && c.analog();
    fmChannel = services::FmChannel{c.receiveHz, c.transmitHz, c.wide && c.analog(),
        toneSquelch ? c.receiveTone : services::Tone{}, c.analog() ? c.transmitTone : services::Tone{}, c.digital()};
    dmrSettings = c.dmr;
    dmrRepeater = !c.direct();
    transmitHz = c.transmitHz;
    transmitTone = c.transmitTone;
    powerLevel = c.power;
    receiveOnly = c.receiveOnly;
    transmitPermit = c.transmitPermit;
    squelchLevel = u.squelch;
    roam::useChannel(c, u.chosen);
    receive();
    if (receiveRefusal != nullptr) {
        showReceiveRefused();
    }
    roam::show(false);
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
    callBy = CallBy::Key;
    startTransmit();
    callBy = CallBy::Nobody;
}

void handle(Message &message)
{
    // Every command finds the receiver awake; battery save's own messages
    // leave it as it is.
    const bool saveMessage =
        std::get_if<BatterySave>(&message) != nullptr || std::get_if<BatterySaveStatus>(&message) != nullptr;
    if (!saveMessage) {
        wakeForCommand();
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
                   [](const RoamNow &) { roam::searchNow(); },
                   [](const RoamAutomatic &r) { roam::setAutomatic(r.on); },
                   [](const RoamingSetup &r) { roam::setup(r.settings); },
                   [](const RoamStatus &) { roam::logStatus(); },
                   [](const RoamUse &r) { roam::use(r.position); },
                   [](const RoamForget &) { roam::forget(); },
                   [](const BatterySave &s) {
                       saver.setMode(s.mode);
                       log::info("power") << "battery save " << saveModeText(saver.mode());
                   },
                   [](const BatterySaveStatus &) { saveStatus(); },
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
        if (channelAsked.take(channelTaken)) {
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
        if (call.active() || transmitting) {
            roam::callHeard();
        } else if (callIgnored) {
            roam::otherCall();
        }
        roam::step();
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
        saveStep();
        // A level only from a signal: the DMR carrier, or the FM carrier
        // the squelch heard; never the noise between signals.
        const bool signal = fmChannel.digital ? carrierHeard : carrierGate.heard();
        if (fm->receiving() && signal && os::nowMs() - lastSignalRead >= SignalEveryMs &&
            os::nowMs() - saveWokeAt >= SaveSettleMs) {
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
void setReceiveGroups(std::span<const std::uint32_t> ids)
{
    groupsLock.lock();
    receiveGroupCount = std::min(ids.size(), std::size(receiveGroupIds));
    std::copy_n(ids.begin(), receiveGroupCount, receiveGroupIds);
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
    channelAsked.set(use, [](UseChannel &waiting, const UseChannel &next) {
        const bool chosen = waiting.chosen || next.chosen;
        waiting = next;
        waiting.chosen = chosen;
    });
    nudge();
}

} // namespace dmm::app::radio
