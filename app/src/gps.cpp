// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Henri Lavikainen

#include "gps.h"

#include "radio.h"
#include "system.h"
#include "ui.h"

#include "dmm/lib/format.h"
#include "dmm/lib/variant.h"
#include "dmm/os/os.h"
#include "dmm/services/clock.h"
#include "dmm/services/gps_schedule.h"
#include "dmm/services/gps_supply.h"
#include "dmm/services/log.h"
#include "dmm/services/nmea.h"

#include <cstdlib>

namespace dmm::app::gps {

namespace {

namespace log = services::log;
using services::GpsFix;
using services::GpsSupply;
using services::NmeaParser;

board::Gps *port = nullptr;
board::GpsReceiver receiver;
os::Task<640> gpsTask;
os::Queue<Message, 4> inbox;

constexpr os::Ticks PollMs = 50;
// How often the clock wants a fresh GPS time.
constexpr std::uint32_t ClockNeedMs = 60 * 60'000;
// The clock follows GPS time when it is this far off, at most this often.
constexpr std::int64_t ClockToleranceS = 2;
constexpr os::Ticks ClockSetEveryMs = 60'000;

// Sets the clock from a fix's UTC time and date when it is off.
void followGpsTime(const GpsFix &f, os::Ticks &lastSet, bool &everSet)
{
    if (!f.valid || !f.timeValid || !f.dateValid) {
        return;
    }
    if (everSet && os::nowMs() - lastSet < ClockSetEveryMs) {
        return;
    }
    const std::uint32_t utc = services::secondsSince1970({f.year, f.month, f.day, f.hour, f.minute, f.second});
    const auto now = system::utcNow();
    if (now && std::abs(static_cast<std::int64_t>(*now) - utc) < ClockToleranceS) {
        return;
    }
    system::setClock(utc, "GPS");
    lastSet = os::nowMs();
    everSet = true;
}

const char *clientName(services::GpsSchedule::Client client)
{
    switch (client) {
    case services::GpsSchedule::Client::Clock:
        return "clock";
    case services::GpsSchedule::Client::Screen:
        return "screen";
    case services::GpsSchedule::Client::Console:
        return "console";
    case services::GpsSchedule::Client::Count:
        break;
    }
    return "?";
}

void logFix(const GpsFix &f, std::string_view what)
{
    auto line = log::info("gps");
    line << what;
    if (f.valid) {
        line << services::latitudeText(f.latitudeE7).view() << ", " << services::longitudeText(f.longitudeE7).view() << ", "
             << f.altitudeDm / 10 << " m, ";
    } else {
        line << "no fix, ";
    }
    line << f.satellitesUsed << " of " << f.satellitesInView << " satellites";
    if (f.timeValid) {
        line << ", " << lib::zeroPadded(f.hour, 2) << ':' << lib::zeroPadded(f.minute, 2) << ':' << lib::zeroPadded(f.second, 2)
             << " UTC";
    }
}

void gpsMain(void *)
{
    NmeaParser parser;
    services::GpsSchedule schedule;
    // The supply was switched off as the radio started.
    GpsSupply supply(os::nowMs());
    bool enabled = false;
    // The schedule wants the receiver running.
    bool powered = false;
    bool raw = false;
    bool hadFix = false;
    bool fixChangePending = false;
    bool silentReported = false;
    std::uint32_t bytes = 0;
    std::uint32_t sentences = 0;
    os::Ticks clockSetAt = 0;
    bool clockEverSet = false;
    std::uint8_t systems = services::gps_systems::Gps | services::gps_systems::Beidou;
    // The receiver is set up once it answers after power-on.
    bool configured = false;
    lib::StaticString<NmeaParser::MaxSentence> lastText;

    schedule.setNeed(services::GpsSchedule::Client::Clock, ClockNeedMs);

    auto write = [&](std::span<const std::uint8_t> data) { port->write(data); };
    auto configure = [&] {
        receiver.configure(systems, write);
        configured = true;
        log::info("gps") << "receiver set up: " << services::gps_systems::name(systems);
    };

    auto tellUi = [&] {
        ui::post(ui::Gps{parser.fix(), enabled, powered && !silentReported, schedule.asleep(powered)});
    };

    auto powerUp = [&] {
        powered = true;
        silentReported = false;
        supply.setWanted(true);
    };
    auto powerDown = [&] {
        powered = false;
        supply.setWanted(false);
    };
    auto askSupply = [&](bool on) {
        if (!radio::post(radio::GpsPower{on})) {
            supply.notSent();
        }
    };
    // Switches the supply and the link as the supply decides.
    auto followSupply = [&] {
        const os::Ticks now = os::nowMs();
        switch (supply.update(now)) {
        case GpsSupply::Action::SwitchOn:
            askSupply(true);
            break;
        case GpsSupply::Action::SwitchOff:
            port->stop();
            askSupply(false);
            break;
        case GpsSupply::Action::OpenLink:
            port->start();
            parser = NmeaParser();
            hadFix = false;
            fixChangePending = false;
            configured = false;
            lastText.clear();
            break;
        case GpsSupply::Action::Restart:
            port->stop();
            askSupply(false);
            if (schedule.settling()) {
                // The fix is in and the receiver sleeps in a moment anyway;
                // it starts afresh at the next wake.
                log::debug("gps") << "receiver silent after the fix; off until the next wake";
                break;
            }
            log::warning("gps") << "no data from the receiver for " << GpsSupply::SilentMs / 1000 << " s (" << bytes
                                << " bytes so far); switching it off and on, try " << supply.restarts() << " of "
                                << GpsSupply::MaxRestarts;
            if (!silentReported) {
                silentReported = true;
                tellUi();
            }
            break;
        case GpsSupply::Action::GiveUp:
            log::warning("gps") << "no data from the receiver after " << GpsSupply::MaxRestarts
                                << " restarts; left as it is";
            if (!silentReported) {
                silentReported = true;
                tellUi();
            }
            break;
        case GpsSupply::Action::None:
            break;
        }
    };
    // Carries out what the schedule decides, and says why in the log.
    auto followSchedule = [&] {
        const os::Ticks now = os::nowMs();
        switch (schedule.update(now, powered)) {
        case services::GpsSchedule::Action::PowerOn:
            powerUp();
            log::info("gps") << "receiver on" << (schedule.continuous() ? "" : " for a fix");
            tellUi();
            break;
        case services::GpsSchedule::Action::PowerOff:
            powerDown();
            if (enabled) {
                log::info("gps") << "receiver asleep; wakes in " << (schedule.wakeAt() - now) / 1000 << " s";
            } else {
                log::info("gps") << "receiver off";
            }
            tellUi();
            break;
        case services::GpsSchedule::Action::None:
            break;
        }
    };

    while (!os::stopRequested()) {
        Message message;
        if (inbox.receive(message, PollMs)) {
            lib::visit(lib::Overload{
                           [&](const Power &p) {
                               if (p.on == enabled) {
                                   return;
                               }
                               enabled = p.on;
                               schedule.setEnabled(enabled);
                               log::info("gps") << (enabled ? "on" : "off");
                               tellUi();
                           },
                           [&](const PowerSave &p) {
                               schedule.setPowerSave(p.on);
                               log::info("gps") << "power saving " << (p.on ? "on" : "off");
                           },
                           [&](const Need &n) {
                               schedule.setNeed(n.client, n.intervalMs);
                               auto line = log::info("gps");
                               line << clientName(n.client) << " needs ";
                               if (n.intervalMs == 0) {
                                   line << "no position";
                               } else {
                                   line << "a position every " << n.intervalMs / 1000 << " s";
                               }
                           },
                           [&](const Report &) {
                               log::info("gps") << (enabled ? "on" : "off") << ", " << bytes << " bytes, " << sentences
                                                << " sentences, " << parser.badChecksums() << " bad, " << port->lostBytes()
                                                << " lost";
                               logFix(parser.fix(), "");
                               log::info("gps") << "systems " << services::gps_systems::name(systems)
                                                << (configured ? "" : " (receiver not set up yet)");
                               auto line = log::info("gps");
                               line << "receiver " << (powered ? "awake" : enabled ? "asleep"
                                                                                   : "off");
                               if (powered && !supply.linkOpen()) {
                                   line << " (supply switching)";
                               }
                               if (supply.restarts() != 0) {
                                   line << ", " << supply.restarts() << " restarts since the last position";
                               }
                               if (enabled) {
                                   line << (schedule.continuous() ? ", kept on" : ", sleeps between fixes");
                                   if (!powered && schedule.shortestNeed() != 0) {
                                       line << ", wakes in " << (schedule.wakeAt() - os::nowMs()) / 1000 << " s";
                                   }
                                   line << "; shortest need " << schedule.shortestNeed() / 1000 << " s, start lead "
                                        << schedule.leadMs() / 1000 << " s";
                               }
                           },
                           [&](const Raw &r) {
                               raw = r.on;
                               log::info("gps") << "raw sentences " << (raw ? "on" : "off");
                           },
                           [&](const Systems &s) {
                               systems = s.systems;
                               if (configured) {
                                   configure();
                               } else {
                                   log::info("gps") << "systems " << services::gps_systems::name(systems);
                               }
                           },
                           [&](const ChipCommand &c) {
                               if (!supply.linkOpen()) {
                                   log::info("gps") << "the receiver is off";
                               } else if (!receiver.debugCommand(c.text.view(), write)) {
                                   log::info("gps") << "unknown command, try help";
                               }
                           },
                           [&](const Supply &s) { supply.switched(s.on, os::nowMs()); },
                       },
                message);
        }
        followSchedule();
        if (!supply.linkOpen()) {
            followSupply();
            continue;
        }
        std::uint8_t buffer[128];
        for (;;) {
            const std::size_t n = port->read(buffer);
            if (n == 0) {
                break;
            }
            bytes += static_cast<std::uint32_t>(n);
            supply.data(os::nowMs());
            for (std::size_t i = 0; i < n; ++i) {
                const NmeaParser::Sentence s = parser.feed(static_cast<char>(buffer[i]));
                if (s == NmeaParser::Sentence::None) {
                    continue;
                }
                if (s != NmeaParser::Sentence::BadChecksum) {
                    ++sentences;
                }
                if (s != NmeaParser::Sentence::BadChecksum && !configured) {
                    configure();
                }
                if (raw) {
                    log::info("gps") << parser.lastSentence();
                } else if (s == NmeaParser::Sentence::Txt && parser.lastSentence() != lastText.view()) {
                    // Answers to commands, and status messages; a repeat is not logged again.
                    lastText.clear();
                    lastText << parser.lastSentence();
                    log::info("gps") << parser.lastSentence();
                }
                if (s != NmeaParser::Sentence::Rmc && s != NmeaParser::Sentence::Gga) {
                    continue;
                }
                supply.position();
                if (silentReported) {
                    silentReported = false;
                    log::info("gps") << "receiver sending again";
                }
                // A change of fix shows in RMC; it is logged once the GGA
                // with the same epoch's altitude and satellites has come too.
                if (s == NmeaParser::Sentence::Gga && fixChangePending) {
                    fixChangePending = false;
                    logFix(parser.fix(), hadFix ? "fix: " : "fix lost: ");
                }
                if (s == NmeaParser::Sentence::Rmc && parser.fix().valid != hadFix) {
                    hadFix = parser.fix().valid;
                    fixChangePending = true;
                }
                if (s == NmeaParser::Sentence::Rmc) {
                    followGpsTime(parser.fix(), clockSetAt, clockEverSet);
                }
                // A fix counts once the GGA of the same second is in, so the
                // receiver is not switched off before the fix is logged.
                if (s == NmeaParser::Sentence::Gga && parser.fix().valid) {
                    schedule.fix(os::nowMs());
                }
                tellUi();
            }
        }
        // Silence is judged only after the bytes waiting are read, so a task
        // held up for a while does not take the receiver for silent.
        followSupply();
    }
}

} // namespace

void start(board::Gps &p)
{
    port = &p;
    gpsTask.start("gps", 3, gpsMain, nullptr);
}

const char *debugHelp()
{
    return receiver.debugHelp();
}

bool post(const Message &message)
{
    if (port == nullptr) {
        return false;
    }
    return inbox.send(message);
}

} // namespace dmm::app::gps
