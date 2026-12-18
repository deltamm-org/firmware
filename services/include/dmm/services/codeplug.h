// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Tommi Tauriainen

#pragma once

#include "dmm/services/dmr.h"
#include "dmm/services/home_screen.h"
#include "dmm/services/key_lock.h"
#include "dmm/services/power_level.h"
#include "dmm/services/tone.h"

#include <array>
#include <cstdint>
#include <optional>
#include <span>

namespace dmm::services {

enum class ChannelMode : std::uint8_t
{
    Analog,
    Digital,
    AnalogDigital, // analog, digital calls heard too
    DigitalAnalog, // digital, analog calls heard too
};

/// What opens the speaker on an FM channel.
enum class SquelchMode : std::uint8_t
{
    Carrier,           // any carrier
    Tone,              // the channel's receive tone
    Signalling,        // the channel's selective call
    ToneAndSignalling, // the receive tone together with the selective call
    ToneOrSignalling,  // the receive tone or the selective call
};

/// The speaker opens on the channel's receive tone in @p mode. Selective
/// calls are not decoded: Signalling opens on any carrier, and the modes
/// with a tone open on the tone alone.
constexpr bool opensOnTone(SquelchMode mode)
{
    return mode == SquelchMode::Tone || mode == SquelchMode::ToneAndSignalling ||
        mode == SquelchMode::ToneOrSignalling;
}

/// When PTT may transmit while the channel is in use: on DMR, a call or
/// the repeater's inbound channel busy on the channel's slot; on FM, a
/// carrier. A free channel always takes PTT.
enum class TransmitPermit : std::uint8_t
{
    Always,
    ChannelFree,     // only while the channel is free
    OtherColourCode, // DMR: also while it is in use with another colour code
    SameColourCode,  // DMR: also while it is in use with the channel's colour code
    MatchingTone,    // FM: also while the carrier carries the channel's receive tone
};

/// One memory channel of the codeplug.
struct Channel
{
    /// Names from the codeplug are UTF-8: up to 16 characters of one or
    /// two bytes each.
    static constexpr std::size_t NameBytes = 32;

    std::uint32_t receiveHz = 0;
    std::uint32_t transmitHz = 0;
    ChannelMode mode = ChannelMode::Analog;
    PowerLevel power = PowerLevel::Low;
    bool wide = false;
    bool receiveOnly = false;
    Tone receiveTone;
    Tone transmitTone;
    SquelchMode squelchMode = SquelchMode::Carrier;
    TransmitPermit transmitPermit = TransmitPermit::Always;
    /// Used on digital channels.
    dmr::ChannelSettings dmr;
    /// The codeplug's roaming setting, digital channels only; roams() says
    /// whether the channel takes part.
    bool roaming = false;
    /// UTF-8, zero-terminated.
    char name[NameBytes + 1] = {};

    /// Transmits and receives FM.
    bool analog() const { return mode == ChannelMode::Analog || mode == ChannelMode::AnalogDigital; }
    /// Transmits and receives DMR.
    bool digital() const { return !analog(); }
    /// Receives and transmits on one frequency: radio to radio, with no
    /// repeater.
    bool direct() const { return receiveHz == transmitHz; }
    /// Works through whichever repeater of the roaming zone is in use, which
    /// gives the frequencies and colour code: a digital channel with roaming
    /// on. Roaming moves between repeaters, so a direct channel never roams,
    /// whatever the codeplug says.
    bool roams() const { return digital() && roaming && !direct(); }
};

/// What a programmable key does.
enum class KeyFunction : std::uint8_t
{
    None,
    Roam,      // look for the best repeater of the roaming zone now
    SwapSides, // the other side becomes the main one
};

/// Roaming: the repeaters roaming channels use, and whether the radio moves
/// to a better one by itself.
struct RoamingSettings
{
    static constexpr std::uint8_t NoZone = 0xFF;

    /// The roaming zone, or NoZone.
    std::uint8_t zone = NoZone;
    /// Listens to the other repeaters and moves to a better one by itself;
    /// else searches only when the user asks (the roam key, the menu's
    /// search, a call no repeater answers).
    bool automatic = false;
};

/// The general settings DeltaMM uses so far.
struct CodeplugSettings
{
    static constexpr std::size_t SideKeys = 3;

    std::uint8_t squelchA = 3; // 0 = open, 1..5
    std::uint8_t squelchB = 3;
    std::uint16_t transmitTimeoutS = 0; // 0 = none
    bool vfoA = false;                  // side A tunes freely rather than from channels
    bool vfoB = false;
    std::uint8_t zoneA = 0; // zone index of each side
    std::uint8_t zoneB = 0;
    bool sideBMain = false; // side B is the main one
    bool dualWatch = false; // the receiver also watches the other side
    KeyLockSettings keyLock;
    std::uint8_t maxVolume = 8;          // 0 = indoor, 1..8 = quietest to loudest
    std::uint8_t batterySave = 0;        // 0 = off; 1 or 2 = the receiver sleeps 150 or 70 ms per cycle
    std::uint16_t backlightS = 0;        // backlight time after the last key; 0 = always on
    std::uint8_t backlightLevel = 4;     // display brightness, 1..5
    bool voiceEnhancement = false;       // transmit voice shaped by the radio's equalizer
    std::uint8_t dmrMicrophoneLevel = 2; // DMR microphone gain, 0..4 (shown 1..5)
    std::uint8_t fmMicrophoneLevel = 2;  // FM microphone gain, 0..4 (shown 1..5)
    bool gps = false;                    // GPS receiver on
    std::uint8_t gpsSystems = 3;         // satellite systems, gps_systems bits
    /// False when the codeplug's GPS systems could not be read: gpsSystems
    /// is then the default, and the settings store leaves the codeplug's
    /// as they are until the systems are chosen on the radio.
    bool gpsSystemsRead = true;
    std::int16_t timeZoneMinutes = 0; // local time minus UTC
    RoamingSettings roaming;
    /// The side keys' functions on a short and a long press.
    KeyFunction sideShort[SideKeys] = {};
    KeyFunction sideLong[SideKeys] = {};
};

/// Settings of DeltaMM's own that no codeplug field holds, kept with the
/// codeplug in a record of their own. A record from before a field was
/// added gives that field its default here.
struct RadioPreferences
{
    /// What each row of the home screen shows.
    HomeLayout home;
    /// The menu's two lines about the chosen row are shown.
    bool menuHelp = true;
    /// What Up and Down do on the home screen.
    HomeUpDown upDown = HomeUpDown::Zone;
    /// The speaker amplifier stays on between sounds.
    bool keepAmplifier = false;
    /// The volume knob spans the all-round range; else the codeplug's maximum
    /// volume limits it.
    bool allRoundVolume = true;
    /// Microphone gain in dB (microphone_gain) on DMR and on FM channels;
    /// none follows the codeplug's level.
    std::optional<std::uint8_t> dmrMicGainDb;
    std::optional<std::uint8_t> fmMicGainDb;
};

/// One repeater of a roaming zone.
struct RoamingSite
{
    std::uint32_t receiveHz = 0;            // the repeater's output
    std::uint32_t transmitHz = 0;           // its input
    std::optional<std::uint8_t> colourCode; // none: the channel's own
};

/// What the radio reads from its codeplug, whatever its format. The
/// limits are the most DeltaMM handles; names are UTF-8.
class CodeplugSource
{
public:
    static constexpr std::uint16_t MaxChannels = 4000;
    static constexpr std::uint8_t MaxZones = 250;
    static constexpr std::uint8_t MaxZoneChannels = 250;
    static constexpr std::size_t ZoneNameBytes = Channel::NameBytes;
    static constexpr std::uint16_t NoChannel = 0xFFFF;
    static constexpr std::size_t ContactNameBytes = Channel::NameBytes;

    virtual std::optional<CodeplugSettings> settings() = 0;
    /// DeltaMM's own preferences, if a valid record was kept.
    virtual std::optional<RadioPreferences> preferences() = 0;
    /// Channel @p index (0-based), if it is in use.
    virtual std::optional<Channel> channel(std::uint16_t index) = 0;
    /// The VFO of side A or B: a channel record whose frequency and
    /// settings the VFO starts from.
    virtual std::optional<Channel> vfo(bool sideB) = 0;
    virtual bool zoneInUse(std::uint8_t zone) = 0;
    /// Every zone in use, in order; returns how many.
    virtual std::size_t zonesInUse(std::span<std::uint8_t> out) = 0;
    /// The zone's name, zero-terminated; false if unreadable.
    virtual bool zoneName(std::uint8_t zone, std::span<char, ZoneNameBytes + 1> name) = 0;
    /// The zone's channel indices in order; returns how many.
    virtual std::size_t zoneChannels(std::uint8_t zone, std::span<std::uint16_t> out) = 0;
    /// The position in @p zone's channel list last selected on side A or
    /// B, or NoChannel.
    virtual std::uint16_t zoneSelection(std::uint8_t zone, bool sideB) = 0;
    /// The name of the DMR contact with @p id, a talkgroup when @p group,
    /// zero-terminated; false when there is none.
    virtual bool contactName(std::uint32_t id, bool group, std::span<char, ContactNameBytes + 1> name) = 0;
    static constexpr std::size_t CallsignBytes = 8;
    /// A radio user from the codeplug's user directory.
    struct DmrUser
    {
        std::array<char, CallsignBytes + 1> callsign{};
        std::array<char, ContactNameBytes + 1> name{};
    };
    /// Looks up the user with radio ID @p id in the user directory; false
    /// when there is none.
    virtual bool dmrUser(std::uint32_t id, DmrUser &user) = 0;
    static constexpr std::size_t MaxReceiveGroups = 64;
    /// The talkgroup IDs in receive group list @p list; returns how many.
    virtual std::size_t receiveGroups(std::uint8_t list, std::span<std::uint32_t> out) = 0;
    static constexpr std::size_t MaxRoamingSites = 64;
    static constexpr std::size_t SiteNameBytes = Channel::NameBytes;
    static constexpr std::size_t MaxRoamingZones = 64;
    /// Every roaming zone in use, in order; returns how many.
    virtual std::size_t roamingZones(std::span<std::uint8_t> out) = 0;
    /// The roaming zone's name, zero-terminated; false when there is none.
    virtual bool roamingZoneName(std::uint8_t zone, std::span<char, ZoneNameBytes + 1> name) = 0;
    /// The repeaters of roaming zone @p zone, in order; returns how many.
    virtual std::size_t roamingSites(std::uint8_t zone, std::span<RoamingSite> out) = 0;
    /// The name of the repeater at @p position in roaming zone @p zone,
    /// zero-terminated; false when there is none.
    virtual bool roamingSiteName(std::uint8_t zone, std::size_t position, std::span<char, SiteNameBytes + 1> name) = 0;

protected:
    ~CodeplugSource() = default;
};

} // namespace dmm::services
