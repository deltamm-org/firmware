// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Tommi Tauriainen

#include "dmm/app/app.h"

#include "audio.h"
#include "gps.h"
#include "input.h"
#include "radio.h"
#include "system.h"
#include "ui.h"

#include "dmm/lib/format.h"
#include "dmm/lib/strings.h"
#include "dmm/os/os.h"
#include "dmm/services/clock.h"
#include "dmm/services/data_link.h"
#include "dmm/services/log.h"
#include "dmm/services/microphone_gain.h"
#include "dmm/version.h"

#include <optional>
#include <string_view>

namespace dmm::app {

namespace {

// Console commands for testing (zone, channel, the repeater in use); left
// out of builds configured without DMM_DEBUG_COMMANDS.
#ifdef DMM_DEBUG_COMMANDS
constexpr bool DebugCommands = true;
#else
constexpr bool DebugCommands = false;
#endif

namespace log = services::log;

Platform *platform = nullptr;

os::Task<512> linkTask;

constexpr os::Ticks LinkStepMs = 20;
// In program mode, how long the link task goes on without a sleep.
constexpr os::Ticks ProgrammingTurnMs = 50;

// Sends what is queued, then gives USB time to carry it out, before the
// console does something that ends this run.
void flushLog()
{
    if (platform->logSink.ready()) {
        log::drain(platform->logSink);
    }
    os::sleepMs(100);
}

// A number at the end of @p command after @p prefix, or -1.
int numberAfter(std::string_view command, std::string_view prefix)
{
    if (!lib::startsWith(command, prefix) || command.size() == prefix.size() || command.size() > prefix.size() + 4) {
        return -1;
    }
    int value = 0;
    command.remove_prefix(prefix.size());
    for (char c : command) {
        if (c < '0' || c > '9') {
            return -1;
        }
        value = value * 10 + (c - '0');
    }
    return value;
}

// A hexadecimal number after @p prefix, or -1.
std::int64_t hexAfter(std::string_view command, std::string_view prefix)
{
    if (!lib::startsWith(command, prefix) || command.size() == prefix.size() || command.size() > prefix.size() + 8) {
        return -1;
    }
    command.remove_prefix(prefix.size());
    std::int64_t value = 0;
    for (char c : command) {
        const int digit = c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10
            : c >= 'A' && c <= 'F'                                              ? c - 'A' + 10
                                                                                : -1;
        if (digit < 0) {
            return -1;
        }
        value = value * 16 + digit;
    }
    return value;
}

// Up to @p count numbers separated by single spaces after @p prefix, in
// @p base (10 or 16). False unless exactly @p count are there.
// The key lock settings the console last sent; the ui starts with the
// same defaults.
services::KeyLockSettings lockSettings;

// "lock set <item> on|off": changes one item of lockSettings; false when
// the command is not one of these.
bool lockSetting(std::string_view command)
{
    struct Item
    {
        std::string_view name;
        bool services::KeyLockSettings::*field;
    };
    constexpr Item Items[] = {{"knob", &services::KeyLockSettings::knob}, {"keypad", &services::KeyLockSettings::keypad},
        {"side", &services::KeyLockSettings::side}, {"forced", &services::KeyLockSettings::forced}};
    constexpr std::string_view Prefix = "lock set ";
    if (!lib::startsWith(command, Prefix)) {
        return false;
    }
    command.remove_prefix(Prefix.size());
    for (const Item &item : Items) {
        for (const bool on : {true, false}) {
            lib::StaticString<24> text;
            text << item.name << (on ? " on" : " off");
            if (command == text.view()) {
                lockSettings.*item.field = on;
                return true;
            }
        }
    }
    return false;
}

// "fm power low|mid|high|turbo" as 0..3, else -1.
int powerLevel(std::string_view command)
{
    constexpr std::string_view Names[] = {"fm power low", "fm power mid", "fm power high", "fm power turbo"};
    for (int i = 0; i < 4; ++i) {
        if (command == Names[i]) {
            return i;
        }
    }
    return -1;
}

// A frequency in kHz with up to three decimals ("145637.5"), as Hz; nothing
// if @p word is not one or is below 100 MHz.
std::optional<std::uint32_t> khzToHz(std::string_view word)
{
    const std::size_t dot = word.find('.');
    const std::string_view whole(word.data(), dot == std::string_view::npos ? word.size() : dot);
    const auto khz = lib::parseNumber(whole, 10);
    if (!khz || *khz < 100'000 || *khz > 999'999) {
        return std::nullopt;
    }
    std::uint32_t hz = static_cast<std::uint32_t>(*khz) * 1000;
    if (dot != std::string_view::npos) {
        const std::string_view fraction(word.data() + dot + 1, word.size() - dot - 1);
        if (fraction.empty() || fraction.size() > 3) {
            return std::nullopt;
        }
        std::uint32_t scale = 100;
        for (const char c : fraction) {
            if (c < '0' || c > '9') {
                return std::nullopt;
            }
            hz += static_cast<std::uint32_t>(c - '0') * scale;
            scale /= 10;
        }
    }
    return hz;
}

// "<prefix><kHz>" as Hz.
std::optional<std::uint32_t> frequencyAfter(std::string_view command, std::string_view prefix)
{
    if (!lib::startsWith(command, prefix)) {
        return std::nullopt;
    }
    return khzToHz(std::string_view(command.data() + prefix.size(), command.size() - prefix.size()));
}

// "dmr rx <kHz> <colour code> <slot>".
std::optional<radio::DmrReceive> dmrReceiveCommand(std::string_view command)
{
    std::string_view rest = command;
    if (lib::takeWord(rest) != "dmr" || lib::takeWord(rest) != "rx") {
        return std::nullopt;
    }
    const auto hz = khzToHz(lib::takeWord(rest));
    const auto cc = lib::parseNumber(lib::takeWord(rest), 10);
    const auto slot = lib::parseNumber(lib::takeWord(rest), 10);
    if (!hz || !cc || *cc > 15 || !slot || *slot > 2 || !rest.empty()) {
        return std::nullopt;
    }
    return radio::DmrReceive{*hz, static_cast<std::uint8_t>(*cc), static_cast<std::uint8_t>(*slot)};
}

bool numbersAfter(std::string_view command, std::string_view prefix, int base, std::int32_t *out, std::size_t count)
{
    if (!lib::startsWith(command, prefix)) {
        return false;
    }
    command.remove_prefix(prefix.size());
    for (std::size_t i = 0; i < count; ++i) {
        const std::size_t end = command.find(' ');
        // Not substr(): its range check would pull in exception code.
        const std::string_view word(command.data(), end == std::string_view::npos ? command.size() : end);
        if (word.empty() || word.size() > 6) {
            return false;
        }
        std::int32_t value = 0;
        for (char c : word) {
            const int digit = c >= '0' && c <= '9' ? c - '0' : base == 16 && c >= 'a' && c <= 'f' ? c - 'a' + 10
                                                                                                  : -1;
            if (digit < 0) {
                return false;
            }
            value = value * base + digit;
        }
        out[i] = value;
        const bool last = i + 1 == count;
        if (last != (end == std::string_view::npos)) {
            return false;
        }
        if (!last) {
            command.remove_prefix(end + 1);
        }
    }
    return true;
}

// "fm tone tx|rx <tone>": off, a CTCSS tone in 0.1 Hz (600..2600), or a
// DCS code as d and three octal digits, then n (normal, the default) or i
// (inverted).
bool toneCommand(std::string_view command, radio::FmTone &out)
{
    using services::Tone;
    std::string_view rest = command;
    if (lib::takeWord(rest) != "fm" || lib::takeWord(rest) != "tone") {
        return false;
    }
    const std::string_view direction = lib::takeWord(rest);
    if (direction != "tx" && direction != "rx") {
        return false;
    }
    out.transmit = direction == "tx";
    const std::string_view value = lib::takeWord(rest);
    if (!rest.empty()) {
        return false;
    }
    if (value == "off") {
        out.tone = Tone{};
        return true;
    }
    if ((value.size() == 4 || value.size() == 5) && value[0] == 'd') {
        const char suffix = value.size() == 5 ? value[4] : 'n';
        bool octal = true;
        for (std::size_t i = 1; i <= 3; ++i) {
            octal = octal && value[i] >= '0' && value[i] <= '7';
        }
        if (!octal || (suffix != 'n' && suffix != 'i')) {
            return false;
        }
        const auto bits = static_cast<std::uint16_t>((value[1] - '0') << 6 | (value[2] - '0') << 3 | (value[3] - '0'));
        out.tone = Tone{Tone::Kind::Dcs, bits, suffix == 'i'};
        return true;
    }
    const auto deciHz = lib::parseNumber(value, 10);
    if (deciHz && *deciHz >= 600 && *deciHz <= 2600) {
        out.tone = Tone{Tone::Kind::Ctcss, static_cast<std::uint16_t>(*deciHz), false};
        return true;
    }
    return false;
}

// Hands @p command without its first @p prefixLength characters to one
// chip's own console commands.
bool chipCommand(radio::ChipCommand::Chip chip, std::string_view command, std::size_t prefixLength)
{
    radio::ChipCommand c{chip, {}};
    c.text << std::string_view(command.data() + prefixLength, command.size() - prefixLength);
    return !c.text.truncated() && radio::post(c);
}

// The radio and audio console commands; false if @p command is none of
// them.
bool radioCommand(std::string_view command)
{
    using Gain = ui::MicrophoneGain;
    std::int32_t n[3] = {};
    bool posted = true;
    if (command == "bb") {
        posted = radio::post(radio::Info{});
    } else if (command == "bb restart") {
        posted = radio::post(radio::Restart{});
    } else if (numbersAfter(command, "bbtone ", 10, n, 2) && n[0] > 0 && n[0] <= 8000 && n[1] > 0 && n[1] <= 10000) {
        posted = radio::post(radio::ChipTone{static_cast<std::uint16_t>(n[0]), static_cast<std::uint16_t>(n[1])});
    } else if (command == "roam") {
        posted = radio::post(radio::RoamStatus{});
    } else if (command == "roam now") {
        posted = radio::post(radio::RoamNow{});
    } else if (DebugCommands && numbersAfter(command, "roam use ", 10, n, 1) && n[0] >= 1 && n[0] <= 255) {
        // Debug feature: sets the repeater in use (1-based, as logged).
        posted = radio::post(radio::RoamUse{static_cast<std::uint8_t>(n[0] - 1)});
    } else if (DebugCommands && command == "roam forget") {
        // Debug feature: a search then follows the roaming zone's order.
        posted = radio::post(radio::RoamForget{});
    } else if (command == "roam auto on" || command == "roam auto off") {
        posted = ui::post(ui::SetAutoRoaming{command == "roam auto on"});
    } else if (command == "dmr tg off") {
        posted = radio::post(radio::DmrTarget{{}});
    } else if (lib::startsWith(command, "dmr tg ") || lib::startsWith(command, "dmr pc ")) {
        const auto id = lib::parseNumber(std::string_view(command.data() + 7, command.size() - 7), 10);
        if (!id || *id <= 0 || *id > 0xFFFFFF) {
            return false;
        }
        using services::dmr::CallType;
        const CallType type = lib::startsWith(command, "dmr tg ") ? CallType::Group : CallType::Private;
        posted = radio::post(radio::DmrTarget{{type, static_cast<std::uint32_t>(*id)}});
    } else if (lib::startsWith(command, "dmr id ")) {
        const auto id = lib::parseNumber(std::string_view(command.data() + 7, command.size() - 7), 10);
        if (!id || *id < 0 || *id > 0xFFFFFF) {
            return false;
        }
        posted = radio::post(radio::DmrOwnId{static_cast<std::uint32_t>(*id)});
    } else if (const auto dmr = dmrReceiveCommand(command)) {
        posted = radio::post(*dmr);
    } else if (const auto rx = frequencyAfter(command, "fm rx ")) {
        posted = radio::post(radio::FmReceive{*rx, false});
    } else if (const auto rxw = frequencyAfter(command, "fm rxw ")) {
        posted = radio::post(radio::FmReceive{*rxw, true});
    } else if (command == "fm off") {
        posted = radio::post(radio::FmIdle{});
    } else if (command == "fm tx off") {
        posted = radio::post(radio::FmTransmitFrequency{0});
    } else if (const auto tx = frequencyAfter(command, "fm tx ")) {
        posted = radio::post(radio::FmTransmitFrequency{*tx});
    } else if (radio::FmTone tone{}; toneCommand(command, tone)) {
        posted = radio::post(tone);
    } else if (const int level = powerLevel(command); level >= 0) {
        posted = radio::post(radio::FmPower{static_cast<services::PowerLevel>(level)});
    } else if (command == "fm txaudio both" || command == "fm txaudio bb" || command == "fm txaudio direct") {
        using Route = radio::FmTransmitAudio::Route;
        const Route route = command == "fm txaudio bb" ? Route::Baseband : command == "fm txaudio direct" ? Route::Direct
                                                                                                          : Route::Both;
        posted = radio::post(radio::FmTransmitAudio{route});
    } else if (numbersAfter(command, "fm tot ", 10, n, 1) && n[0] >= 5 && n[0] <= 600) {
        posted = radio::post(radio::FmTimeout{static_cast<std::uint16_t>(n[0])});
    } else if (command == "lock" || command == "unlock") {
        posted = ui::post(ui::SetKeyLock{command == "lock"});
    } else if (command == "lock status") {
        posted = ui::post(ui::KeyLockReport{});
    } else if (DebugCommands && command == "channel") {
        // Debug feature: channel and zone selection from the console.
        posted = ui::post(ui::SelectChannel{ui::SelectChannel::KeepZone, 0});
    } else if (DebugCommands && numbersAfter(command, "channel ", 10, n, 1) && n[0] >= 1 && n[0] <= 4000) {
        posted = ui::post(ui::SelectChannel{ui::SelectChannel::KeepZone, static_cast<std::uint16_t>(n[0])});
    } else if (DebugCommands && numbersAfter(command, "zone ", 10, n, 2) && n[0] < ui::SelectChannel::KeepZone && n[1] >= 1 &&
        n[1] <= 4000) {
        posted = ui::post(ui::SelectChannel{static_cast<std::uint8_t>(n[0]), static_cast<std::uint16_t>(n[1])});
    } else if (DebugCommands && numbersAfter(command, "zone ", 10, n, 1) && n[0] < ui::SelectChannel::KeepZone) {
        posted = ui::post(ui::SelectChannel{static_cast<std::uint8_t>(n[0]), 0});
    } else if (lockSetting(command)) {
        posted = ui::post(ui::KeyLockSettings{lockSettings});
    } else if (numbersAfter(command, "lock auto ", 10, n, 1) && n[0] <= 3600) {
        lockSettings.autoLockMs = static_cast<std::uint32_t>(n[0]) * 1000;
        posted = ui::post(ui::KeyLockSettings{lockSettings});
    } else if (command == "save") {
        posted = radio::post(radio::BatterySaveStatus{});
    } else if (command == "dual") {
        posted = radio::post(radio::DualWatchStatus{});
    } else if (command == "dual on" || command == "dual off") {
        posted = ui::post(ui::SetDualWatch{command == "dual on"});
    } else if (command == "ab") {
        posted = ui::post(ui::SwapSides{});
    } else if (numbersAfter(command, "ptt ", 10, n, 1) && n[0] >= 100 && n[0] <= 10'000) {
        posted = radio::post(radio::PttFor{static_cast<std::uint16_t>(n[0])});
    } else if (numbersAfter(command, "save ", 10, n, 1) && n[0] <= 2) {
        posted = ui::post(ui::BatterySave{static_cast<std::uint8_t>(n[0])});
    } else if (command == "fm status") {
        posted = radio::post(radio::FmStatus{});
    } else if (numbersAfter(command, "fm sq ", 10, n, 1) && n[0] <= 5) {
        posted = radio::post(radio::FmSquelch{static_cast<std::uint8_t>(n[0])});
    } else if (command == "mic gain") {
        posted = ui::post(ui::MicrophoneGain{Gain::Unchanged, Gain::Unchanged});
    } else if (command == "mic gain dmr codeplug") {
        posted = ui::post(ui::MicrophoneGain{Gain::FromCodeplug, Gain::Unchanged});
    } else if (command == "mic gain fm codeplug") {
        posted = ui::post(ui::MicrophoneGain{Gain::Unchanged, Gain::FromCodeplug});
    } else if (numbersAfter(command, "mic gain dmr ", 10, n, 1) && n[0] <= services::microphone_gain::MaxDigitalDb) {
        posted = ui::post(ui::MicrophoneGain{static_cast<std::int8_t>(n[0]), Gain::Unchanged});
    } else if (numbersAfter(command, "mic gain fm ", 10, n, 1) && n[0] <= services::microphone_gain::MaxFmDb) {
        posted = ui::post(ui::MicrophoneGain{Gain::Unchanged, static_cast<std::int8_t>(n[0])});
    } else if (command == "mic on" || command == "mic off") {
        posted = radio::post(radio::Microphone{command == "mic on"});
    } else if (numbersAfter(command, "beep ", 10, n, 2) && n[0] > 0 && n[0] <= 8000 && n[1] > 0 && n[1] <= 10000) {
        posted = audio::post(audio::Tone{static_cast<std::uint16_t>(n[0]), static_cast<std::uint16_t>(n[1])});
    } else if (command == "rx on" || command == "rx off") {
        posted = audio::post(audio::ReceiveAudio{command == "rx on"});
    } else if (lib::startsWith(command, "fm ")) {
        posted = chipCommand(radio::ChipCommand::Chip::Fm, command, 3);
    } else if (lib::startsWith(command, "bb ")) {
        posted = chipCommand(radio::ChipCommand::Chip::Baseband, command, 3);
    } else {
        return false;
    }
    if (!posted) {
        log::info("console") << "no such hardware, or it is busy";
    }
    return true;
}

void storageInfo()
{
    if (platform->storage == nullptr) {
        log::info("console") << "no storage";
        return;
    }
    const services::StorageInfo i = platform->storage->info();
    log::info("console") << "storage: " << (i.present ? "present" : "missing") << ", id " << lib::hex(i.maker, 2) << " "
                         << lib::hex(i.device, 2) << ", " << i.sizeBytes << " bytes, remapped blocks " << i.remappedBlocks;
}

// Logs 16 bytes of storage from @p address, through the remap table.
void peek(std::uint32_t address)
{
    if (platform->storage == nullptr) {
        log::info("console") << "no storage";
        return;
    }
    std::uint8_t bytes[16];
    const services::StorageResult r = platform->storage->read(address, bytes);
    auto line = log::info("console");
    line << lib::hex(address) << ":";
    for (std::uint8_t b : bytes) {
        line << ' ' << lib::hex(b, 2);
    }
    line << " (" << services::resultName(r) << ")";
}

// "YYYY-MM-DD HH:MM:SS" as UTC seconds since 1970, or nothing.
std::optional<std::uint32_t> parseDateTime(std::string_view text)
{
    constexpr std::string_view Shape = "0000-00-00 00:00:00";
    if (text.size() != Shape.size()) {
        return std::nullopt;
    }
    for (std::size_t i = 0; i < Shape.size(); ++i) {
        const bool digit = text[i] >= '0' && text[i] <= '9';
        if (Shape[i] == '0' ? !digit : text[i] != Shape[i]) {
            return std::nullopt;
        }
    }
    auto number = [&](std::size_t at, std::size_t length) {
        unsigned v = 0;
        for (std::size_t i = at; i < at + length; ++i) {
            v = v * 10 + static_cast<unsigned>(text[i] - '0');
        }
        return v;
    };
    services::DateTime t;
    t.year = static_cast<std::uint16_t>(number(0, 4));
    t.month = static_cast<std::uint8_t>(number(5, 2));
    t.day = static_cast<std::uint8_t>(number(8, 2));
    t.hour = static_cast<std::uint8_t>(number(11, 2));
    t.minute = static_cast<std::uint8_t>(number(14, 2));
    t.second = static_cast<std::uint8_t>(number(17, 2));
    if (t.year < 1970 || t.year > 2105 || t.month < 1 || t.month > 12 || t.day < 1 || t.day > 31 || t.hour > 23 || t.minute > 59 ||
        t.second > 59) {
        return std::nullopt;
    }
    const std::uint32_t s = services::secondsSince1970(t);
    // A day past the month's end comes back as another date.
    if (services::dateTime(s) != t) {
        return std::nullopt;
    }
    return s;
}

void runCommand(std::string_view command)
{
    log::info("console") << "> " << command;
    if (command == "help") {
        log::info("console") << "commands: help, fault, hang, restart, battery, autooff <min>, storage, peek <hex addr>, "
                                "light 0-5, pattern, logview, keytest, text, panel on|off, beep <hz> <ms>, rx on|off, bb, bb restart, "
                                "bbtone <hz> <ms>, "
                                "fm rx|rxw <kHz[.ddd]> (12.5|25 kHz), fm off, fm sq 0-5, fm status, fm tx <kHz>|off, fm tone tx|rx off|<0.1 Hz>|d<octal>[n|i], fm power low|mid|high|turbo, fm tot <s>, fm txaudio both|bb|direct, dmr rx <kHz> <colour code> <slot 1|2, 0 = both direct>, dmr tg|pc <id>, dmr tg off, dmr id <id>, dmr level on|off, roam, roam now, roam auto on|off, ptt <100-10000 ms>, mic on|off, mic gain [dmr 0-30|codeplug, fm 0-24|codeplug] (dB, kept), log debug on|off, lock, unlock, lock status, lock set knob|keypad|side|forced on|off, lock auto <s>, save [0-2], dual [on|off], dual log on|off, ab (swap sides), light time <s>, settings";
        if constexpr (DebugCommands) {
            log::info("console") << "debug: channel [n], zone <n> [channel], roam use <n>, roam forget";
        }
        log::info("console") << "FM chip: " << platform->fm.debugHelp();
        if (const char *board = platform->system.debugHelp()) {
            log::info("console") << "board: " << board;
        }
        withBaseband(platform->baseband, [](auto &b) { log::info("console") << "baseband chip: " << b.debugHelp(); });
        log::info("console") << "gps: gps, gps on|off, gps raw on|off, gps need <s>; clock: time, time set YYYY-MM-DD HH:MM:SS (UTC)";
        log::info("console") << "GPS receiver: " << gps::debugHelp();
    } else if (command == "fault") {
        log::info("console") << "crashing on purpose";
        flushLog();
        platform->system.testFault();
    } else if (command == "hang") {
        log::info("console") << "watchdog no longer fed; expect a restart within about 3 s";
        system::stopFeedingWatchdog();
    } else if (command == "restart") {
        log::info("console") << "restarting";
        flushLog();
        platform->system.restart();
    } else if (command == "storage") {
        storageInfo();
    } else if (const std::int64_t address = hexAfter(command, "peek "); address >= 0) {
        peek(static_cast<std::uint32_t>(address));
    } else if (command == "battery") {
        system::reportBattery();
    } else if (const int minutes = numberAfter(command, "autooff "); minutes >= 0) {
        system::setAutoPowerOffMinutes(minutes);
        if (minutes == 0) {
            log::info("console") << "auto power-off disabled";
        } else {
            log::info("console") << "auto power-off after " << minutes << " min without use";
        }
    } else if (const int seconds = numberAfter(command, "light time "); seconds >= 0 && seconds <= 3600) {
        ui::post(ui::BacklightTime{static_cast<std::uint16_t>(seconds)});
    } else if (const int level = numberAfter(command, "light "); level >= 0 && level <= 5) {
        if (!ui::post(ui::Backlight{static_cast<std::uint8_t>(level)})) {
            log::info("console") << "no display";
        }
    } else if (command == "settings") {
        ui::post(ui::SettingsReport{});
    } else if (command == "pattern") {
        ui::post(ui::ShowTestPattern{});
    } else if (command == "logview") {
        ui::post(ui::ShowLog{});
    } else if (command == "keytest") {
        ui::post(ui::ShowKeyTest{});
    } else if (command == "text") {
        ui::post(ui::ShowTextInput{});
    } else if (DebugCommands && (command == "dual log on" || command == "dual log off")) {
        radio::setWatchLog(command == "dual log on");
        log::info("console") << "dual watch looks " << (command == "dual log on" ? "logged" : "not logged");
    } else if (command == "dmr level on" || command == "dmr level off") {
        radio::setLevelLog(command == "dmr level on");
        log::info("console") << "DMR level summary " << (command == "dmr level on" ? "on" : "off");
    } else if (command == "log debug on" || command == "log debug off") {
        log::setDebugQueued(command == "log debug on");
        log::info("console") << "debug lines " << (log::debugQueued() ? "logged" : "not logged");
    } else if (lib::startsWith(command, "board ")) {
        if (!platform->system.debugCommand(std::string_view(command.data() + 6, command.size() - 6))) {
            const char *help = platform->system.debugHelp();
            log::info("console") << "board: " << (help != nullptr ? help : "none");
        }
    } else if (command == "panel on" || command == "panel off") {
        ui::post(ui::PanelPower{command == "panel on"});
    } else if (command == "time") {
        system::reportClock();
    } else if (lib::startsWith(command, "time set ")) {
        const auto utc = parseDateTime(std::string_view(command.data() + 9, command.size() - 9));
        if (utc) {
            system::setClock(*utc, "the console");
        } else {
            log::info("console") << "time set YYYY-MM-DD HH:MM:SS (UTC)";
        }
    } else if (command == "gps" || lib::startsWith(command, "gps ")) {
        bool posted = false;
        std::int32_t needS[1] = {};
        if (command == "gps") {
            posted = gps::post(gps::Report{});
        } else if (command == "gps on" || command == "gps off") {
            posted = gps::post(gps::Power{command == "gps on"});
        } else if (command == "gps raw on" || command == "gps raw off") {
            posted = gps::post(gps::Raw{command == "gps raw on"});
        } else if (numbersAfter(command, "gps need ", 10, needS, 1)) {
            // The console's own need, for tests: a position every <seconds>, 0 = none.
            posted = gps::post(
                gps::Need{services::GpsSchedule::Client::Console, static_cast<std::uint32_t>(needS[0]) * 1000});
        } else {
            gps::ChipCommand c;
            c.text << std::string_view(command.data() + 4, command.size() - 4);
            posted = gps::post(c);
        }
        if (!posted) {
            log::info("console") << "no GPS receiver";
        }
    } else if (radioCommand(command)) {
    } else if (!command.empty()) {
        log::info("console") << "unknown command, try help";
    }
}

// A line-based debug console on the log channel.
class Console
{
public:
    void poll()
    {
        char input[32];
        const std::size_t n = platform->logSink.readInput(input);
        for (std::size_t i = 0; i < n; ++i) {
            const char c = input[i];
            const bool secondHalfOfCrLf = c == '\n' && m_previous == '\r';
            m_previous = c;
            if (secondHalfOfCrLf) {
                continue;
            }
            if (c == '\r' || c == '\n') {
                if (!m_garbled) {
                    runCommand(std::string_view(m_line, m_length));
                }
                m_length = 0;
                m_garbled = false;
            } else if (c < ' ' || c > '~') {
                // Binary bytes (another program probing the port) spoil the line.
                m_garbled = true;
            } else if (m_length < sizeof m_line) {
                m_line[m_length++] = c;
            } else {
                // A line too long to keep whole is not run cut short.
                m_garbled = true;
            }
        }
    }

private:
    char m_line[80] = {};
    std::size_t m_length = 0;
    bool m_garbled = false;
    char m_previous = 0;
};

// Writes all of @p bytes to the data port, waiting for room; gives up if the
// port closes or stays full for half a second.
void writeData(std::span<const std::uint8_t> bytes)
{
    board::DataChannel &port = *platform->dataChannel;
    os::Ticks waited = 0;
    while (!bytes.empty() && port.isOpen() && waited < 500) {
        const std::size_t n = port.write(bytes);
        bytes = bytes.subspan(n);
        if (n == 0) {
            os::sleepMs(1);
            ++waited;
        } else {
            waited = 0;
        }
    }
}

// Serves the data port while requests keep coming: DeltaMM's PC protocol,
// and the radio's own programming protocol, which has the port to itself
// in program mode.
void serveData(services::DataLink &link)
{
    board::Programming *programming = platform->programming;
    std::uint8_t input[64];
    for (;;) {
        const std::size_t n = platform->dataChannel->read(input);
        if (n == 0) {
            return;
        }
        // A PC reading or writing the radio is use, for auto power-off.
        system::noteUse();
        const os::Ticks now = os::nowMs();
        const bool programmingBefore = programming != nullptr && programming->active(now);
        if (programming != nullptr) {
            programming->feed(std::span(input, n), now, writeData);
        }
        if (!programmingBefore && (programming == nullptr || !programming->active(now))) {
            link.feed(std::span(input, n), now, writeData);
        }
    }
}

// Moves log lines to the board's sink and runs the debug console. Becomes
// the USB link task later.
void linkMain(void *)
{
    Console console;
    static services::DataLink dataLink(platform->storage, Version);
    os::Ticks wake = os::nowMs();
    services::PcWrite shown = services::PcWrite::None; // what the ui was told of
    while (!os::stopRequested()) {
        console.poll();
        if (platform->dataChannel != nullptr) {
            serveData(dataLink);
        }
        if (platform->logSink.ready()) {
            log::drain(platform->logSink);
        }
        const bool programming = platform->programming != nullptr && platform->programming->active(os::nowMs());
        if (platform->programming != nullptr && platform->programming->takeCodeplugChanged()) {
            log::info("programming") << "codeplug written from the PC: restarting";
            flushLog();
            platform->system.restart();
        }
        const services::PcWrite writing = programming ? platform->programming->writing() : services::PcWrite::None;
        if (writing != shown && ui::post(ui::PcWriting{writing})) {
            shown = writing;
        }
        // In program mode the PC waits for each answer before it goes on: its
        // next bytes wake the task. Now and then it sleeps in any case, so the
        // lower-priority tasks get their turn.
        if (programming && platform->dataChannel != nullptr && os::nowMs() - wake < ProgrammingTurnMs) {
            if (!platform->dataChannel->waitReadable(LinkStepMs)) {
                wake = os::nowMs();
            }
            continue;
        }
        // Fallen behind, the task looks again a tick from now rather than at
        // once, for the same reason.
        if (os::nowMs() - wake >= LinkStepMs) {
            wake = os::nowMs() + 1 - LinkStepMs;
        }
        os::sleepUntil(wake, LinkStepMs);
    }
    log::drain(platform->logSink);
}

} // namespace

void start(Platform &p)
{
    platform = &p;
    if (p.display != nullptr) {
        ui::start(*p.display, p.codeplug, p.input, p.settingsStore);
    }
    if (p.input != nullptr) {
        input::start(*p.input);
    }
    if (p.audio != nullptr) {
        audio::start(*p.audio);
    }
    radio::start(p.fm, p.baseband);
    if (p.gps != nullptr) {
        gps::start(*p.gps);
    }
    linkTask.start("link", 2, linkMain, nullptr);
    system::start(p);
}

} // namespace dmm::app
