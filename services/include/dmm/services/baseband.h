// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Tommi Tauriainen

#pragma once

#include "dmm/services/dmr.h"
#include "dmm/services/power_level.h"
#include "dmm/services/volume_range.h"

#include <concepts>
#include <cstdint>
#include <string_view>

namespace dmm::services {

struct BasebandInfo
{
    bool running = false;
    /// Why it is not running, for the log; nullptr while running.
    const char *problem = nullptr;
    char product[16] = {};
    char hardware[16] = {};
    char software[16] = {};
    /// The chip's "data waiting" line, read when info() is called.
    bool dataWaiting = false;
    /// Commands in a row the chip did not take.
    int refusedInRow = 0;
};

/// Speaker volume steps: 0 = muted, 1..SpeakerVolumeSteps = quietest to
/// loudest.
inline constexpr int SpeakerVolumeSteps = 15;

enum class BasebandWorkMode : std::uint8_t
{
    Idle,
    Receive,
    Transmit,
};

/// The radio's baseband processor and the audio path behind it (codec,
/// speaker). Optional: the board names the type (dmm/board/parts.h), or
/// NoBaseband. Used by the radio task only.
///
/// - start(): powers the chip up, loads it and sets up the analog audio
///   path. Takes a few seconds. info(): how it went.
/// - running(): true from a start() that succeeded until the next start()
///   or switchOff(); reads no hardware.
/// - setSpeakerVolume(step, range): 0..SpeakerVolumeSteps, within range.
/// - muteSpeaker(muted): silences the receive audio without changing the
///   volume, or lets it through again. Kept across restarts. False unless
///   the chip runs and took it.
/// - playTone(hz, ms, percent): a tone on the speaker path at @p percent
///   of full scale.
/// - setAnalog(wide): analog FM; the chip filters and levels the audio in
///   both directions, with pre- and de-emphasis, for a wide or narrow
///   channel, at the radio's calibrated levels. False without a
///   calibration.
/// - setVoiceEnhancement(on): shapes the transmitted voice with the
///   radio's equalizer, or leaves it flat. Kept across restarts.
/// - setWorkMode(mode).
/// - setCarrier(present): in analog mode the chip passes receive audio
///   only while told a carrier is present.
/// - stopReceiving(): ends any reception, analog or digital, and idles,
///   giving the chip as long to take it as before a transmission. False
///   if the chip did not take it; a refused step is logged.
/// - setMicrophone(on): connects the microphone for transmit, or
///   disconnects it and restores the receive levels.
/// - setMicrophoneGain(digitalDb, analogDb): the microphone gain in dB
///   (microphone_gain) on digital and on analog channels, from the next
///   time the microphone is connected. Kept across restarts.
/// - setDigital(settings, receiveHz, transmitHz, repeater): DMR on the
///   channel's colour code, at the radio's calibrated levels for the
///   channel's frequencies, receiving the channel's slot through a
///   repeater, or both slots direct. False if the chip did not take it.
///   The new reception starts with no carrier heard: the events still
///   queued from before are dropped, and a carrier on the new frequency
///   is reported afresh.
/// - nextEvent(event): the next thing heard on a digital channel; false
///   when there is none.
/// - searchSlot(slot): after the timing of @p slot (1 or 2) was lost, looks
///   for it again, keeping the rest of the digital reception as it is.
/// - stopListening(): before the receiver sleeps, has the digital
///   reception stop looking for a carrier, keeping its set-up; a sleeping
///   receiver can pass for one. Also before it looks afresh. False unless
///   a digital reception is set up and the chip took it.
/// - listenAgain(): after the receiver slept, or after stopListening(),
///   has the digital reception look for a carrier and the slots' timing
///   again, keeping its set-up. False unless a digital reception is set up
///   and the chip took it.
/// - rest(audioOn): while the receiver sleeps, puts the chip into a
///   low-power idle with its audio path off, or kept powered with
///   @p audioOn: switching the path is heard in a speaker amplifier that
///   is on. The chip keeps its set-up, a digital reception's included;
///   the next command wakes it, and listenAgain() has a digital reception
///   receive again. False unless the chip runs.
/// - wake(): after the receiver slept, wakes a rested chip with its audio
///   path, for an FM channel's audio; one awake is left as it is. False
///   unless the chip runs and took the wake.
/// - startDigitalCall(settings, lc, transmitHz, timed, level): transmits
///   the call's header, then voice from the microphone; with @p timed (a
///   repeater's timing just received) in the channel's slot on that
///   timing, else on the chip's own. @p level: the transmit power level,
///   which decides how early the slot line leads each slot, to match how
///   the amplifier is keyed at that level. The caller keys the RF path.
///   False if the chip did not take it.
/// - endDigitalCall(settings, lc): sends the call's terminator; the
///   AllSent event follows once it has gone out.
/// - wakeRepeater(settings, source): sends the control blocks that wake
///   an idle repeater; the AllSent event follows once they have gone out.
/// - switchOff(): for the radio's off state: receiving and transmitting
///   end, and the chip and the audio path behind it go into a low-power
///   state. Only start() brings them back; every other command but
///   debugCommand() is refused until then. False if the chip was not
///   running or did not take it.
/// - debugCommand(text), debugHelp(): the chip's own console commands, for
///   experiments; results go to the log, also when start() failed. False
///   if @p text is none of them.
template <class T>
concept Baseband = requires(T &bb, const T &state, int step, std::uint16_t hz, std::uint16_t ms, int percent, bool on,
    BasebandWorkMode mode, std::string_view text, const dmr::ChannelSettings &dmrSettings, std::uint32_t receiveHz,
    dmr::Event &event, const dmr::FullLc &lc, PowerLevel level, int db) {
    { bb.start() } -> std::same_as<bool>;
    { bb.info() } -> std::same_as<BasebandInfo>;
    { state.running() } -> std::same_as<bool>;
    { bb.setSpeakerVolume(step, VolumeRange::AllRound) } -> std::same_as<bool>;
    { bb.muteSpeaker(on) } -> std::same_as<bool>;
    { bb.playTone(hz, ms, percent) } -> std::same_as<bool>;
    { bb.setAnalog(on) } -> std::same_as<bool>;
    { bb.setWorkMode(mode) } -> std::same_as<bool>;
    { bb.setVoiceEnhancement(on) } -> std::same_as<bool>;
    { bb.setCarrier(on) } -> std::same_as<bool>;
    { bb.stopReceiving() } -> std::same_as<bool>;
    { bb.setMicrophone(on) } -> std::same_as<bool>;
    bb.setMicrophoneGain(db, db);
    { bb.setDigital(dmrSettings, receiveHz, receiveHz, on) } -> std::same_as<bool>;
    { bb.nextEvent(event) } -> std::same_as<bool>;
    { bb.searchSlot(step) } -> std::same_as<bool>;
    { bb.stopListening() } -> std::same_as<bool>;
    { bb.listenAgain() } -> std::same_as<bool>;
    { bb.rest(on) } -> std::same_as<bool>;
    { bb.wake() } -> std::same_as<bool>;
    { bb.startDigitalCall(dmrSettings, lc, receiveHz, on, level) } -> std::same_as<bool>;
    { bb.endDigitalCall(dmrSettings, lc) } -> std::same_as<bool>;
    { bb.wakeRepeater(dmrSettings, receiveHz) } -> std::same_as<bool>;
    { bb.switchOff() } -> std::same_as<bool>;
    { bb.debugCommand(text) } -> std::same_as<bool>;
    { state.debugHelp() } -> std::same_as<const char *>;
};

/// The board's parts name this when the radio has no baseband; code for
/// one is then left out.
struct NoBaseband
{
};

/// What a board does around the baseband chip: power and reset. Virtual,
/// so the chip's service can be tested with a stand-in board.
class BasebandBoard
{
public:
    /// Powers the chip and resets it, leaving it waiting for its boot
    /// program. Blocks for about a second.
    virtual void powerUpAndReset() = 0;

protected:
    ~BasebandBoard() = default;
};

} // namespace dmm::services
