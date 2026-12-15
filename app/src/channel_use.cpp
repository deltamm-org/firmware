// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Tommi Tauriainen

#include "channel_use.h"

namespace dmm::app::radio {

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

} // namespace dmm::app::radio
