// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Tommi Tauriainen

#include "audio.h"

#include "radio.h"
#include "system.h"

#include "dmm/lib/variant.h"
#include "dmm/os/os.h"
#include "dmm/services/log.h"

#include <atomic>

namespace dmm::app::audio {

namespace {

namespace log = services::log;
using services::ToneStep;

services::AudioHardware *hardware = nullptr;
os::Task<320> audioTask;
os::Queue<Message, 8> inbox;
// Read on every pass, so a StateChanged lost to a full queue only delays
// them.
std::atomic<bool> transmitterOn{false};
std::atomic<bool> keepAmplifier{false};
std::atomic<services::VolumeRange> volumeRange{services::VolumeRange::AllRound};

constexpr ToneStep KeyBeep[] = {{800, 80}};
constexpr ToneStep RefusedBeep[] = {{400, 150}};
constexpr ToneStep LockedBeep[] = {{1000, 60}, {0, 40}, {700, 100}};
constexpr ToneStep UnlockedBeep[] = {{700, 60}, {0, 40}, {1000, 100}};
constexpr os::Ticks IdleWaitMs = 1000;

std::span<const ToneStep> steps(Sound sound)
{
    switch (sound) {
    case Sound::Key:
        return KeyBeep;
    case Sound::Refused:
        return RefusedBeep;
    case Sound::Locked:
        return LockedBeep;
    case Sound::Unlocked:
        return UnlockedBeep;
    }
    return {};
}

void audioMain(void *)
{
    static services::Speaker speaker{*hardware};
    int volume = -1;
    services::VolumeRange range = volumeRange.load();
    bool kept = keepAmplifier.load();
    bool receiveWanted = false;
    while (!os::stopRequested()) {
        // Switched off, nothing but a beep holds the amplifier on, even when
        // the speaker-off was lost to a full queue.
        const bool on = !system::switchedOff();
        speaker.setKeepAmplifier(on && keepAmplifier.load());
        speaker.setReceiveAudio(on && receiveWanted);
        // The radio task mutes the receive audio by the amplifier's setting
        // too, and takes it with the volume.
        if (range != volumeRange.load() || kept != keepAmplifier.load()) {
            range = volumeRange.load();
            kept = keepAmplifier.load();
            if (volume >= 0) {
                radio::post(radio::SpeakerVolume{static_cast<std::uint8_t>(volume), range});
            }
        }
        const std::uint32_t wait = speaker.update(os::nowMs());
        Message message;
        const bool received = inbox.receive(message, wait == 0 ? IdleWaitMs : wait);
        speaker.setTransmitting(transmitterOn.load());
        if (!received) {
            continue;
        }
        lib::visit(lib::Overload{
                       [&](const Beep &b) { speaker.play(steps(b.sound), volume, os::nowMs()); },
                       [&](const Tone &t) {
                           if (speaker.transmitting()) {
                               log::info("audio") << "tone skipped: transmitting";
                               return;
                           }
                           const ToneStep step{t.hz, t.ms};
                           speaker.play({&step, 1}, volume > 0 ? volume : 1, os::nowMs());
                           log::info("audio") << "tone " << t.hz << " Hz, " << t.ms << " ms at level " << (volume > 0 ? volume : 1);
                       },
                       [&](const VolumeKnob &k) {
                           const int step = services::volumeStep(k.permille);
                           if (step != volume) {
                               volume = step;
                               log::info("audio") << "volume " << step;
                               radio::post(radio::SpeakerVolume{static_cast<std::uint8_t>(step), range});
                           }
                       },
                       [&](const ReceiveAudio &r) {
                           receiveWanted = r.on;
                           log::info("audio") << "receive audio " << (r.on ? "on" : "off");
                       },
                       [](const StateChanged &) {},
                   },
            message);
    }
}

} // namespace

void start(services::AudioHardware &h)
{
    hardware = &h;
    audioTask.start("audio", 6, audioMain, nullptr);
}

bool post(const Message &message)
{
    return hardware != nullptr && inbox.send(message);
}

void setTransmitting(bool on)
{
    transmitterOn.store(on);
    post(StateChanged{});
}

void setKeepAmplifier(bool on)
{
    keepAmplifier.store(on);
    post(StateChanged{});
}

bool amplifierKept()
{
    return keepAmplifier.load();
}

void setVolumeRange(services::VolumeRange range)
{
    volumeRange.store(range);
    post(StateChanged{});
}

} // namespace dmm::app::audio
