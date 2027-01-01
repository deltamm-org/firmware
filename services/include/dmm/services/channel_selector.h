// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Tommi Tauriainen

#pragma once

#include "dmm/lib/fn_ref.h"
#include "dmm/services/codeplug.h"

#include <cstdint>
#include <optional>

namespace dmm::services {

/// One side's working channel: a memory channel picked by zone and
/// position, or the VFO tuned to any frequency. Starts where the codeplug
/// left the main side, or the other one. Nothing is written back.
class ChannelSelector
{
public:
    static constexpr std::size_t NameBytes = CodeplugSource::ZoneNameBytes + 1;

    /// The side a selector starts on, as the codeplug's main side names it.
    enum class Role : std::uint8_t
    {
        Main,
        Other,
    };

    /// Changes a memory channel as it is read from the codeplug: values
    /// changed on the radio and not yet written there.
    using Adjust = lib::FnRef<void(std::uint16_t index, Channel &channel)>;

    explicit ChannelSelector(CodeplugSource &codeplug, Role role = Role::Main)
        : m_codeplug(codeplug), m_role(role)
    {
    }

    /// From now on, every memory channel loaded goes through @p adjust.
    void setAdjust(Adjust adjust) { m_adjust = adjust; }

    /// Reads the settings and the zone and channel of the side the role
    /// names. False when the codeplug has no usable zone (the VFO is then
    /// used).
    bool load();

    const CodeplugSettings &settings() const { return m_settings; }
    /// Settings changed elsewhere since load(), such as by the other
    /// side's selector; the side, zone and channel stay.
    void takeSettings(const CodeplugSettings &settings) { m_settings = settings; }
    bool vfoMode() const { return m_vfo; }
    /// The channel to use now; there is one from load() on.
    const std::optional<Channel> &current() const { return m_current; }

    std::uint8_t zone() const { return m_zone; }
    const char *zoneName() const { return m_zoneName; }
    /// 1-based position in the zone and the zone's size.
    std::size_t position() const { return m_position + 1; }
    std::size_t zoneSize() const { return m_count; }
    /// The selector's side is side B.
    bool sideB() const { return m_sideB; }
    /// The codeplug index of the channel in use, or NoChannel in VFO mode.
    std::uint16_t channelIndex() const
    {
        return m_vfo || m_position >= m_count ? CodeplugSource::NoChannel : m_channels[m_position];
    }

    /// Moves @p steps channels on in the zone, wrapping; skips channels
    /// the codeplug cannot read. False when the zone has none it can: the
    /// channel in use stays.
    bool step(int steps);
    /// Moves to the next or previous zone in use, keeping that zone's last
    /// selected channel; skips zones with no readable channel.
    bool stepZone(int steps);
    /// Moves to @p zone. False when it is not in use or has no readable
    /// channel: the zone and channel in use stay.
    bool selectZone(std::uint8_t zone);
    /// Every zone in use; returns how many.
    std::size_t zones(std::span<std::uint8_t> out) { return m_codeplug.zonesInUse(out); }
    /// A zone's name, zero-terminated (empty if unreadable).
    void zoneLabel(std::uint8_t zone, std::span<char, NameBytes> name) { m_codeplug.zoneName(zone, name); }

    /// Squelch level 0..5 of the selector's side, until the codeplug is
    /// read again.
    void setSquelch(std::uint8_t level);
    std::uint8_t squelch() const { return m_sideB ? m_settings.squelchB : m_settings.squelchA; }
    /// Transmit power of the current channel, until the channel changes.
    void setPower(PowerLevel level);
    /// Squelch mode of the current channel, until the channel changes.
    void setSquelchMode(SquelchMode mode);

    /// Switches to the VFO at @p hz, with the VFO record's other settings.
    void tune(std::uint32_t hz);
    /// Back to the memory channel. False when the zone has none that can be
    /// read: the VFO stays in use.
    bool memoryMode();

private:
    bool loadZone(std::uint8_t zone, std::uint16_t position);
    bool loadChannel();

    CodeplugSource &m_codeplug;
    Role m_role;
    std::optional<Adjust> m_adjust;
    CodeplugSettings m_settings;
    bool m_sideB = false;
    bool m_vfo = false;
    std::uint8_t m_zone = 0;
    char m_zoneName[NameBytes] = {};
    std::uint16_t m_channels[CodeplugSource::MaxZoneChannels] = {};
    std::size_t m_count = 0;
    std::size_t m_position = 0;
    std::optional<Channel> m_current;
};

} // namespace dmm::services
