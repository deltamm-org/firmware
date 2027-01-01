// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Henri Lavikainen

#include "dmm/services/d878uv2_settings_store.h"

#include "d878uv2_layout.h"
#include "dmm/services/log.h"

#include <algorithm>
#include <iterator>
#include <type_traits>

namespace dmm::services {

using namespace d878uv2;

namespace {

// The preferences record stays clear of the first bank's channels and
// their extensions, and of the block's copy markers.
static_assert(Preferences >= ChannelBanks + ChannelExtensionOffset + ChannelsPerBank * ChannelBytes);
static_assert(Preferences + PreferencesRecordBytes <= ChannelBanks + 0x20000 - 8);

// Backlight times by their codeplug index, in seconds.
constexpr std::uint16_t BacklightTimes[] = {0, 5, 10, 15, 20, 25, 30, 60, 120, 180, 240, 300, 900, 1800, 2700, 3600};

std::uint8_t clampTo(int v, int low, int high)
{
    return static_cast<std::uint8_t>(std::clamp(v, low, high));
}

// Puts into @p out the bytes @p read with the values of @p now encoded over
// them, except where @p now encodes to the same byte as @p before, the
// values decoded from @p read: there @p out keeps the byte as read. So a
// value not changed on the radio stays as the codeplug holds it, even one
// outside the radio's range, and a changed one is written in range. A byte
// is kept or written whole, so values sharing a byte must each read back
// as stored (on/off bits do); otherwise a change of one would bring the
// others into range too.
template <std::size_t N, typename Values, typename Encode>
void encodeChanged(const Values &before, const Values &now, Encode encode,
    std::type_identity_t<std::span<const std::uint8_t, N>> read, std::span<std::uint8_t, N> out,
    std::span<std::uint8_t, N> scratch)
{
    std::copy(read.begin(), read.end(), out.begin());
    encode(now, out);
    std::copy(read.begin(), read.end(), scratch.begin());
    encode(before, scratch);
    for (std::size_t i = 0; i < N; ++i) {
        if (out[i] == scratch[i]) {
            out[i] = read[i];
        }
    }
}

// The general settings' bytes for the values the radio changes; the other
// bytes stay as they are.
void encodeSettings(const CodeplugSettings &s, std::span<std::uint8_t, SettingsBytes> b)
{
    b[0x09] = clampTo(s.squelchA, 0, 5);
    b[0x0A] = clampTo(s.squelchB, 0, 5);
    b[0x2C] = s.sideBMain ? 1 : 0;
    b[0x2D] = s.dualWatch ? 1 : 0;
    b[0xBE] = static_cast<std::uint8_t>((b[0xBE] & ~0x1Bu) | (s.keyLock.knob ? 0x01u : 0u) |
        (s.keyLock.keypad ? 0x02u : 0u) | (s.keyLock.side ? 0x08u : 0u) | (s.keyLock.forced ? 0x10u : 0u));
    // Auto key lock follows the menu exit time: 5 s steps from 5 s.
    b[0x02] = s.keyLock.autoLockMs != 0 ? 1 : 0;
    if (s.keyLock.autoLockMs != 0) {
        b[0x37] = clampTo(static_cast<int>((s.keyLock.autoLockMs + 2500) / 5000) - 1, 0, 11);
    }
    b[0x0B] = clampTo(s.batterySave, 0, 2);
    b[0x3B] = clampTo(s.maxVolume, 0, 8);
    const auto light = std::find(std::begin(BacklightTimes), std::end(BacklightTimes), s.backlightS);
    if (light != std::end(BacklightTimes)) {
        b[0x27] = static_cast<std::uint8_t>(light - std::begin(BacklightTimes));
    }
    b[0x26] = clampTo(s.backlightLevel - 1, 0, 4);
    b[0x28] = s.gps ? 1 : 0;
    // The time zone in half hours from UTC-12:00 (0).
    b[0x30] = clampTo(s.timeZoneMinutes / 30 + 24, 0, 52);
    b[0xDC] = s.roaming.zone;
    b[0xE7] = s.roaming.automatic ? 1 : 0;
}

// The extended general settings' bytes for the values the radio changes.
void encodeSettingsExtension(const CodeplugSettings &s, std::span<std::uint8_t, SettingsExtensionBytes> b)
{
    // The GPS mode 0..6 is one less than the systems' bits.
    b[0x35] = clampTo(s.gpsSystems - 1, 0, 6);
}

// A channel's stored power: 0 low, 1 mid, 2 high, 3 turbo.
unsigned storedPower(PowerLevel level)
{
    switch (level) {
    case PowerLevel::Low:
        break;
    case PowerLevel::Mid:
        return 1;
    case PowerLevel::High:
        return 2;
    case PowerLevel::Turbo:
        return 3;
    }
    return 0;
}

// A channel's stored squelch mode: 0 carrier, 1 tone, 2 signalling, 3 tone
// and signalling, 4 tone or signalling.
unsigned storedSquelchMode(SquelchMode mode)
{
    switch (mode) {
    case SquelchMode::Carrier:
        break;
    case SquelchMode::Tone:
        return 1;
    case SquelchMode::Signalling:
        return 2;
    case SquelchMode::ToneAndSignalling:
        return 3;
    case SquelchMode::ToneOrSignalling:
        return 4;
    }
    return 0;
}

// A channel's bytes for the values set: power at bits 2..3, squelch mode at
// bits 4..6.
void encodeChannel(const KeptChannel &v, std::span<std::uint8_t, ChannelBytes> b)
{
    if (v.power) {
        b[0x08] = static_cast<std::uint8_t>((b[0x08] & ~0x0Cu) | storedPower(*v.power) << 2);
    }
    if (v.squelchMode) {
        b[0x19] = static_cast<std::uint8_t>((b[0x19] & ~0x70u) | storedSquelchMode(*v.squelchMode) << 4);
    }
}

std::uint32_t channelAddress(std::uint16_t index)
{
    return ChannelBanks + (index / ChannelsPerBank) * ChannelBankStride + (index % ChannelsPerBank) * ChannelBytes;
}

const char *resultText(SaveResult r)
{
    switch (r) {
    case SaveResult::Saved:
        return "saved";
    case SaveResult::Unchanged:
        return "unchanged";
    case SaveResult::Busy:
        return "busy (PC programming)";
    case SaveResult::Failed:
        return "failed";
    }
    return "?";
}

} // namespace

void D878Uv2SettingsStore::changed(std::uint32_t nowMs)
{
    m_pending = true;
    m_changedAt = nowMs;
}

void D878Uv2SettingsStore::drop()
{
    m_pending = false;
    m_failures = 0;
    m_settings.reset();
    m_preferences.reset();
    m_zone[0].reset();
    m_zone[1].reset();
    m_channelCount = 0;
}

void D878Uv2SettingsStore::keepSettings(const CodeplugSettings &s, std::uint32_t nowMs)
{
    m_settings = s;
    changed(nowMs);
}

void D878Uv2SettingsStore::keepPreferences(const RadioPreferences &p, std::uint32_t nowMs)
{
    m_preferences = p;
    changed(nowMs);
}

void D878Uv2SettingsStore::keepZone(bool sideB, std::uint8_t zone, std::uint16_t position, std::uint32_t nowMs)
{
    m_zone[sideB ? 1 : 0] = Zone{zone, position};
    changed(nowMs);
}

void D878Uv2SettingsStore::keepChannel(std::uint16_t index, const KeptChannel &values, std::uint32_t nowMs)
{
    if (index >= CodeplugSource::MaxChannels) {
        return;
    }
    const auto end = m_channels + m_channelCount;
    auto kept = std::find_if(m_channels, end, [index](const ChannelValues &c) { return c.index == index; });
    if (kept == end) {
        if (m_channelCount == MaxKeptChannels) {
            const SaveResult r = flushNow();
            if (m_channelCount == MaxKeptChannels) {
                log::warning("settings") << "channel " << index + 1 << " not kept: write " << resultText(r);
                return;
            }
        }
        kept = &m_channels[m_channelCount++];
        *kept = ChannelValues{index, {}};
    }
    if (values.power) {
        kept->values.power = values.power;
    }
    if (values.squelchMode) {
        kept->values.squelchMode = values.squelchMode;
    }
    changed(nowMs);
}

std::optional<KeptChannel> D878Uv2SettingsStore::keptChannel(std::uint16_t index) const
{
    const auto end = m_channels + m_channelCount;
    const auto kept = std::find_if(m_channels, end, [index](const ChannelValues &c) { return c.index == index; });
    if (kept == end) {
        return std::nullopt;
    }
    return kept->values;
}

void D878Uv2SettingsStore::addPiece(std::uint32_t address, std::span<const std::uint8_t> data)
{
    if (m_pieceCount < MaxPieces) {
        m_pieces[m_pieceCount++] = Piece{address, data};
    }
}

// Puts the bytes that differ from the codeplug into pieces; false when
// the codeplug could not be read.
bool D878Uv2SettingsStore::collect()
{
    static_assert(sizeof m_settingsBytes == SettingsBytes && sizeof m_extensionBytes == SettingsExtensionBytes &&
        sizeof m_channelBytes[0] == ChannelBytes);
    m_pieceCount = 0;
    if (m_settings || m_zone[0] || m_zone[1]) {
        const auto read = std::span(m_read).first<SettingsBytes>();
        if (!readable(m_codeplug.read(Settings, read))) {
            return false;
        }
        if (m_settings) {
            encodeChanged(decodeSettings(read), *m_settings, encodeSettings, read,
                std::span(m_settingsBytes), std::span(m_scratch).first<SettingsBytes>());
        } else {
            std::copy(read.begin(), read.end(), std::begin(m_settingsBytes));
        }
        for (int side = 0; side < 2; ++side) {
            if (m_zone[side]) {
                m_settingsBytes[side == 0 ? 0x1F : 0x20] = m_zone[side]->zone;
            }
        }
        if (!std::equal(read.begin(), read.end(), std::begin(m_settingsBytes))) {
            addPiece(Settings, m_settingsBytes);
        }
    }
    for (int side = 0; side < 2; ++side) {
        if (!m_zone[side] || m_zone[side]->zone >= CodeplugSource::MaxZones) {
            continue;
        }
        const std::uint32_t at = ZoneSelections + (side == 1 ? ZoneSelectionSideB : 0) + m_zone[side]->zone * 2u;
        std::uint8_t read[2];
        if (!readable(m_codeplug.read(at, read))) {
            return false;
        }
        m_selection[side][0] = static_cast<std::uint8_t>(m_zone[side]->position);
        m_selection[side][1] = static_cast<std::uint8_t>(m_zone[side]->position >> 8);
        if (read[0] != m_selection[side][0] || read[1] != m_selection[side][1]) {
            addPiece(at, m_selection[side]);
        }
    }
    // GPS systems not read at start-up are the default: written only once
    // chosen on the radio.
    if (m_settings && m_settings->gpsSystemsRead) {
        const auto read = std::span(m_read).first<SettingsExtensionBytes>();
        if (!readable(m_codeplug.read(SettingsExtension, read))) {
            return false;
        }
        CodeplugSettings before;
        decodeSettingsExtension(read, before);
        encodeChanged(before, *m_settings, encodeSettingsExtension, read, std::span(m_extensionBytes),
            std::span(m_scratch).first<SettingsExtensionBytes>());
        if (!std::equal(read.begin(), read.end(), std::begin(m_extensionBytes))) {
            addPiece(SettingsExtension, m_extensionBytes);
        }
    }
    if (m_preferences) {
        const std::span read(m_read, sizeof m_preferenceBytes);
        if (!readable(m_codeplug.read(Preferences, read))) {
            return false;
        }
        encodePreferences(*m_preferences, m_preferenceBytes);
        if (!std::equal(read.begin(), read.end(), std::begin(m_preferenceBytes))) {
            addPiece(Preferences, m_preferenceBytes);
        }
    }
    for (std::size_t i = 0; i < m_channelCount; ++i) {
        const ChannelValues &c = m_channels[i];
        const std::uint32_t at = channelAddress(c.index);
        const auto read = std::span(m_read).first<ChannelBytes>();
        if (!readable(m_codeplug.read(at, read))) {
            return false;
        }
        KeptChannel before;
        if (const auto channel = decodeChannel(read)) {
            before = KeptChannel{channel->power, channel->squelchMode};
        }
        KeptChannel now = before;
        if (c.values.power) {
            now.power = c.values.power;
        }
        if (c.values.squelchMode) {
            now.squelchMode = c.values.squelchMode;
        }
        encodeChanged(before, now, encodeChannel, read, std::span(m_channelBytes[i]),
            std::span(m_scratch).first<ChannelBytes>());
        if (!std::equal(read.begin(), read.end(), std::begin(m_channelBytes[i]))) {
            addPiece(at, m_channelBytes[i]);
        }
    }
    std::sort(m_pieces, m_pieces + m_pieceCount, [](const Piece &a, const Piece &b) { return a.address < b.address; });
    return true;
}

SaveResult D878Uv2SettingsStore::flush(std::uint32_t nowMs)
{
    if (!m_pending || static_cast<std::int32_t>(nowMs - m_changedAt) < static_cast<std::int32_t>(QuietMs)) {
        return SaveResult::Unchanged;
    }
    SaveResult r = SaveResult::Failed;
    if (collect()) {
        r = m_pieceCount == 0 ? SaveResult::Unchanged : m_write(std::span<const Piece>(m_pieces, m_pieceCount));
    }
    m_last = r;
    if (r == SaveResult::Saved || r == SaveResult::Unchanged) {
        drop();
    } else if (r == SaveResult::Failed && ++m_failures >= MaxFailures) {
        log::warning("settings") << "not kept: " << MaxFailures << " writes failed";
        drop();
    } else {
        m_changedAt = nowMs;
    }
    return r;
}

void D878Uv2SettingsStore::report() const
{
    auto line = log::info("settings");
    if (!m_pending) {
        line << "nothing pending";
    } else {
        line << "pending:" << (m_settings ? " settings" : "") << (m_preferences ? " preferences" : "");
        for (int side = 0; side < 2; ++side) {
            if (m_zone[side]) {
                line << " zone " << (side == 0 ? 'A' : 'B') << '=' << m_zone[side]->zone << '/'
                     << m_zone[side]->position + 1;
            }
        }
        for (std::size_t i = 0; i < m_channelCount; ++i) {
            line << " channel " << m_channels[i].index + 1;
        }
        line << ", changed at " << m_changedAt << " ms";
    }
    line << "; last write " << (m_last ? resultText(*m_last) : "none");
}

} // namespace dmm::services
