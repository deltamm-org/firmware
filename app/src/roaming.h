// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Tommi Tauriainen

#pragma once

// The radio task's roaming: the roaming zone, the repeater in use, searches
// and moves. Runs in the radio task only, apart from what radio.h gives other
// tasks.

#include "dmm/services/codeplug.h"

#include <optional>

namespace dmm::app::radio::roam {

enum class SearchCause : std::uint8_t
{
    Asked, // a key, the menu or the console
    Ptt,   // no repeater for a call
};

/// A roaming channel is in use.
bool channel();
/// Another kind of channel is in use now.
void leave();
/// The repeater in use, -1 for none.
int inUse();
/// Tuned to the channel's own frequency, or the repeater in use's: not
/// away on a search or a check.
bool home();
/// A new roaming zone was given and waits for the next channel set-up.
bool newZoneWaiting();
/// A channel is set; @p chosen: the user chose it, not only changed its
/// settings. A chosen channel starts on its own repeater, unless a roaming
/// channel names the same repeater as the roaming channel set before it:
/// then the repeater in use stays. Settings changes keep it too, and so
/// does a roaming channel whose dual watch side changed (@p swapped) after
/// another roaming channel.
void useChannel(const services::Channel &c, bool chosen, bool swapped = false);
/// Shows the repeater in use, or that a search runs.
void show(bool searching);

/// The receiver is on the dual watch side roaming does not work for (true),
/// or back on the one it works for: meanwhile roaming hears nothing, and
/// an open reading of the repeater in use pauses as for a check. Back from
/// a stay longer than a battery save cycle with a look at each side, the
/// time away does not count as silence of the repeater in use. Roaming
/// works for the main side's channel, or for the other side's when only
/// that one roams.
void watchingOther(bool other);
/// A reading of the repeater in use began less than @p firstMs ago and
/// has too few bursts yet: dual watch keeps the receiver on roaming's side
/// for them.
bool readingStarting(std::uint32_t firstMs);
/// A noise reading of the repeater in use's channel is due: roaming takes
/// one while it is quiet, every so often.
bool noiseDue();
/// Back on the side roaming works for: the radio works through the
/// repeater in use again, as set before; the receiver follows at the next
/// receive.
void retune();
/// What a roaming channel listens on away from the main side.
struct Through
{
    std::uint32_t receiveHz;
    std::uint32_t transmitHz;
    std::uint8_t colourCode;
};
/// Where roaming channel @p c, on the dual watch's other side, listens:
/// through the repeater in use, the main side's or its own, on the
/// repeater's colour code or @p c's own where the repeater leaves it to
/// the channel. Nothing when @p c does not roam, or there is no repeater
/// in use: @p c's own frequencies then.
std::optional<Through> through(const services::Channel &c);

/// What the radio hears on the frequency it is tuned to: DMR slot timing;
/// its level, once the timing is verified; a burst with @p colourCode, of a
/// call (@p call) or of an idle transmission, heard at @p dbm.
void slotTiming();
void level(int dbm);
void burst(std::uint8_t colourCode, bool call, int dbm);
/// The level on it with no DMR carrier there.
void quiet(int dbm);
/// A call of interest on the repeater in use (one for this radio, or this
/// radio's own transmission) goes on, or has just ended: no listening until
/// the gap between overs has passed from then.
void callHeard();
/// The call on the repeater in use is for others: listening goes on.
void otherCall();

/// The repeater in use did not answer a call's wake-ups.
void unanswered();
/// Tries the roaming zone's repeaters, most likely first, until one is good,
/// and works through the best that answered. @p skipCurrent leaves out the
/// repeater in use, which has just failed to answer. True when one did.
bool search(SearchCause cause, bool skipCurrent = false);
/// A search asked for by the user.
void searchNow();
/// Debug feature: zone position @p position becomes the repeater in use.
void use(std::uint8_t position);
/// Debug feature: every repeater heard is forgotten.
void forget();
/// Auto roaming: whether the radio listens to the other repeaters and moves
/// to a better one by itself.
void setAutomatic(bool on);
void setup(const services::RoamingSettings &settings);
void logStatus();
/// Roaming between calls; called on every turn of the radio task.
/// @p shared: dual watch moves the receiver between roaming's side and
/// another, which a search then leaves for a few checks at a time only.
void step(bool shared);
/// A search pass waits for a look at the other watched side.
bool wantsLook();
/// A burst of passes over the zone runs now, back to back: the receiver
/// stays awake for it.
bool inBurst();

} // namespace dmm::app::radio::roam
