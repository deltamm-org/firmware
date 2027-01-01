// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Tommi Tauriainen

#pragma once

#include "dmm/app/app.h"
#include "dmm/services/codeplug.h"
#include "dmm/services/display.h"
#include "dmm/services/input.h"
#include "dmm/services/key_lock.h"
#include "dmm/services/nmea.h"
#include "dmm/services/programming.h"

#include <cstdint>
#include <variant>

namespace dmm::app::ui {

struct Backlight
{
    std::uint8_t level; // 0..5
};
/// How long the backlight stays on after the last key; 0 = always on.
struct BacklightTime
{
    std::uint16_t seconds;
};
struct ShowTestPattern
{
};
struct ShowLog
{
};
struct ShowKeyTest
{
};
/// The text input test.
struct ShowTextInput
{
};
/// Between the key test and the log.
struct ToggleView
{
};
struct PanelPower
{
    bool on;
};
/// The debounced keys held now.
struct Keys
{
    services::KeyMask mask;
};
/// A key was pressed, released, held or repeated.
struct KeyEvent
{
    services::Key key;
    services::KeyDebouncer::EventType type;
};
/// The radio started (true) or stopped transmitting.
struct Transmitting
{
    bool on;
};
/// A DMR call is heard (active) or over: who is calling and whom, and
/// whether on the dual watch's other side.
struct DmrCall
{
    bool active;
    bool group;
    std::uint32_t source;
    std::uint32_t destination;
    bool otherSide = false;
};
/// Roaming on the current channel: a search under way, or the repeater in
/// use (@c site -1: none yet) with its output frequency and colour code.
struct Roaming
{
    bool searching;
    bool lost; // the repeater in use did not answer a wake-up, and has not been heard since
    std::int8_t site;
    std::uint32_t receiveHz;
    std::uint8_t colourCode;
};
/// The squelch opened (true) or closed, on the main side or the dual
/// watch's other side.
struct Receiving
{
    bool on;
    bool otherSide = false;
};
/// The dual watch's other side is not received (on), or is set anew.
struct WatchRefused
{
    bool on;
};
/// Shows the radio's main screen.
struct ShowStandby
{
};
/// Locks or unlocks the keys (console).
struct SetKeyLock
{
    bool locked;
};
/// Sets battery save as Menu, Battery does (console): 0 off, 1 on, 2 fast
/// wake.
struct BatterySave
{
    std::uint8_t mode;
};
/// Turns auto roaming on or off as Menu > Roaming > Automatic does (console).
struct SetAutoRoaming
{
    bool on;
};
/// Sets the microphone gain as Menu > Settings > Audio does, kept with
/// the preferences, and logs both (console): dB, FromCodeplug, or
/// Unchanged.
struct MicrophoneGain
{
    static constexpr std::int8_t Unchanged = -1;
    static constexpr std::int8_t FromCodeplug = -2;
    std::int8_t dmrDb;
    std::int8_t fmDb;
};
/// Turns dual watch on or off as Menu > Channel > Dual watch does
/// (console).
struct SetDualWatch
{
    bool on;
};
/// Makes the other side the main one, as a side key set to it does
/// (console).
struct SwapSides
{
};
/// What the key lock covers.
struct KeyLockSettings
{
    services::KeyLockSettings settings;
};
/// Logs the key lock's state and settings.
struct KeyLockReport
{
};
/// Debug feature (console): picks a memory channel as the keys would, then
/// logs where the radio is. @p zone KeepZone keeps the zone; @p position 0
/// keeps the zone's channel.
struct SelectChannel
{
    static constexpr std::uint8_t KeepZone = 0xFF;
    std::uint8_t zone;
    std::uint16_t position;
};
/// Logs what the settings store keeps and the preferences record.
struct SettingsReport
{
};
struct EncoderClicks
{
    std::int32_t clicks; // since start
};
struct EncoderRaw
{
    std::int32_t raw;
};
struct Volume
{
    std::int16_t permille; // 0..1000, -1 = no knob
};
struct Battery
{
    std::uint16_t millivolts;
    std::uint8_t level;
    bool low;
};
/// A short message for the user, up to 20 characters; the text must
/// stay valid (a string literal).
struct Notice
{
    const char *text;
};
/// The "switching off" screen.
struct SwitchingOff
{
};
/// What the PC is writing to the radio. Meanwhile a screen with a moving bar
/// says to keep the radio on, the light stays on, and keys and the knob do
/// nothing.
struct PcWriting
{
    services::PcWrite what;
};
/// The GPS receiver's state and latest fix.
struct Gps
{
    services::GpsFix fix;
    bool on;
    bool receiving;
    /// Enabled, but switched off between fixes to save power.
    bool asleep;
};

using Message = std::variant<Backlight, BacklightTime, ShowTestPattern, ShowLog, ShowKeyTest, ShowTextInput, ToggleView, PanelPower, Keys, KeyEvent, EncoderClicks,
    EncoderRaw, Volume, Battery, SwitchingOff, Transmitting, Receiving, WatchRefused, DmrCall, Roaming, ShowStandby, SetKeyLock, BatterySave, SetAutoRoaming, MicrophoneGain, SetDualWatch, SwapSides, KeyLockSettings, KeyLockReport, SelectChannel, SettingsReport, Notice, PcWriting, Gps>;

/// Starts the ui task, which owns @p display.
/// @p input (may be nullptr) gives the key labels; @p settingsStore (may
/// be nullptr) keeps settings changed on the radio.
void start(services::Display &display, services::CodeplugSource *codeplug, const board::Input *input,
    board::SettingsStore *settingsStore);

/// Queues a message for the ui task; false when the queue is full or there
/// is no display.
bool post(const Message &message);

/// Queues a message that must not be lost, such as a PTT release: waits for
/// room while the queue is full. False only when there is no display or the
/// tasks are stopping.
bool postWaiting(const Message &message);

} // namespace dmm::app::ui
