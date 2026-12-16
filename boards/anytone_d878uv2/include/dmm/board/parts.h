// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Tommi Tauriainen

#pragma once

// The D878UVII's parts that the app uses as concrete types.

#include "dmm/board/board_battery.h"
#include "dmm/board/board_gps.h"
#include "dmm/board/board_input.h"
#include "dmm/board/board_rtc.h"
#include "dmm/services/casic_receiver.h"
#include "dmm/services/d878uv2_bands.h"
#include "dmm/services/d878uv2_calibration.h"
#include "dmm/services/d878uv2_programming.h"
#include "dmm/services/d878uv2_settings_store.h"
#include "dmm/services/programming.h"
#include "dmm/services/rda1846_transceiver.h"
#include "dmm/services/sct3258_baseband.h"
#include "dmm/services/settings_store.h"
#include "dmm/services/usb_channel.h"

namespace dmm::board {

using Fm = services::Rda1846Transceiver;
using Baseband = services::Sct3258Baseband;
using Calibration = services::D878Uv2Calibration;
using Bands = services::D878Uv2Bands;
using Programming = services::D878Uv2Programming;
using SettingsStore = services::D878Uv2SettingsStore;
using Input = ::board::BoardInput;
using Battery = ::board::BoardBattery;
using DataChannel = services::UsbChannel;
using GpsReceiver = services::CasicReceiver;
using Gps = ::board::BoardGps;
using Rtc = ::board::BoardRtc;

/// The reference for roaming at @p hz: repeater levels are judged in dB
/// above it. -100 dBm on both bands, selected based on simulation and field
/// testing. A reference for the thresholds, not the receiver's noise floor.
constexpr int RoamingFloor70cmDbm = -100;
constexpr int RoamingFloor2mDbm = -100;
constexpr int roamingFloorDbm(std::uint32_t hz)
{
    return hz > 300'000'000 ? RoamingFloor70cmDbm : RoamingFloor2mDbm;
}

/// The only frequencies the radio may transmit on: the amateur 2 m and
/// 70 cm bands, as wide as any region has them. The radio's own band
/// setting narrows them further.
inline constexpr services::FrequencyRanges TransmitWithin{{144'000'000, 148'000'000}, {420'000'000, 450'000'000}};

static_assert(services::FmTransceiver<Fm>);
static_assert(services::Baseband<Baseband>);
static_assert(services::Calibration<Calibration>);
static_assert(services::BandLimits<Bands>);
static_assert(services::Programming<Programming>);
static_assert(services::SettingsStore<SettingsStore>);
static_assert(services::InputDevices<Input>);
static_assert(services::BatterySensor<Battery>);
static_assert(services::ByteChannel<DataChannel>);
static_assert(services::GpsPort<Gps>);
static_assert(services::GpsReceiver<GpsReceiver>);
static_assert(services::RealTimeClock<Rtc>);

} // namespace dmm::board
