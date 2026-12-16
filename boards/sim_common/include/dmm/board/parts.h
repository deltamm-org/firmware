// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Tommi Tauriainen

#pragma once

// The simulators' parts that the app uses as concrete types: the radio's
// calibration format with sample data, no baseband and no data port.

#include "sim_battery.h"
#include "sim_fm.h"
#include "sim_gps.h"
#include "sim_input.h"
#include "sim_rtc.h"

#include "dmm/services/baseband.h"
#include "dmm/services/casic_receiver.h"
#include "dmm/services/d878uv2_bands.h"
#include "dmm/services/d878uv2_calibration.h"
#include "dmm/services/d878uv2_programming.h"
#include "dmm/services/d878uv2_settings_store.h"
#include "dmm/services/programming.h"
#include "dmm/services/settings_store.h"
#include "dmm/services/usb_channel.h"

namespace dmm::board {

using Fm = SimFm;
using Baseband = services::NoBaseband;
using Calibration = services::D878Uv2Calibration;
using Bands = services::D878Uv2Bands;
using Programming = services::D878Uv2Programming;
using SettingsStore = services::D878Uv2SettingsStore;
using Input = SimInput;
using Battery = SimBattery;
// No data port: the platform's pointer stays empty.
using DataChannel = services::UsbChannel;
using GpsReceiver = services::CasicReceiver;
using Gps = SimGps;
using Rtc = SimRtc;

/// The floor for roaming: repeater levels are judged in dB above it. The
/// simulator hears nothing anywhere.
constexpr int roamingFloorDbm(std::uint32_t)
{
    return -120;
}

/// The only frequencies the radio may transmit on: the amateur 2 m and
/// 70 cm bands, as wide as any region has them. The radio's own band
/// setting narrows them further.
inline constexpr services::FrequencyRanges TransmitWithin{{144'000'000, 148'000'000}, {420'000'000, 450'000'000}};

static_assert(services::FmTransceiver<Fm>);
static_assert(services::Calibration<Calibration>);
static_assert(services::BandLimits<Bands>);
static_assert(services::Programming<Programming>);
static_assert(services::SettingsStore<SettingsStore>);
static_assert(services::InputDevices<Input>);
static_assert(services::BatterySensor<Battery>);
static_assert(services::GpsPort<Gps>);
static_assert(services::GpsReceiver<GpsReceiver>);
static_assert(services::RealTimeClock<Rtc>);

} // namespace dmm::board
