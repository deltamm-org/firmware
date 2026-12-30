// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Tommi Tauriainen

#pragma once

#include "dmm/services/audio.h"
#include "dmm/services/volume_range.h"

#include <cstdint>
#include <variant>

namespace dmm::app::audio {

enum class Sound : std::uint8_t
{
    Key,
    Refused,  // a locked key
    Locked,   // the keys were locked
    Unlocked, // the keys were unlocked
};

/// One of the radio's own beeps, at the volume knob's level.
struct Beep
{
    Sound sound;
};
/// A test tone (console).
struct Tone
{
    std::uint16_t hz;
    std::uint16_t ms;
};
/// The volume knob moved: 0..1000 per mille, -1 = no knob.
struct VolumeKnob
{
    std::int16_t permille;
};
/// Receive audio wants the speaker, or is done with it.
struct ReceiveAudio
{
    bool on;
};

/// Sent by setTransmitting(), setKeepAmplifier() and setVolumeRange():
/// their state has changed.
struct StateChanged
{
};

using Message = std::variant<Beep, Tone, VolumeKnob, ReceiveAudio, StateChanged>;

/// Starts the audio task, which owns the speaker through @p hardware.
void start(services::AudioHardware &hardware);

/// Queues a message for the audio task; false when the queue is full or
/// there is no audio hardware.
bool post(const Message &message);

/// The transmitter is about to come on (true) or is off again (false). No
/// beep or tone plays in between; one already playing stops. Called with
/// true just before the transmitter is keyed, with false once it is off.
void setTransmitting(bool on);

/// Keeps the speaker amplifier on between sounds (true), or switches it on
/// for sound only.
void setKeepAmplifier(bool on);
/// Whether the amplifier is kept on between sounds.
bool amplifierKept();

/// What the volume knob's steps span for receive audio.
void setVolumeRange(services::VolumeRange range);

} // namespace dmm::app::audio
