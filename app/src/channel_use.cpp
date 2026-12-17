// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Tommi Tauriainen

#include "channel_use.h"

#include <cstring>

namespace dmm::app::radio {

namespace {

// Names every field of a channel, so that a field added to Channel stops
// the build here until keepsTransmission() and receivesAlike() below are
// checked for it: a field they leave out is kept through a transmission or
// a receive.
[[maybe_unused]] void namesEveryField(const services::Channel &c)
{
    [[maybe_unused]] const auto &[receiveHz, transmitHz, mode, power, wide, receiveOnly, receiveTone, transmitTone,
        squelchMode, transmitPermit, dmr, roaming, name] = c;
}

} // namespace

bool receivesAlike(const services::Channel &now, std::uint8_t nowSquelch, const services::Channel &next,
    std::uint8_t nextSquelch)
{
    if (now.mode != next.mode || now.receiveHz != next.receiveHz || now.roaming != next.roaming) {
        return false;
    }
    // A DMR channel's receive set-up takes both frequencies and its DMR
    // settings; the squelch level, mode and width are for FM only.
    if (next.digital()) {
        return now.transmitHz == next.transmitHz && now.dmr == next.dmr;
    }
    const bool toneNow = services::opensOnTone(now.squelchMode);
    const bool toneNext = services::opensOnTone(next.squelchMode);
    return now.wide == next.wide && nowSquelch == nextSquelch && toneNow == toneNext &&
        (!toneNext || now.receiveTone == next.receiveTone);
}

bool keepsTransmission(const services::Channel &now, const services::Channel &next, bool chosen)
{
    return !chosen && now.receiveHz == next.receiveHz && now.transmitHz == next.transmitHz && now.mode == next.mode &&
        now.wide == next.wide && now.receiveOnly == next.receiveOnly && now.receiveTone == next.receiveTone &&
        now.transmitTone == next.transmitTone && now.transmitPermit == next.transmitPermit && now.dmr == next.dmr &&
        now.roaming == next.roaming && std::strncmp(now.name, next.name, sizeof now.name) == 0;
}

bool callGoesOn(bool inUse, bool newZoneWaiting, const services::Channel &now, const services::Channel &next,
    bool chosen)
{
    return inUse && !newZoneWaiting && keepsTransmission(now, next, chosen);
}

} // namespace dmm::app::radio
