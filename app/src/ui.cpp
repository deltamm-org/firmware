// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Tommi Tauriainen

#include "ui.h"

#include "audio.h"
#include "credits.h"
#include "draw.h"
#include "gps.h"
#include "menu.h"
#include "menu_screen.h"
#include "radio.h"
#include "standby.h"
#include "system.h"
#include "text_input.h"
#include "ui_pacer.h"

#include "dmm/lib/variant.h"
#include "dmm/os/os.h"
#include "dmm/services/channel_selector.h"
#include "dmm/services/clock.h"
#include "dmm/services/codeplug.h"
#include "dmm/services/home_screen.h"
#include "dmm/services/input.h"
#include "dmm/services/log.h"
#include "dmm/services/microphone_gain.h"
#include "dmm/services/power.h"
#include "dmm/services/text_editor.h"
#include "dmm/version.h"

#include <algorithm>
#include <array>
#include <iterator>
#include <optional>
#include <string_view>

namespace dmm::app::ui {

namespace {

using namespace services;
using services::log::Level;
namespace log = services::log;

os::Task<1088> uiTask;
os::Queue<Message, 16> inbox;
Display *display = nullptr;
CodeplugSource *codeplug = nullptr;
const board::Input *input = nullptr;
board::SettingsStore *settingsStore = nullptr;

// A channel read from the codeplug, with the values still waiting in the
// settings store laid over it.
void takeKeptChannel(std::uint16_t index, Channel &c)
{
    if (settingsStore == nullptr) {
        return;
    }
    if (const auto kept = settingsStore->keptChannel(index)) {
        c.power = kept->power.value_or(c.power);
        c.squelchMode = kept->squelchMode.value_or(c.squelchMode);
    }
}

// The label on @p key as the user sees it.
std::string_view keyText(Key key)
{
    return input != nullptr ? input->keyLabel(key) : keyName(key);
}

// The header band's colour: black on the development views, the status
// bar's grey on the radio's own screens.
Color headerGround = colors::Black;

constexpr int DefaultBacklight = 4;
// How long the start screen shows the name and version.
constexpr os::Ticks StartScreenMs = 1200;
constexpr os::Ticks RedrawStepMs = 100;
// Switched off, the ui looks at its inbox this often.
constexpr os::Ticks OffWaitMs = 1000;

// The log view: a header in the small font, then rows of wrapped log text.
const Font &HeaderFont = fonts::Spleen5x8;
const Font &LogFont = fonts::Spleen6x12;
constexpr int MaxColumns = 32;
constexpr int MaxRows = 12;

struct Row
{
    char text[MaxColumns];
    std::uint8_t length;
    Level level;
};

class LogView
{
public:
    void configure(int columns, int rows)
    {
        m_columns = columns < MaxColumns ? columns : MaxColumns;
        m_rows = rows < MaxRows ? rows : MaxRows;
    }

    // Called from any task that logs (log tap).
    void add(Level level, std::string_view line)
    {
        // Drop the time stamp: the header shows the uptime.
        const std::size_t close = line.find("] ");
        if (line.starts_with('[') && close != std::string_view::npos) {
            line.remove_prefix(close + 2);
        }
        m_lock.lock();
        do {
            const std::size_t n = line.size() < static_cast<std::size_t>(m_columns) ? line.size() : static_cast<std::size_t>(m_columns);
            Row &row = m_ring[m_next];
            for (std::size_t i = 0; i < n; ++i) {
                row.text[i] = line[i];
            }
            row.length = static_cast<std::uint8_t>(n);
            row.level = level;
            m_next = (m_next + 1) % MaxRows;
            if (m_count < MaxRows) {
                ++m_count;
            }
            line.remove_prefix(n);
        } while (!line.empty());
        m_dirty = true;
        m_lock.unlock();
    }

    // Lines came since the rows were last drawn.
    bool dirty()
    {
        m_lock.lock();
        const bool dirty = m_dirty;
        m_lock.unlock();
        return dirty;
    }

    // Draws the rows if anything changed; the newest at the bottom.
    void draw(Display &d, int top, bool force)
    {
        Row rows[MaxRows];
        int count = 0;
        m_lock.lock();
        const bool dirty = m_dirty || force;
        m_dirty = false;
        if (dirty) {
            count = m_count < m_rows ? m_count : m_rows;
            for (int i = 0; i < count; ++i) {
                rows[i] = m_ring[(m_next + MaxRows - count + i) % MaxRows];
            }
        }
        m_lock.unlock();
        if (!dirty) {
            return;
        }
        const int first = m_rows - count;
        for (int r = 0; r < m_rows; ++r) {
            const int y = top + r * LogFont.height;
            int x = 0;
            if (r >= first) {
                const Row &row = rows[r - first];
                x = drawText(d, LogFont, 0, y, std::string_view(row.text, row.length), colorFor(row.level), colors::Black);
            }
            d.fillRect(x, y, d.width() - x, LogFont.height, colors::Black);
        }
    }

private:
    static Color colorFor(Level level)
    {
        switch (level) {
        case Level::Debug:
            return colors::Grey;
        case Level::Warning:
            return colors::Yellow;
        case Level::Error:
            return rgb(255, 80, 80);
        case Level::Info:
            break;
        }
        return colors::White;
    }

    os::Mutex m_lock;
    Row m_ring[MaxRows]{};
    int m_next = 0;
    int m_count = 0;
    int m_columns = 26;
    int m_rows = 10;
    bool m_dirty = false;
};

LogView logView;

void onLogLine(Level level, std::string_view line)
{
    logView.add(level, line);
}

// The last battery state from the system task; millivolts 0 = unknown.
struct BatteryState
{
    int millivolts = 0;
    int level = 0;
    bool low = false;
};

BatteryState batteryState;

// Right-aligned in the header: a battery icon.
// The radio's own screens put it in their taller status bar.
int headerHeight = 8;
int headerTop = 0;

// A battery at the header's right end, in its own field
// (StandbyScreen::BatteryW): filled from the left by its level, so the
// outline shows as it drains, red when low. Every pixel is painted once,
// so an update does not flicker.
void drawBattery(Display &d)
{
    const BatteryState &b = batteryState;
    const int w = d.width();
    const int fieldX = w - StandbyScreen::BatteryW;
    constexpr int BodyW = 19;
    constexpr int InnerW = BodyW - 2;
    const int x = w - 5 - BodyW;
    const int y = headerTop == 0 ? 0 : 2;
    const int bodyH = std::min(7, headerHeight - y);
    const Color ink = b.low ? colors::Red : colors::White;
    int filled = 0;
    if (b.millivolts > 0) {
        // A low battery keeps a sliver.
        filled = std::max(b.level * InnerW / 3, b.low ? 3 : 0);
    }
    fillArea(d, fieldX, 0, x - fieldX, headerHeight, headerGround);
    fillArea(d, x, 0, w - x, y, headerGround);
    fillArea(d, x, y + bodyH, w - x, headerHeight - y - bodyH, headerGround);
    d.fillRect(x, y, BodyW, 1, ink);
    d.fillRect(x, y + bodyH - 1, BodyW, 1, ink);
    d.fillRect(x, y + 1, 1, bodyH - 2, ink);
    d.fillRect(x + BodyW - 1, y + 1, 1, bodyH - 2, ink);
    fillArea(d, x + 1, y + 1, filled, bodyH - 2, ink);
    fillArea(d, x + 1 + filled, y + 1, InnerW - filled, bodyH - 2, headerGround);
    // The terminal.
    d.fillRect(x + BodyW, y + 2, 2, bodyH - 4, ink);
    fillArea(d, x + BodyW, y, 2, 2, headerGround);
    fillArea(d, x + BodyW, y + bodyH - 2, 2, 2, headerGround);
    fillArea(d, x + BodyW + 2, y, w - x - BodyW - 2, bodyH, headerGround);
}

services::KeyLock keyLock;
bool transmitting = false;

// The header's lock mark, left of the battery: a yellow LOCK box while the
// keys are locked, blank otherwise. Header text must end before LockMarkX.
constexpr int LockMarkW = 4 * 5 + 3;
int lockMarkX(const Display &d)
{
    return d.width() - StandbyScreen::BatteryW - LockMarkW;
}

void drawLockMark(Display &d)
{
    const int x = lockMarkX(d);
    if (keyLock.locked() || keyLock.settings().forced) {
        d.fillRect(x, 0, LockMarkW, HeaderFont.height, colors::Yellow);
        drawText(d, HeaderFont, x + 1, 0, "LOCK", colors::Black, colors::Yellow);
    } else {
        d.fillRect(x, 0, LockMarkW, HeaderFont.height, colors::Black);
    }
}

void drawHeader(Display &d)
{
    lib::StaticString<40> text;
    text << Version << " up " << (os::nowMs() / 1000) << "s";
    const int x = drawText(d, HeaderFont, 0, 0, text.view(), colors::Grey, colors::Black);
    d.fillRect(x, 0, lockMarkX(d) - x, HeaderFont.height, colors::Black);
    drawLockMark(d);
    drawBattery(d);
}

// A short notice in a band across the middle of the screen, drawn over
// what is there without blanking it first.
void drawNotice(Display &d, std::string_view text)
{
    const Font &font = fonts::Spleen8x16;
    const int h = font.height + 10;
    const int y = (d.height() - h) / 2;
    const int w = d.width();
    const int textW = textWidth(font, text);
    const int tx = (w - textW) / 2;
    const int ty = y + 5;
    drawText(d, font, tx, ty, text, palette::Text, palette::Ground);
    d.fillRect(0, y, w, 1, palette::Rule);
    fillArea(d, 0, y + 1, w, ty - y - 1, palette::Ground);
    fillArea(d, 0, ty, tx, font.height, palette::Ground);
    fillArea(d, tx + textW, ty, w - tx - textW, font.height, palette::Ground);
    fillArea(d, 0, ty + font.height, w, y + h - 1 - ty - font.height, palette::Ground);
    d.fillRect(0, y + h - 1, w, 1, palette::Rule);
}

// The volume while the knob turns: "Volume" and a 15-segment bar. With
// @p frame the whole band is drawn over what is there; without, only the
// number and the segments change, in place.
void drawVolumeNotice(Display &d, int step, bool frame)
{
    const Font &font = fonts::Spleen6x12;
    const int h = font.height + 16;
    const int y = (d.height() - h) / 2;
    const int w = d.width();
    const int labelY = y + 3;
    const int segY = y + font.height + 6;
    constexpr int SegH = 5;
    constexpr int LabelChars = 9; // "Volume 15"
    lib::StaticString<12> label;
    label << "Volume " << step;
    while (label.view().size() < LabelChars) {
        label << ' ';
    }
    drawText(d, font, 6, labelY, label.view(), palette::Text, palette::Ground);
    constexpr int Segments = 15;
    const int segW = (w - 12) / Segments;
    for (int i = 0; i < Segments; ++i) {
        d.fillRect(6 + i * segW, segY, segW - 2, SegH, i < step ? palette::Text : palette::Rule);
    }
    if (!frame) {
        return;
    }
    const int labelEnd = 6 + LabelChars * font.width;
    d.fillRect(0, y, w, 1, palette::Rule);
    fillArea(d, 0, y + 1, w, labelY - y - 1, palette::Ground);
    fillArea(d, 0, labelY, 6, font.height, palette::Ground);
    fillArea(d, labelEnd, labelY, w - labelEnd, font.height, palette::Ground);
    fillArea(d, 0, labelY + font.height, w, segY - labelY - font.height, palette::Ground);
    fillArea(d, 0, segY, 6, SegH, palette::Ground);
    for (int i = 0; i < Segments; ++i) {
        fillArea(d, 6 + i * segW + segW - 2, segY, 2, SegH, palette::Ground);
    }
    fillArea(d, 6 + Segments * segW, segY, w - 6 - Segments * segW, SegH, palette::Ground);
    fillArea(d, 0, segY + SegH, w, y + h - 1 - segY - SegH, palette::Ground);
    d.fillRect(0, y + h - 1, w, 1, palette::Rule);
}

void logLockSettings()
{
    const services::KeyLockSettings &s = keyLock.settings();
    log::info("ui") << "key lock " << (keyLock.locked() ? "on" : "off") << "; covers" << (s.knob ? " knob" : "")
                    << (s.keypad ? " keypad" : "") << (s.side ? " side-keys+PTT" : "") << (s.forced ? ", forced" : "")
                    << ", auto " << s.autoLockMs / 1000 << " s";
}

// The start screen: the name and version on black.
// Under the version while the start screen waits for the radio.
void drawStarting(Display &d)
{
    const Font &small = fonts::Spleen6x12;
    constexpr std::string_view Text = "Please wait...";
    const int w = static_cast<int>(Text.size()) * small.width;
    drawText(d, small, (d.width() - w) / 2, d.height() - small.height - 8, Text, colors::Grey, colors::Black);
}

void drawStartScreen(Display &d)
{
    d.fillRect(0, 0, d.width(), d.height(), colors::Black);
    const Font &big = fonts::Spleen12x24;
    const Font &small = fonts::Spleen6x12;
    constexpr std::string_view Name = "DeltaMM";
    const int nameW = static_cast<int>(Name.size()) * big.width;
    const int y = (d.height() - big.height - small.height - 6) / 2;
    drawText(d, big, (d.width() - nameW) / 2, y, Name, colors::White, colors::Black);
    const std::string_view version(Version);
    const int versionW = static_cast<int>(version.size()) * small.width;
    drawText(d, small, (d.width() - versionW) / 2, y + big.height + 6, version, colors::Grey, colors::Black);
}

// The screen while the PC writes @p what. Its bar, a block going back and
// forth, shows that the radio is alive: a step each UpdatingStepMs. Without
// @p frame only the bar is drawn.
constexpr os::Ticks UpdatingStepMs = 100;

void drawUpdating(Display &d, services::PcWrite what, os::Ticks step, bool frame)
{
    const Font &big = fonts::Spleen8x16;
    const Font &small = fonts::Spleen6x12;
    constexpr int Gap = 10;
    constexpr int BarW = 96;
    constexpr int BarH = 6;
    constexpr int BlockW = 24;
    constexpr int StepW = 4;
    const int textH = big.height + Gap + 2 * small.height;
    const int top = (d.height() - textH - Gap - BarH) / 2;
    if (frame) {
        fillArea(d, 0, 0, d.width(), d.height(), palette::Ground);
        int y = top;
        const auto line = [&](const Font &font, std::string_view text) {
            drawText(d, font, (d.width() - textWidth(font, text)) / 2, y, text, palette::Text, palette::Ground);
            y += font.height;
        };
        line(big, what == services::PcWrite::Codeplug ? "Updating codeplug" : "Updating contacts");
        y += Gap;
        line(small, "Keep the radio on");
        line(small, "until it restarts.");
    }
    constexpr int Steps = (BarW - BlockW) / StepW;
    const int turn = static_cast<int>(step % (2 * Steps));
    const int at = StepW * (turn <= Steps ? turn : 2 * Steps - turn);
    const int x = (d.width() - BarW) / 2;
    const int y = top + textH + Gap;
    fillArea(d, x, y, at, BarH, palette::Rule);
    fillArea(d, x + at, y, BlockW, BarH, palette::Text);
    fillArea(d, x + at + BlockW, y, BarW - BlockW - at, BarH, palette::Rule);
}

// Colour bars, a white frame, corner marks and sample text in each font,
// so position, orientation, colour order and glyphs can be checked by eye.
void drawTestPattern(Display &d)
{
    const Color bars[] = {colors::White, colors::Yellow, colors::Cyan, colors::Green, colors::Magenta, colors::Red,
        colors::Blue, colors::Black};
    const int w = d.width();
    const int h = d.height();
    for (int i = 0; i < 8; ++i) {
        d.fillRect(i * w / 8, 0, (i + 1) * w / 8 - i * w / 8, h, bars[i]);
    }
    d.fillRect(0, 0, w, 1, colors::White);
    d.fillRect(0, h - 1, w, 1, colors::White);
    d.fillRect(0, 0, 1, h, colors::White);
    d.fillRect(w - 1, 0, 1, h, colors::White);
    const Font &small = fonts::Spleen5x8;
    drawText(d, small, 2, 2, "TL", colors::Black, colors::White);
    drawText(d, small, w - 12, 2, "TR", colors::White, colors::Black);
    drawText(d, small, 2, h - 10, "BL", colors::Black, colors::White);
    drawText(d, small, w - 12, h - 10, "BR", colors::White, colors::Black);
    drawText(d, fonts::Spleen12x24, 2 + 12 * 2, 24, "DeltaMM", colors::Black, colors::White);
    drawText(d, fonts::Spleen8x16, 8, 56, "8x16 äöå ÄÖÅ", colors::White, colors::Black);
    drawText(d, fonts::Spleen6x12, 8, 76, "6x12 Hyvää päivää!", colors::White, colors::Black);
    drawText(d, fonts::Spleen5x8, 8, 92, "5x8 The quick brown fox", colors::White, colors::Black);
}

enum class View : std::uint8_t
{
    Start, // name and version while the radio starts
    TestPattern,
    Standby,    // the radio's main screen
    ZonePicker, // choosing a zone
    RoamStatus, // what roaming knows, refreshed each second
    Menu,       // the menu's lists and value screens
    Gps,        // the GPS receiver's state and fix, from the menu
    Log,
    KeyTest,
    Updating, // the PC writes to the radio
    Message,
    TextInput,   // the text input test, from the menu
    TextOptions, // its options
    Credits,     // who made what, from the menu
};

// The radio's working channel, from the codeplug, the main side's;
// nullptr without one.
ChannelSelector *channels = nullptr;
// The other side's channel, which dual watch also listens to; nullptr
// without one. The two swap when the other side becomes the main one.
ChannelSelector *otherSide = nullptr;
// Dual watch: the codeplug's choice at start, then the menu's.
bool dualWatch = false;
// The speaker is open for the other side.
bool heardOtherSide = false;
// The radio does not receive the other side's channel.
bool otherSideRefused = false;
StandbyScreen standby;
ListPicker zonePicker;
menu::Navigator menuNav;

// The screens that show a list; the roaming status screen borrows the
// zone list's.
bool isList(View v)
{
    return v == View::ZonePicker || v == View::RoamStatus || v == View::Menu;
}

// Any language has a dictionary in this build.
bool hasDictionary()
{
    const std::span<const TextLanguage> languages = textLanguages();
    return std::any_of(languages.begin(), languages.end(), [](const TextLanguage &l) { return l.dictionary != nullptr; });
}

// The text input test.
TextEditor textEditor;
TextInputScreen textScreen;
std::size_t textLanguage = 0;
// Its options: the row chosen, and the value screen open for it, whose
// choices are in the menu's.
enum TextOption : std::uint8_t
{
    Prediction,
    Language,
    ClearText,
    TextOptionCount,
};
int textOption = 0;
bool textChoosing = false;
int textChoice = 0;

CreditsScreen credits;

int backlightLevel = DefaultBacklight;
std::uint16_t backlightS = 0; // 0 = always on
bool backlightLit = true;
os::Ticks lastLightUse = 0;
std::uint8_t batterySave = 0;
// The GPS receiver as last reported, and the GPS setting: the codeplug's
// choice at start, then the menu's.
GpsState gpsState;
bool gpsAtStart = false;
std::uint8_t gpsSystems = services::gps_systems::Gps | services::gps_systems::Beidou;
// False while gpsSystems is the default because the codeplug's could not
// be read, until the systems are chosen in the menu.
bool gpsSystemsRead = true;
// Local time minus UTC, from the codeplug, in half-hour steps.
int timeZoneMinutes = 0;

// The local time at UTC @p utc as "HH:MM".
lib::StaticString<6> localClockText(std::uint32_t utc)
{
    lib::StaticString<6> s;
    const services::DateTime t = services::dateTime(static_cast<std::uint32_t>(static_cast<std::int64_t>(utc) + timeZoneMinutes * 60));
    s << lib::zeroPadded(t.hour, 2) << ':' << lib::zeroPadded(t.minute, 2);
    return s;
}
// What each row of the home screen shows.
services::HomeLayout homeLayout;
// The menu's panel about the chosen row is shown.
bool menuHelp = true;
bool keepAmplifier = false;
// The volume knob's range: all-round, or by the codeplug's maximum volume.
bool allRoundVolume = true;
std::uint8_t maxVolume = 8;

services::VolumeRange volumeRange()
{
    return allRoundVolume ? services::VolumeRange::AllRound
                          : static_cast<services::VolumeRange>(static_cast<std::uint8_t>(services::VolumeRange::Indoor) + maxVolume);
}
// What Up and Down do on the home screen.
services::HomeUpDown homeUpDown = services::HomeUpDown::Zone;
// The volume step 0..15, -1 until the knob has been read.
int volumeLevel = -1;
bool receiving = false;
// The DMR call on the call screen: while it is heard, then for a moment
// after it ends, unless a key or a channel change sends the screen back.
struct HeardCall
{
    bool shown = false;
    bool active = false;
    bool group = false;
    // Heard on the dual watch's other side.
    bool otherSide = false;
    std::uint32_t source = 0;
    std::uint32_t destination = 0;
    // The caller's callsign (or contact name) and the user's name.
    char caller[CodeplugSource::ContactNameBytes + 1] = {};
    char callerName[CodeplugSource::ContactNameBytes + 1] = {};
    char target[CodeplugSource::ContactNameBytes + 1] = {};
    os::Ticks started = 0;
    os::Ticks ended = 0;
};
HeardCall heard;
// The call's channel for the call screen, its side's letter first under
// dual watch.
lib::StaticString<Channel::NameBytes + 4> callChannel;
// The last call heard, for the home screen: the caller's name (empty when
// not known), ID, and when the call ended (0 for none).
char lastCaller[CodeplugSource::ContactNameBytes + 1] = {};
std::uint32_t lastCallerId = 0;
os::Ticks lastCallAt = 0;
// Roaming: the roaming zone, how many repeaters it has, and the repeater
// the radio task last reported.
std::uint8_t roamingZone = services::RoamingSettings::NoZone;
std::size_t roamingSites = 0;
// Auto roaming: the codeplug's choice at start, then the menu's.
bool autoRoaming = false;
// Microphone gain on DMR and FM: the codeplug's levels in dB, and the dB
// set on the radio, which wins.
std::uint8_t plugDmrMicGainDb = services::microphone_gain::StandardDb;
std::uint8_t plugFmMicGainDb = services::microphone_gain::StandardDb;
std::optional<std::uint8_t> dmrMicGainDb;
std::optional<std::uint8_t> fmMicGainDb;

void postMicrophoneGain()
{
    radio::post(radio::MicrophoneGain{static_cast<std::int8_t>(dmrMicGainDb.value_or(plugDmrMicGainDb)),
        static_cast<std::int8_t>(fmMicGainDb.value_or(plugFmMicGainDb))});
}

// "+20 dB", or "codeplug" for none.
lib::StaticString<10> keptGainText(std::optional<std::uint8_t> db)
{
    lib::StaticString<10> t;
    if (db) {
        t << '+' << *db << " dB";
    } else {
        t << "codeplug";
    }
    return t;
}

// "microphone gain: DMR +8 dB (codeplug), FM +20 dB".
void logMicrophoneGain()
{
    log::info("ui") << "microphone gain: DMR +" << dmrMicGainDb.value_or(plugDmrMicGainDb) << " dB"
                    << (dmrMicGainDb ? "" : " (codeplug)") << ", FM +" << fmMicGainDb.value_or(plugFmMicGainDb) << " dB"
                    << (fmMicGainDb ? "" : " (codeplug)");
}
struct RoamState
{
    bool searching = false;
    bool lost = false;
    int site = -1;
    std::uint32_t receiveHz = 0;
    std::uint8_t colourCode = 0;
    char name[CodeplugSource::SiteNameBytes + 1] = {};
};
RoamState roam;
// The radio task's roaming state, copied for the status screen and its
// menu row; kept here, not on the stack.
radio::RoamingView roamView;
// Hands the roaming zone's repeaters to the radio task, which then looks
// for one afresh.
void loadRoamingSites()
{
    radio::setRoamingSites([](std::span<services::RoamingSite> out) {
        roamingSites = roamingZone != services::RoamingSettings::NoZone && codeplug != nullptr
            ? codeplug->roamingSites(roamingZone, out)
            : 0;
        return roamingSites;
    });
}
// Why the channel in use does not roam: roaming is for DMR channels
// through a repeater, it needs repeaters in the roaming zone, and the
// channel must be set to.
std::string_view notRoamingText()
{
    const Channel *ch = channels != nullptr && channels->current() ? &*channels->current() : nullptr;
    if (ch != nullptr && !ch->digital()) {
        return "DMR only";
    }
    if (ch != nullptr && ch->direct()) {
        return "Direct";
    }
    return roamingSites == 0 ? "No zone" : "Not set";
}
// How the repeater in use is doing, by the name of its state, or what
// roaming is doing instead.
lib::StaticString<12> roamStateText(const radio::RoamingView &v)
{
    constexpr const char *States[] = {"Strong", "Good", "Weak", "Not heard"};
    lib::StaticString<12> t;
    if (!v.roaming) {
        t << notRoamingText();
    } else if (v.searching) {
        t << "Search";
    } else if (v.site < 0) {
        t << "None";
    } else {
        t << States[static_cast<int>(v.health)];
        // A good level can be weak too: too close to the noise.
        for (std::uint8_t k = 0; k < v.count; ++k) {
            if (v.entries[k].position == v.site && v.entries[k].noisy && v.health == services::roaming::Health::Weak) {
                t << " (SNR)";
            }
        }
    }
    return t;
}
// Fills @p list with what roaming knows: the state of the repeater in
// use, the site search running in the background, then each repeater heard
// by its name with its level while current and the age of that level, the
// one in use marked, and a row that searches now. The cursor stays on the
// same row.
constexpr std::uint8_t SearchNowRow = 0xFF;
constexpr std::uint8_t SiteSearchRow = 0xFE;
void fillRoamStatus(ListPicker &list)
{
    radio::RoamingView &v = roamView;
    radio::roamingView(v);
    const std::uint8_t at = list.empty() ? 0 : list.chosen();
    list.open("Roaming");
    list.add(0, "In use", roamStateText(v).view());
    if (v.roaming && !v.searching && v.bursts != services::roaming::Listening::Bursts::None) {
        lib::StaticString<10> when;
        if (v.bursts == services::roaming::Listening::Bursts::Now) {
            when << "now";
        } else if (v.burstInMs == 0) {
            when << "soon"; // once the repeater in use is not busy
        } else {
            when << "in " << (v.burstInMs + 59'999) / 60'000 << " min";
        }
        list.add(SiteSearchRow, "Site search", when.view());
    }
    const std::uint32_t now = os::nowMs();
    for (std::uint8_t k = 0; k < v.count; ++k) {
        const services::roaming::HeardList::Entry &e = v.entries[k];
        // The repeater's name, cut to leave its value room; "438.2125", its
        // output frequency, when it has none.
        constexpr int NameChars = 15;
        lib::StaticString<CodeplugSource::SiteNameBytes> text;
        std::array<char, CodeplugSource::SiteNameBytes + 1> name{};
        if (codeplug != nullptr && codeplug->roamingSiteName(roamingZone, e.position, name) && name[0] != '\0') {
            text << cut(name.data(), NameChars);
        } else {
            const std::uint32_t frac = v.receiveHz[k] / 100 % 10'000;
            text << v.receiveHz[k] / 1'000'000 << '.' << static_cast<char>('0' + frac / 1000)
                 << static_cast<char>('0' + frac / 100 % 10) << static_cast<char>('0' + frac / 10 % 10);
            if (frac % 10 != 0) {
                text << static_cast<char>('0' + frac % 10);
            }
        }
        // "-35 12s": a current level and its age, from the reading that
        // last moved it, so that it does not drop to 0 s for each burst of a
        // transmission still being read; "3m" once the level is old, as
        // roaming no longer uses it; "--- 12s" for one in use that has not
        // answered and has no level, aged from when it was last heard; "---"
        // for one in use of which nothing was heard yet.
        const std::uint32_t age = (now - e.levelMs()) / 1000;
        lib::StaticString<12> value;
        if (e.current(now)) {
            value << e.levelDbm() << ' ';
        } else if (e.samples == 0) {
            value << (e.unanswered ? "--- " : "---");
        }
        if (e.samples == 0 && !e.unanswered) {
            // no age
        } else if (age < 100) {
            value << age << 's';
        } else if (age < 6000) {
            value << age / 60 << 'm';
        } else {
            value << "old";
        }
        list.add(static_cast<std::uint8_t>(k + 1), text.view(), value.view());
        if (e.position == v.site) {
            list.mark(static_cast<std::uint8_t>(k + 1));
        }
    }
    list.add(SearchNowRow, "Search now");
    list.select(at);
}
// The side keys' functions, and whether a long press has already acted.
services::KeyFunction sideShort[CodeplugSettings::SideKeys] = {};
services::KeyFunction sideLong[CodeplugSettings::SideKeys] = {};
bool sideLongDone[CodeplugSettings::SideKeys] = {};
// A side key's press was taken: the key lock lets every release through,
// and only the release of a press taken acts.
bool sidePressed[CodeplugSettings::SideKeys] = {};
constexpr os::Ticks CallHoldMs = 5000;
// How long the home screen shows a signal's level after it was last read.
constexpr os::Ticks SignalHoldMs = 2000;
constexpr std::uint32_t AllCallId = 0xFFFFFF;

template <std::size_t N>
void copyName(char (&out)[N], const char *text)
{
    std::size_t n = 0;
    for (; n + 1 < N && text[n] != '\0'; ++n) {
        out[n] = text[n];
    }
    out[n] = '\0';
}

// The channel's contact as the home screen names it ("TG 9", and the
// contact's name), looked up again only when the contact changes.
char talkgroupText[16] = {};
char talkgroupName[CodeplugSource::ContactNameBytes + 1] = {};
services::dmr::Target talkgroupFor{services::dmr::CallType::All, 0xFFFFFFFF};

// A DMR channel with a contact to call.
bool hasTalkgroup(const Channel &c)
{
    return c.digital() && (c.dmr.contact.id != 0 || c.dmr.contact.type == services::dmr::CallType::All);
}

void nameTalkgroup(const services::dmr::Target &t)
{
    if (t == talkgroupFor) {
        return;
    }
    talkgroupFor = t;
    lib::StaticString<16> text;
    if (t.type == services::dmr::CallType::All) {
        text << "ALL CALL";
    } else {
        text << (t.type == services::dmr::CallType::Group ? "TG " : "PC ") << t.id;
    }
    const std::size_t n = std::min(text.view().size(), sizeof(talkgroupText) - 1);
    std::copy_n(text.view().data(), n, talkgroupText);
    talkgroupText[n] = '\0';
    talkgroupName[0] = '\0';
    std::array<char, CodeplugSource::ContactNameBytes + 1> name{};
    if (t.type != services::dmr::CallType::All && codeplug != nullptr &&
        codeplug->contactName(t.id, t.type == services::dmr::CallType::Group, name)) {
        copyName(talkgroupName, name.data());
    }
}

// Names for a call from the codeplug: the caller's own contact entry
// first, else the user directory's callsign and name.
void nameCall(HeardCall &h, CodeplugSource *plug)
{
    h.caller[0] = h.callerName[0] = h.target[0] = '\0';
    if (plug == nullptr) {
        return;
    }
    std::array<char, CodeplugSource::ContactNameBytes + 1> name{};
    if (plug->contactName(h.destination, h.group, name)) {
        copyName(h.target, name.data());
    }
    CodeplugSource::DmrUser user;
    const bool known = plug->dmrUser(h.source, user);
    if (plug->contactName(h.source, false, name)) {
        copyName(h.caller, name.data());
    } else if (known && user.callsign[0] != '\0') {
        copyName(h.caller, user.callsign.data());
    } else if (known) {
        copyName(h.caller, user.name.data());
        return;
    }
    if (known && h.caller[0] != '\0' && std::string_view(user.name.data()) != h.caller) {
        copyName(h.callerName, user.name.data());
    }
}
// The standby screen's quick-key hint, up to the mode # switches to, and
// the whole hint.
lib::StaticString<40> quickKeys;
lib::StaticString<44> keysText;
// Frequency digits typed on the standby screen.
constexpr std::size_t EntryDigits = 6;
char entry[EntryDigits + 1] = {};
std::size_t entryLength = 0;
constexpr std::uint32_t VfoStepHz = 12'500;

// The key test: every key as a box in panel order, lit while pressed, and
// the knob values below; in builds made with DMM_KEY_TEST (debug builds),
// for bringing up a radio.
#ifdef DMM_KEY_TEST
constexpr bool HasKeyTest = true;
#else
constexpr bool HasKeyTest = false;
#endif
class KeyTestView
{
public:
    void draw(Display &d)
    {
        d.fillRect(0, 0, d.width(), d.height(), colors::Black);
        drawText(d, HeaderFont, 0, 0, "Keys (hold Exit)", colors::Grey, colors::Black);
        drawLockMark(d);
        drawBattery(d);
        for (unsigned i = 0; i < static_cast<unsigned>(Key::Count); ++i) {
            drawKey(d, static_cast<Key>(i));
        }
        drawValues(d);
    }

    void setKeys(Display &d, KeyMask keys, bool visible)
    {
        const KeyMask changed = keys ^ m_keys;
        m_keys = keys;
        if (!visible) {
            return;
        }
        for (unsigned i = 0; i < static_cast<unsigned>(Key::Count); ++i) {
            if ((changed & (1u << i)) != 0) {
                drawKey(d, static_cast<Key>(i));
            }
        }
    }

    void setClicks(std::int32_t v) { m_clicks = v; }
    void setRaw(std::int32_t v) { m_raw = v; }
    void setVolume(std::int32_t v) { m_volume = v; }

    void drawValues(Display &d)
    {
        lib::StaticString<40> line;
        line << "Knob " << m_clicks << " (raw " << m_raw << ")";
        valueLine(d, ValuesTop, line.view());
        line.clear();
        if (m_volume < 0) {
            line << "Volume: none";
        } else {
            line << "Volume " << m_volume / 10 << "." << m_volume % 10 << " %";
        }
        valueLine(d, ValuesTop + LogFont.height, line.view());
    }

private:
    static constexpr int Columns = 6;
    static constexpr int BoxW = 26;
    static constexpr int BoxH = 13;
    static constexpr int GridTop = 11;
    static constexpr int ValuesTop = GridTop + 4 * (BoxH + 2) + 4;

    // Panel order: side keys and PTT, the four control keys, then digits.
    static constexpr Key Layout[] = {Key::Ptt, Key::Side1, Key::Side2, Key::Side3, Key::Front1, Key::Front2, Key::Menu, Key::Up,
        Key::Down, Key::Exit, Key::Star, Key::Hash, Key::Digit1, Key::Digit2, Key::Digit3, Key::Digit4, Key::Digit5,
        Key::Digit6, Key::Digit7, Key::Digit8, Key::Digit9, Key::Digit0};

    void drawKey(Display &d, Key key)
    {
        int slot = 0;
        while (Layout[slot] != key) {
            ++slot;
        }
        const int x = (slot % Columns) * (BoxW + 1);
        const int y = GridTop + (slot / Columns) * (BoxH + 2);
        const bool down = (m_keys & keyBit(key)) != 0;
        const Color fill = down ? colors::Green : rgb(48, 48, 56);
        const Color ink = down ? colors::Black : colors::White;
        d.fillRect(x, y, BoxW, BoxH, fill);
        const std::string_view name = keyText(key);
        const int textW = static_cast<int>(name.size()) * HeaderFont.width;
        drawText(d, HeaderFont, x + (BoxW - textW) / 2, y + 3, name, ink, fill);
    }

    static void valueLine(Display &d, int y, std::string_view text)
    {
        const int x = drawText(d, LogFont, 0, y, text, colors::White, colors::Black);
        d.fillRect(x, y, d.width() - x, LogFont.height, colors::Black);
    }

    KeyMask m_keys = 0;
    std::int32_t m_clicks = 0;
    std::int32_t m_raw = 0;
    std::int32_t m_volume = -1;
};

KeyTestView keyTest;

void showLog(Display &d)
{
    d.fillRect(0, 0, d.width(), d.height(), colors::Black);
    drawHeader(d);
    logView.draw(d, HeaderFont.height, true);
}

// A key, the knob, a signal or a transmission: the backlight comes on and
// stays on for its time.
void useLight(Display &d)
{
    lastLightUse = os::nowMs();
    if (!backlightLit) {
        backlightLit = true;
        d.setBacklight(backlightLevel);
        services::power::hold(services::power::AwakeReason::Display);
    }
}

void uiMain(void *)
{
    Display &d = *display;
    d.start();
    logView.configure(d.width() / LogFont.width, (d.height() - HeaderFont.height) / LogFont.height);
    drawStartScreen(d);
    d.setBacklight(DefaultBacklight);
    services::power::hold(services::power::AwakeReason::Display);
    lastLightUse = os::nowMs();
    log::info("ui") << "display " << d.width() << " x " << d.height();

    quickKeys << keyText(Key::Menu) << "  " << keyText(Key::Front1) << " Zone  " << keyText(Key::Front2) << " Chan  "
              << keyText(Key::Hash) << ' ';

    // The codeplug: settings, and the channel the radio starts on.
    if (codeplug != nullptr) {
        static ChannelSelector selector(*codeplug);
        static ChannelSelector other(*codeplug, ChannelSelector::Role::Other);
        selector.setAdjust(takeKeptChannel);
        selector.load();
        other.setAdjust(takeKeptChannel);
        other.load();
        if (other.current()) {
            otherSide = &other;
        }
        if (selector.current()) {
            channels = &selector;
            dualWatch = selector.settings().dualWatch;
            keyLock.setSettings(selector.settings().keyLock);
            backlightLevel = selector.settings().backlightLevel;
            d.setBacklight(backlightLevel);
            backlightS = selector.settings().backlightS;
            batterySave = selector.settings().batterySave;
            maxVolume = selector.settings().maxVolume;
            if (selector.settings().voiceEnhancement) {
                radio::post(radio::VoiceEnhancement{true});
            }
            plugDmrMicGainDb =
                static_cast<std::uint8_t>(services::microphone_gain::fromLevel(selector.settings().dmrMicrophoneLevel));
            plugFmMicGainDb =
                static_cast<std::uint8_t>(services::microphone_gain::fromLevel(selector.settings().fmMicrophoneLevel));
            gpsAtStart = selector.settings().gps;
            gpsSystems = selector.settings().gpsSystems;
            gpsSystemsRead = selector.settings().gpsSystemsRead;
            timeZoneMinutes = selector.settings().timeZoneMinutes;
            const services::RoamingSettings &roaming = selector.settings().roaming;
            roamingZone = roaming.zone;
            autoRoaming = roaming.automatic;
            loadRoamingSites();
            radio::post(radio::RoamingSetup{roaming});
            std::copy(std::begin(selector.settings().sideShort), std::end(selector.settings().sideShort), sideShort);
            std::copy(std::begin(selector.settings().sideLong), std::end(selector.settings().sideLong), sideLong);
            log::info("ui") << "codeplug: zone " << selector.zone() << " \"" << selector.zoneName() << "\", "
                            << selector.zoneSize() << " channels" << (selector.vfoMode() ? ", VFO" : "") << ", side "
                            << (selector.sideB() ? 'B' : 'A') << (dualWatch ? ", dual watch" : "");
            logLockSettings();
        } else {
            log::warning("ui") << "codeplug: no channel to start on";
        }
        if (const auto p = codeplug->preferences()) {
            homeLayout = p->home;
            menuHelp = p->menuHelp;
            homeUpDown = p->upDown;
            keepAmplifier = p->keepAmplifier;
            audio::setKeepAmplifier(keepAmplifier);
            allRoundVolume = p->allRoundVolume;
            dmrMicGainDb = p->dmrMicGainDb;
            fmMicGainDb = p->fmMicGainDb;
        }
        audio::setVolumeRange(volumeRange());
        postMicrophoneGain();
    }

    View view = View::Start;
    services::PcWrite pcWrite = services::PcWrite::None;
    const os::Ticks startUntil = os::nowMs() + StartScreenMs;
    bool startingShown = false;
    os::Ticks lastSecond = 0;
    os::Ticks noticeUntil = 0;
    bool noticeShown = false;
    bool volumeNoticeUp = false; // the notice up is the volume one
    std::string_view noticeText;
    constexpr os::Ticks NoticeMs = 1500;
    // What messages left out of date: drawn, and sent to the radio, once
    // for the latest state.
    UiPacer pacer;
    auto wholePending = [&] { return (pacer.wanted() & UiPacer::Whole) != 0; };
    // The channel in use to the radio task, if it changed since it was
    // last sent.
    // Whether the user chose one of the channels not yet sent, rather than
    // only changing its settings: the radio task then starts it on its own
    // repeater.
    bool channelChosen = false;
    // The sides swapped since then, and no channel was chosen after.
    bool sidesSwapped = false;
    auto sendChannel = [&] {
        if (!pacer.takeChannel()) {
            return;
        }
        const bool chosen = channelChosen;
        const bool swapped = sidesSwapped;
        channelChosen = false;
        sidesSwapped = false;
        if (channels == nullptr || !channels->current()) {
            return;
        }
        // Each side's receive group list, set before the channels.
        static std::uint32_t groups[CodeplugSource::MaxReceiveGroups];
        auto setGroups = [&](const Channel &c, bool other) {
            std::size_t n = 0;
            if (c.digital() && c.dmr.groupList != services::dmr::ChannelSettings::NoGroupList && codeplug != nullptr) {
                n = codeplug->receiveGroups(c.dmr.groupList, groups);
            }
            radio::setReceiveGroups(std::span(groups, n), other);
        };
        const Channel &c = *channels->current();
        setGroups(c, false);
        radio::UseChannel u{c, channels->squelch(), chosen};
        u.swapped = swapped;
        if (dualWatch && otherSide != nullptr && otherSide->current()) {
            setGroups(*otherSide->current(), true);
            u.dualWatch = true;
            u.watch = *otherSide->current();
            u.watchSquelch = otherSide->squelch();
        }
        radio::useChannel(u);
    };
    // Every other message for the radio task goes after the channel it is
    // meant for.
    auto toRadio = [&](const radio::Message &m) {
        sendChannel();
        return radio::post(m);
    };

    // The standby, log and key test screens take the lock; the zone list,
    // the test pattern and full-screen messages do not.
    auto lockContext = [&] {
        services::KeyLock::Context c;
        c.screenLockable = view == View::Standby || view == View::Gps || view == View::Log || view == View::KeyTest;
        c.transmitting = transmitting;
        c.nowMs = os::nowMs();
        return c;
    };
    auto notice = [&](std::string_view text) {
        volumeNoticeUp = false;
        noticeText = text;
        noticeShown = true;
        noticeUntil = os::nowMs() + NoticeMs;
        pacer.want(UiPacer::Notice, os::nowMs());
    };
    // The radio's chips are up and the start screen is gone.
    auto hardwareUp = [&] { return view != View::Start && radio::ready(); };
    // A key or knob turn refused because the chips are not up yet: on the
    // start screen silently, else with a notice once per press.
    auto refuseNotReady = [&](bool press) {
        if (view == View::Start || !press) {
            return;
        }
        log::info("ui") << "key refused: the radio is not ready";
        notice("Please wait...");
    };
    lib::StaticString<6> clockText;
    lib::StaticString<12> lastCallerText;
    // The home screen's live rows are checked this often.
    constexpr os::Ticks HomeCheckMs = 250;
    os::Ticks lastHomeCheck = 0;
    bool gpsScreenNeed = false;
    // Battery save also decides whether the GPS receiver sleeps between fixes.
    auto setBatterySave = [&](std::uint8_t mode) {
        batterySave = mode;
        toRadio(radio::BatterySave{mode});
        gps::post(gps::PowerSave{mode != 0});
    };
    auto standbyState = [&] {
        StandbyState s;
        s.transmitting = transmitting;
        s.receiving = receiving;
        s.locked = keyLock.locked() || keyLock.settings().forced;
        s.entry = std::string_view(entry, entryLength);
        keysText.clear();
        keysText << quickKeys.view() << (channels != nullptr && channels->vfoMode() ? "MEM" : "VFO");
        s.keys = keysText.view();
        s.gps = gpsState;
        s.layout = homeLayout;
        services::HomeReadings &r = s.readings;
        clockText.clear();
        if (const auto utc = system::utcNow()) {
            clockText = localClockText(*utc);
            r.clockMinutes = (static_cast<std::int64_t>(*utc) + timeZoneMinutes * 60) / 60;
        }
        s.clock = clockText.view();
        r.volume = volumeLevel;
        r.centivolts = (batteryState.millivolts + 5) / 10;
        r.batteryLow = batteryState.low;
        const Channel *ch = channels != nullptr && channels->current() ? &*channels->current() : nullptr;
        s.roaming = ch != nullptr && ch->roams() && roamingSites > 0;
        s.roamSearching = roam.searching;
        s.roamNotHeard = roam.lost;
        s.roamHz = roam.receiveHz;
        s.roamColourCode = roam.colourCode;
        s.roamPosition = roam.site + 1;
        s.roamSite = roam.name;
        if (ch != nullptr && hasTalkgroup(*ch)) {
            nameTalkgroup(ch->dmr.contact);
            s.talkgroup = talkgroupText;
            s.talkgroupName = talkgroupName;
        }
        // The signal: a quiet roaming repeater's last level while it is
        // current, else the level heard in the last moments.
        if (homeLayout.showsSignal()) {
            // The other side heard leaves the main side's repeater quiet.
            const bool quietRepeater = s.roaming && !(receiving && !heardOtherSide) && roam.site >= 0;
            if (quietRepeater) {
                radio::roamingView(roamView);
            }
            const radio::SignalLevel level = radio::signalLevel();
            // Read after the radio's state, so no time it stored is newer.
            const os::Ticks at = os::nowMs();
            if (quietRepeater) {
                for (std::size_t i = 0; i < roamView.count; ++i) {
                    const auto &e = roamView.entries[i];
                    if (e.position == roam.site && e.current(at)) {
                        r.signalKnown = true;
                        r.signalDbm = e.levelDbm();
                    }
                }
            }
            if (!r.signalKnown && level.known && at - level.atMs < SignalHoldMs) {
                r.signalKnown = true;
                r.signalDbm = level.dbm;
            }
        }
        if (lastCallAt != 0) {
            r.lastCallAt = lastCallAt;
            r.lastCallAge = services::ageOf((os::nowMs() - lastCallAt) / 1000);
            s.lastCaller = lastCaller;
            if (lastCaller[0] == '\0') {
                lastCallerText.clear();
                lastCallerText << lastCallerId;
                s.lastCaller = lastCallerText.view();
            }
        }
        if (gpsState.on && gpsState.fix.valid) {
            r.positionKnown = true;
            r.latitudeE5 = gpsState.fix.latitudeE7 / 100;
            r.longitudeE5 = gpsState.fix.longitudeE7 / 100;
        }
        if (dualWatch && otherSide != nullptr && otherSide->current()) {
            const Channel &o = *otherSide->current();
            WatchView &w = s.watch;
            w.on = true;
            w.mainSide = channels->sideB() ? 'B' : 'A';
            w.otherSide = otherSide->sideB() ? 'B' : 'A';
            w.vfo = otherSide->vfoMode();
            w.name = o.name;
            w.position = otherSide->position();
            w.refused = otherSideRefused;
            // A roaming channel there listens through the repeater in use:
            // the main side's when that one roams, else its own.
            const bool through = o.digital() && o.roaming && roamingSites > 0 && roam.site >= 0 && roam.receiveHz != 0;
            w.hz = through ? roam.receiveHz : o.receiveHz;
            w.slot = o.digital() && (through || o.receiveHz != o.transmitHz) ? o.dmr.slot : 0;
            w.heard = receiving && heardOtherSide;
        }
        return s;
    };
    // The home screen is up, not the call screen.
    auto homeShown = [&] { return view == View::Standby && !heard.shown && channels != nullptr; };
    auto callInfo = [&] {
        CallInfo c;
        c.active = heard.active;
        c.allCall = heard.destination == AllCallId;
        c.group = heard.group;
        c.callerName = heard.callerName;
        c.callerId = heard.source;
        c.targetName = heard.target;
        c.targetId = heard.destination;
        c.callerHeadline = heard.caller;
        // The side the call is heard on, with its letter under dual watch.
        const ChannelSelector *side = heard.otherSide && otherSide != nullptr ? otherSide : channels;
        const std::optional<Channel> ch = side != nullptr ? side->current() : std::nullopt;
        if (ch && !ch->direct()) {
            c.slot = ch->dmr.slot;
        }
        callChannel.clear();
        if (dualWatch && side != nullptr) {
            callChannel << (side->sideB() ? 'B' : 'A') << "  ";
        }
        if (ch) {
            callChannel << std::string_view(ch->name);
        }
        c.channel = callChannel.view();
        c.seconds = static_cast<std::uint32_t>(((heard.active ? os::nowMs() : heard.ended) - heard.started) / 1000);
        return c;
    };
    auto barHeader = [&](bool bar) {
        headerGround = colors::Black;
        // Above the status row's rule, so the battery never covers it.
        headerHeight = bar ? StandbyScreen::StatusH - 1 : HeaderFont.height;
        headerTop = bar ? 2 : 0;
    };
    // The menu's settings as the radio has them now.
    auto menuSettings = [&] {
        menu::Settings s;
        s.squelch = channels->squelch();
        if (channels->current()) {
            s.squelchMode = channels->current()->squelchMode;
            s.power = channels->current()->power;
        }
        s.dualWatch = dualWatch;
        s.sideB = channels->sideB();
        s.roaming = autoRoaming;
        s.roamZone = roamingZone;
        s.backlight = static_cast<std::uint8_t>(backlightLevel);
        s.backlightS = backlightS;
        s.keyLock = keyLock.settings();
        s.batterySave = batterySave;
        s.gps = gpsState.on;
        s.gpsSystems = gpsSystems;
        s.timeZoneMinutes = static_cast<std::int16_t>(timeZoneMinutes);
        s.home = homeLayout;
        s.upDown = homeUpDown;
        s.menuHelp = menuHelp;
        s.keepAmplifier = keepAmplifier;
        s.volumeRange = volumeRange();
        s.dmrMicGainDb = dmrMicGainDb;
        s.fmMicGainDb = fmMicGainDb;
        s.plugDmrMicGainDb = plugDmrMicGainDb;
        s.plugFmMicGainDb = plugFmMicGainDb;
        return s;
    };
    // A row's value: the setting's, or the state of what the row opens.
    auto rowValue = [&](menu::Row row, const menu::Settings &s) {
        menu::ValueText t;
        if (row.opensGroup()) {
            return t;
        }
        switch (row.item) {
        case menu::Item::RoamStatus:
            radio::roamingView(roamView);
            t << roamStateText(roamView).view();
            break;
        case menu::Item::GpsStatus:
            t << (!gpsState.on ? "Off" : gpsState.asleep ? "Sleeping"
                    : gpsState.fix.valid                 ? "Fix"
                    : gpsState.receiving                 ? "Searching"
                                                         : "No data");
            break;
        case menu::Item::RoamZone: {
            std::array<char, CodeplugSource::ZoneNameBytes + 1> name{};
            t << (roamingZone != services::RoamingSettings::NoZone && codeplug->roamingZoneName(roamingZone, name)
                    ? std::string_view(name.data())
                    : std::string_view("-"));
            break;
        }
        default:
            if (menu::info(row.item).kind == menu::Kind::Value) {
                t = menu::valueText(row.item, menu::choiceOf(row.item, s));
            }
            break;
        }
        return t;
    };
    // The menu list: up to five rows around the one chosen, and the panel
    // about it.
    // Without the panel, as a list of ListRows rows, the version as its
    // row's value.
    auto drawMenu = [&] {
        static ListRow rows[ListRows];
        static menu::ValueText values[ListRows];
        const menu::GroupInfo &g = menuNav.groupInfo();
        const int shown = menuHelp ? MenuRows : ListRows;
        const std::size_t first = firstShown(menuNav.row(), g.rows.size(), shown);
        const menu::Settings s = menuSettings();
        std::size_t n = 0;
        for (; n < static_cast<std::size_t>(shown) && first + n < g.rows.size(); ++n) {
            const menu::Row row = g.rows[first + n];
            values[n] = rowValue(row, s);
            if (!menuHelp && !row.opensGroup() && row.item == menu::Item::Version) {
                values[n] << Version;
            }
            rows[n] = {menu::label(row), values[n].view(), row.opensGroup() || menu::info(row.item).kind == menu::Kind::Screen};
        }
        if (!menuHelp) {
            drawListScreen(d, menu::groupTitle(menuNav.group()).view(), std::span(rows, n), first, g.rows.size(),
                menuNav.row(), menuNav.hint());
            return;
        }
        std::string_view about1;
        std::string_view about2;
        lib::StaticString<24> uptime;
        if (menuNav.current().item == menu::Item::Version) {
            uptime << "up " << os::nowMs() / 60'000 << " min";
            about1 = Version;
            about2 = uptime.view();
        } else {
            menu::splitAbout(menu::about(menuNav.current()), about1, about2);
        }
        drawMenuScreen(d, menu::groupTitle(menuNav.group()).view(), std::span(rows, n), first, g.rows.size(), menuNav.row(),
            about1, about2, menuNav.hint());
    };
    auto drawMenuValue = [&] {
        drawValueScreen(d, menu::valueTitle(menuNav.group(), menuNav.current().item).view(), menuNav.choices(),
            menuNav.cursor(), menuNav.inUse(), menuNav.hint());
    };
    // The key hint under the zone list and the roaming status.
    auto listHint = [&]() -> std::string_view {
        return view == View::RoamStatus ? "Menu: search   Exit: back" : "Menu: use   Exit: back";
    };
    auto textOptionInUse = [&] {
        return textOption == Prediction ? (textEditor.predictive() ? 1 : 0) : static_cast<int>(textLanguage);
    };
    auto drawTextOptions = [&] {
        if (textChoosing) {
            drawValueScreen(d, textOption == Prediction ? "Text > Prediction" : "Text > Language", menuNav.choices(),
                static_cast<std::size_t>(textChoice), static_cast<std::size_t>(textOptionInUse()), "Menu: set   Exit: back");
            return;
        }
        const bool canPredict = textEditor.canPredict();
        const ListRow rows[TextOptionCount] = {
            {"Prediction", !canPredict ? "N/A" : textEditor.predictive() ? "On"
                                                                         : "Off"},
            {"Language", textEditor.language().name},
            {"Clear text", {}},
        };
        drawListScreen(d, "Text > Options", rows, 0, TextOptionCount, static_cast<std::size_t>(textOption),
            textOption == Prediction && !canPredict ? "Exit: back" : textOption == ClearText ? "Menu: clear   Exit: back"
                                                                                             : "Menu: change   Exit: back");
    };
    // The whole screen for the view; only through the pacer.
    auto drawView = [&] {
        const bool radioScreen =
            view == View::Standby || isList(view) || view == View::Gps || view == View::TextInput || view == View::TextOptions || view == View::Credits;
        barHeader(radioScreen);
        if (view == View::Standby && heard.shown) {
            standby.drawCall(d, standbyState(), callInfo());
            drawBattery(d);
        } else if (view == View::Standby) {
            standby.draw(d, *channels, standbyState());
            drawBattery(d);
        } else if (view == View::Gps) {
            standby.drawStatus(d, standbyState());
            drawBattery(d);
            drawGpsScreen(d, gpsState, true);
        } else if (view == View::Menu) {
            standby.drawStatus(d, standbyState());
            drawBattery(d);
            if (menuNav.choosing()) {
                drawMenuValue();
            } else {
                drawMenu();
            }
        } else if (isList(view)) {
            standby.drawStatus(d, standbyState());
            drawBattery(d);
            zonePicker.draw(d, listHint());
        } else if (view == View::Log) {
            showLog(d);
        } else if (HasKeyTest && view == View::KeyTest) {
            keyTest.draw(d);
        } else if (view == View::Updating) {
            drawUpdating(d, pcWrite, os::nowMs() / UpdatingStepMs, true);
        } else if (view == View::TextInput) {
            standby.drawStatus(d, standbyState());
            drawBattery(d);
            textScreen.draw(d, StandbyScreen::StatusH, textEditor, "Text input", keyText(Key::Front1));
        } else if (view == View::TextOptions) {
            standby.drawStatus(d, standbyState());
            drawBattery(d);
            drawTextOptions();
        } else if (view == View::Credits) {
            standby.drawStatus(d, standbyState());
            drawBattery(d);
            credits.draw(d);
        }
    };
    // The whole screen is out of date; a full redraw covers any notice, so
    // the next one is drawn whole.
    auto redrawView = [&] {
        noticeShown = false;
        volumeNoticeUp = false;
        pacer.want(UiPacer::Whole, os::nowMs());
    };
    // Draws what the pacer holds, then the notice, if one is up, on top.
    auto drawPending = [&] {
        const os::Ticks start = os::nowMs();
        const std::uint8_t parts = pacer.takeDrawing();
        if ((parts & UiPacer::Whole) != 0) {
            drawView();
        } else {
            if ((parts & UiPacer::Menu) != 0 && view == View::Menu) {
                if (menuNav.choosing()) {
                    drawMenuValue();
                } else {
                    drawMenu();
                }
            }
            if ((parts & UiPacer::List) != 0 && isList(view)) {
                zonePicker.draw(d, listHint());
            }
            if ((parts & UiPacer::Log) != 0 && view == View::Log && !noticeShown) {
                logView.draw(d, HeaderFont.height, false);
            }
            if ((parts & UiPacer::Text) != 0 && view == View::TextInput) {
                textScreen.draw(d, StandbyScreen::StatusH, textEditor, "Text input", keyText(Key::Front1));
            } else if ((parts & UiPacer::Text) != 0 && view == View::TextOptions) {
                drawTextOptions();
            } else if ((parts & UiPacer::Text) != 0 && view == View::Credits) {
                credits.draw(d);
            }
        }
        if (noticeShown && volumeNoticeUp) {
            drawVolumeNotice(d, volumeLevel, true);
        } else if (noticeShown) {
            drawNotice(d, noticeText);
        }
        pacer.drawn(start, os::nowMs());
    };
    auto show = [&](View v) {
        view = v;
        redrawView();
    };
    // The screen Exit held goes to: standby, or from the log the key test.
    // The log opens from the menu.
    auto nextView = [&] {
        if (view == View::Log && HasKeyTest) {
            return View::KeyTest;
        }
        return channels != nullptr ? View::Standby : View::Log;
    };
    using Verdict = services::KeyLock::Verdict;
    auto refreshLockMark = [&] {
        if (view == View::Log || view == View::KeyTest) {
            drawLockMark(d);
        } else if (view == View::Standby || isList(view) || view == View::Gps || view == View::TextInput || view == View::TextOptions || view == View::Credits) {
            standby.drawStatus(d, standbyState());
            drawBattery(d);
        }
    };
    // Changes kept in the codeplug; the store writes them after a quiet time.
    auto keepSettings = [&] {
        if (settingsStore == nullptr || channels == nullptr) {
            return;
        }
        CodeplugSettings s = channels->settings();
        s.sideBMain = channels->sideB();
        s.dualWatch = dualWatch;
        s.keyLock = keyLock.settings();
        s.batterySave = batterySave;
        s.maxVolume = maxVolume;
        s.backlightS = backlightS;
        if (backlightLevel >= 1) {
            s.backlightLevel = static_cast<std::uint8_t>(backlightLevel);
        }
        s.gps = gpsAtStart;
        s.gpsSystems = gpsSystems;
        s.gpsSystemsRead = gpsSystemsRead;
        s.timeZoneMinutes = static_cast<std::int16_t>(timeZoneMinutes);
        s.roaming.zone = roamingZone;
        s.roaming.automatic = autoRoaming;
        settingsStore->keepSettings(s, os::nowMs());
    };
    auto keepPreferences = [&] {
        if (settingsStore != nullptr) {
            services::RadioPreferences p;
            p.home = homeLayout;
            p.menuHelp = menuHelp;
            p.upDown = homeUpDown;
            p.keepAmplifier = keepAmplifier;
            p.allRoundVolume = allRoundVolume;
            p.dmrMicGainDb = dmrMicGainDb;
            p.fmMicGainDb = fmMicGainDb;
            settingsStore->keepPreferences(p, os::nowMs());
        }
    };
    // Keeps the channel's value of @p item alone, the one the user changed.
    auto keepChannel = [&](menu::Item item) {
        if (settingsStore != nullptr && channels != nullptr && channels->current() &&
            channels->channelIndex() != CodeplugSource::NoChannel) {
            settingsStore->keepChannel(channels->channelIndex(), menu::channelValues(item, menuSettings()), os::nowMs());
        }
    };
    // The channel in use to the radio task. @p chosen: the user chose it, so
    // the zone and the channel's place in it are kept; false when only its
    // settings changed.
    // @p keepHeard: the call shown goes on, as on a swap of the sides.
    auto useChannel = [&](bool chosen = true, bool keepHeard = false) {
        if (channels == nullptr || !channels->current()) {
            return;
        }
        heard.shown = heard.shown && keepHeard;
        channelChosen = channelChosen || chosen;
        sidesSwapped = sidesSwapped && !chosen;
        pacer.want(UiPacer::Channel, os::nowMs());
        if (view == View::Standby) {
            redrawView();
        }
        if (chosen && settingsStore != nullptr && !channels->vfoMode()) {
            settingsStore->keepZone(channels->sideB(), channels->zone(),
                static_cast<std::uint16_t>(channels->position() - 1), os::nowMs());
        }
    };
    // The zone and channel in use, to the log; @p ok false says the one
    // asked for was not found.
    auto logPlace = [&](bool ok) {
        const auto &c = channels->current();
        log::info("ui") << (ok ? "" : "not found; ") << "zone " << static_cast<int>(channels->zone()) << " ("
                        << channels->zoneName() << "), channel " << channels->position() << " of "
                        << channels->zoneSize() << ": " << (c ? c->name : "-") << ", " << (c ? c->receiveHz / 1000 : 0)
                        << " kHz" << (c && c->roams() ? ", roaming" : "");
    };
    // Dual watch on or off: the other side is sent with the channel, kept
    // in the codeplug.
    auto setDualWatch = [&](bool on) {
        dualWatch = on;
        log::info("ui") << "dual watch " << (on ? "on" : "off");
        keepSettings();
        useChannel(false);
    };
    // The other side becomes the main one: PTT, the knob, the zone list
    // and the menu's channel settings work on it from now on. Kept in the
    // codeplug. A notice tells of it unless the menu set it (@p tell).
    auto swapSides = [&](bool tell) {
        if (otherSide == nullptr || !otherSide->current()) {
            notice("No other side");
            return;
        }
        // It would end the transmission on the side it is on.
        if (transmitting) {
            notice("Not during TX");
            return;
        }
        // One copy of the settings stays current: the main side's.
        otherSide->takeSettings(channels->settings());
        std::swap(channels, otherSide);
        entryLength = 0;
        // What was heard on one side is heard on the other one now.
        heard.otherSide = !heard.otherSide;
        heardOtherSide = receiving && !heardOtherSide;
        logPlace(true);
        log::info("ui") << "main side " << (channels->sideB() ? 'B' : 'A');
        keepSettings();
        useChannel(false, true);
        // Swapped twice before the radio task took it, nothing swapped.
        sidesSwapped = !sidesSwapped;
        if (tell) {
            notice(channels->sideB() ? "Main side: B" : "Main side: A");
        }
    };
    // A swap from a side key or the console: on the home screen only, as
    // other screens show the main side's settings, or a list of its zones
    // and channels.
    auto swapByKey = [&] {
        if (view == View::Standby) {
            swapSides(true);
        } else {
            notice("Home screen only");
        }
    };
    // The channel, or in the VFO its frequency, @p moved steps on, as the
    // channel knob turns it.
    auto stepChannel = [&](int moved) {
        entryLength = 0;
        if (channels->vfoMode()) {
            channels->tune(channels->current()->receiveHz + static_cast<std::uint32_t>(moved * static_cast<int>(VfoStepHz)));
        } else {
            channels->step(moved);
        }
        useChannel();
    };
    auto tuneEntry = [&] {
        std::uint32_t khz = 0;
        for (std::size_t i = 0; i < EntryDigits; ++i) {
            khz = khz * 10 + static_cast<std::uint32_t>(i < entryLength ? entry[i] - '0' : 0);
        }
        entryLength = 0;
        channels->tune(khz * 1000);
        log::info("ui") << "VFO " << khz / 1000 << "." << khz % 1000 / 100 << khz % 100 / 10 << khz % 10 << " MHz";
        useChannel();
        redrawView();
    };
    auto openZonePicker = [&] {
        static std::uint8_t used[CodeplugSource::MaxZones];
        zonePicker.open("Zone");
        const std::size_t n = channels->zones(used);
        for (std::size_t i = 0; i < n; ++i) {
            char name[ChannelSelector::NameBytes];
            channels->zoneLabel(used[i], name);
            zonePicker.add(used[i], name);
        }
        zonePicker.select(channels->zone());
        show(View::ZonePicker);
    };
    // Puts the menu's settings @p s into use where they differ from the
    // radio's.
    auto useSettings = [&](const menu::Settings &s) {
        const menu::Settings was = menuSettings();
        bool channel = false;
        if (s.squelch != was.squelch) {
            channels->setSquelch(s.squelch);
            log::info("ui") << "squelch " << s.squelch;
            channel = true;
        }
        // The other side on the same channel takes the same values.
        ChannelSelector *same = otherSide != nullptr && otherSide->current() &&
                channels->channelIndex() != CodeplugSource::NoChannel &&
                otherSide->channelIndex() == channels->channelIndex()
            ? otherSide
            : nullptr;
        if (s.squelchMode != was.squelchMode) {
            channels->setSquelchMode(s.squelchMode);
            if (same != nullptr) {
                same->setSquelchMode(s.squelchMode);
            }
            log::info("ui") << "squelch type "
                            << menu::valueText(menu::Item::SquelchMode, menu::choiceOf(menu::Item::SquelchMode, s)).view();
            channel = true;
        }
        if (s.power != was.power) {
            channels->setPower(s.power);
            if (same != nullptr) {
                same->setPower(s.power);
            }
            log::info("ui") << "power " << static_cast<int>(s.power);
            channel = true;
        }
        if (s.dualWatch != was.dualWatch) {
            setDualWatch(s.dualWatch);
        }
        if (s.sideB != was.sideB) {
            swapSides(false);
        }
        if (s.roaming != was.roaming) {
            autoRoaming = s.roaming;
            toRadio(radio::RoamAutomatic{autoRoaming});
            log::info("ui") << "auto roaming " << (autoRoaming ? "on" : "off");
        }
        if (s.roamZone != was.roamZone) {
            roamingZone = s.roamZone;
            loadRoamingSites();
            log::info("ui") << "roaming zone " << roamingZone << ", " << roamingSites << " repeaters";
            channel = true;
        }
        if (s.backlight != was.backlight) {
            backlightLevel = s.backlight;
            d.setBacklight(backlightLevel);
            log::info("ui") << "brightness " << backlightLevel;
        }
        if (s.backlightS != was.backlightS) {
            backlightS = s.backlightS;
            log::info("ui") << "light time " << menu::valueText(menu::Item::BacklightTime, backlightS).view();
        }
        if (s.keyLock != was.keyLock) {
            keyLock.setSettings(s.keyLock);
            logLockSettings();
        }
        if (s.batterySave != was.batterySave) {
            setBatterySave(s.batterySave);
        }
        if (s.gps != was.gps) {
            // The menu shows the new value before the gps task reports it.
            gpsState.on = s.gps;
            gpsAtStart = s.gps;
            gps::post(gps::Power{s.gps});
        }
        if (s.gpsSystems != was.gpsSystems) {
            gpsSystems = s.gpsSystems;
            gps::post(gps::Systems{gpsSystems});
        }
        if (s.timeZoneMinutes != was.timeZoneMinutes) {
            timeZoneMinutes = s.timeZoneMinutes;
            log::info("ui") << "time zone " << menu::valueText(menu::Item::TimeZone, timeZoneMinutes).view();
        }
        if (s.menuHelp != was.menuHelp) {
            menuHelp = s.menuHelp;
            log::info("ui") << "menu help " << (menuHelp ? "shown" : "hidden");
        }
        if (s.keepAmplifier != was.keepAmplifier) {
            keepAmplifier = s.keepAmplifier;
            audio::setKeepAmplifier(keepAmplifier);
            log::info("ui") << "speaker amplifier " << (keepAmplifier ? "stays on" : "on for sound only");
        }
        if (s.volumeRange != was.volumeRange) {
            allRoundVolume = s.volumeRange == services::VolumeRange::AllRound;
            if (!allRoundVolume) {
                maxVolume = static_cast<std::uint8_t>(s.volumeRange) - static_cast<std::uint8_t>(services::VolumeRange::Indoor);
            }
            audio::setVolumeRange(s.volumeRange);
            log::info("ui") << "volume range "
                            << menu::valueText(menu::Item::VolumeRange, menu::choiceOf(menu::Item::VolumeRange, s)).view();
        }
        if (s.home != was.home) {
            homeLayout = s.home;
            log::info("ui") << "home screen "
                            << menu::valueText(menu::Item::HomePreset, menu::choiceOf(menu::Item::HomePreset, s)).view();
        }
        if (s.upDown != was.upDown) {
            homeUpDown = s.upDown;
            log::info("ui") << "up/down "
                            << menu::valueText(menu::Item::HomeUpDown, menu::choiceOf(menu::Item::HomeUpDown, s)).view();
        }
        if (s.dmrMicGainDb != was.dmrMicGainDb || s.fmMicGainDb != was.fmMicGainDb) {
            dmrMicGainDb = s.dmrMicGainDb;
            fmMicGainDb = s.fmMicGainDb;
            postMicrophoneGain();
        }
        if (channel) {
            useChannel(false);
        }
    };
    // @p value of @p item into use, not kept.
    auto useMenuValue = [&](menu::Item item, std::int32_t value) {
        menu::Settings s = menuSettings();
        menu::setChoice(item, value, s);
        useSettings(s);
    };
    // The value chosen in the menu takes effect at once and is kept in the
    // codeplug.
    auto applyMenuValue = [&](menu::Item item, std::int32_t value) {
        if (item == menu::Item::GpsSystems) {
            gpsSystemsRead = true;
        }
        useMenuValue(item, value);
        switch (menu::keptIn(item)) {
        case menu::Kept::Settings:
            keepSettings();
            break;
        case menu::Kept::Preferences:
            keepPreferences();
            break;
        case menu::Kept::SettingsAndPreferences:
            keepSettings();
            keepPreferences();
            break;
        case menu::Kept::Channel:
            keepChannel(item);
            break;
        case menu::Kept::No:
            break;
        }
    };
    // Lists the choices that come from the codeplug.
    auto listCodeplugChoices = [&](menu::Item item, menu::Choices &out) {
        if (item != menu::Item::RoamZone) {
            return;
        }
        std::uint8_t zones[CodeplugSource::MaxRoamingZones];
        const std::size_t n = codeplug->roamingZones(zones);
        for (std::size_t i = 0; i < n; ++i) {
            std::array<char, CodeplugSource::ZoneNameBytes + 1> name{};
            codeplug->roamingZoneName(zones[i], name);
            out.add(zones[i], name.data());
        }
        if (n == 0) {
            out.add(services::RoamingSettings::NoZone, "None");
        }
    };
    // The screen a menu row opens.
    auto showItem = [&](menu::Item item) {
        switch (item) {
        case menu::Item::RoamStatus:
            zonePicker.open("Roaming");
            fillRoamStatus(zonePicker);
            show(View::RoamStatus);
            break;
        case menu::Item::GpsStatus:
            show(View::Gps);
            break;
        case menu::Item::Log:
            show(View::Log);
            break;
        case menu::Item::KeyTest:
            show(View::KeyTest);
            break;
        case menu::Item::TextInput:
            show(View::TextInput);
            break;
        case menu::Item::Credits:
            credits.open(hasDictionary());
            show(View::Credits);
            break;
        default:
            break;
        }
    };
    // Carries out what a key or the knob did in the menu.
    auto menuStep = [&](menu::Navigator::Step step) {
        using Step = menu::Navigator::Step;
        switch (step) {
        case Step::None:
            break;
        case Step::Moved:
            // Tried at once where that is harmless; Menu keeps it.
            if (menuNav.choosing() && menu::previews(menuNav.current().item)) {
                useMenuValue(menuNav.current().item, menuNav.chosen());
            }
            pacer.want(UiPacer::Menu, os::nowMs());
            break;
        case Step::Opened:
            show(View::Menu);
            break;
        case Step::Choose: {
            const menu::Item item = menuNav.current().item;
            if (!menu::listChoices(item, menuNav.choices(), menuSettings())) {
                listCodeplugChoices(item, menuNav.choices());
            }
            const std::int32_t inUse = menu::choiceOf(item, menuSettings());
            menu::addInUse(item, inUse, menuNav.choices());
            menuNav.choose(inUse);
            show(View::Menu);
            break;
        }
        case Step::Set:
            applyMenuValue(menuNav.current().item, menuNav.chosen());
            show(menuNav.isOpen() ? View::Menu : View::Standby);
            break;
        case Step::Restore:
            if (menu::previews(menuNav.current().item)) {
                useMenuValue(menuNav.current().item, menuNav.was());
            }
            show(View::Menu);
            break;
        case Step::Show:
            showItem(menuNav.current().item);
            break;
        case Step::Left:
            show(View::Standby);
            break;
        }
    };
    auto drawTextScreen = [&] { pacer.want(UiPacer::Text, os::nowMs()); };
    auto moveTextOption = [&](int steps) {
        const int n = textChoosing ? static_cast<int>(menuNav.choices().size()) : static_cast<int>(TextOptionCount);
        int &at = textChoosing ? textChoice : textOption;
        at = ((at + steps) % n + n) % n;
        drawTextScreen();
    };
    // Menu on a row of the options.
    auto openTextOption = [&] {
        menu::Choices &choices = menuNav.choices();
        switch (textOption) {
        case Prediction:
            if (!textEditor.canPredict()) {
                drawTextScreen();
                return;
            }
            choices.clear();
            choices.add(0, "Off");
            choices.add(1, "On");
            break;
        case ClearText:
            textEditor.clear();
            show(View::TextInput);
            return;
        default:
            choices.clear();
            for (const TextLanguage &l : textLanguages()) {
                choices.add(static_cast<std::int32_t>(choices.size()), l.name);
            }
            break;
        }
        textChoosing = true;
        textChoice = textOptionInUse();
        show(View::TextOptions);
    };
    // The choice made on a value screen of the options.
    auto setTextOption = [&] {
        if (textOption == Prediction) {
            textEditor.setPredictive(textChoice != 0);
        } else if (static_cast<std::size_t>(textChoice) != textLanguage) {
            textLanguage = static_cast<std::size_t>(textChoice);
            textEditor.setLanguage(textLanguages()[textLanguage]);
        }
    };
    auto textKey = [&](Key key, KeyDebouncer::EventType type) {
        using Type = KeyDebouncer::EventType;
        if (view == View::TextOptions) {
            const bool press = type == Type::Press;
            if ((press || type == Type::Repeat) && (key == Key::Up || key == Key::Down)) {
                moveTextOption(key == Key::Up ? -1 : 1);
            } else if (press && textChoosing && (key == Key::Menu || key == Key::Exit)) {
                if (key == Key::Menu) {
                    setTextOption();
                }
                textChoosing = false;
                show(View::TextOptions);
            } else if (press && key == Key::Exit) {
                show(View::TextInput);
            } else if (press && !textChoosing) {
                // A digit opens its row, as in the menu.
                const int row = static_cast<int>(key) - static_cast<int>(Key::Digit1);
                if (key != Key::Menu && (row < 0 || row >= TextOptionCount)) {
                    return;
                }
                if (key != Key::Menu) {
                    textOption = row;
                }
                openTextOption();
            }
            return;
        }
        switch (textEditor.key(key, type, os::nowMs())) {
        case TextEditor::Result::Changed:
            drawTextScreen();
            break;
        case TextEditor::Result::Accepted: // the test only keeps the text
        case TextEditor::Result::Leave:
            show(View::Menu);
            break;
        case TextEditor::Result::Options:
            textOption = 0;
            textChoosing = false;
            show(View::TextOptions);
            break;
        case TextEditor::Result::Unchanged:
            break;
        }
    };
    // In the credits Up and Down turn the page, the knob moves by a line.
    auto creditsKey = [&](Key key, KeyDebouncer::EventType type) {
        using Type = KeyDebouncer::EventType;
        const bool press = type == Type::Press;
        if ((press || type == Type::Repeat) && (key == Key::Up || key == Key::Down)) {
            if (credits.move(key == Key::Up ? -TextLines : TextLines)) {
                drawTextScreen();
            }
        } else if (press && (key == Key::Exit || key == Key::Menu)) {
            show(View::Menu);
        }
    };
    // A key on the standby screen or the zone list, after the lock let it
    // through.
    // P2 held swaps the sides; its press opens the channel settings on the
    // release before that. Only a press taken on the home screen or a list
    // counts: the key lock lets every release through.
    bool front2Pressed = false;
    bool front2Held = false;
    auto channelKey = [&](Key key, KeyDebouncer::EventType type) {
        using Type = KeyDebouncer::EventType;
        const bool press = type == Type::Press;
        const bool step = press || type == Type::Repeat;
        if (view == View::Menu) {
            const bool digit = key >= Key::Digit1 && key <= Key::Digit9;
            if ((step && (key == Key::Up || key == Key::Down)) || (press && (key == Key::Menu || key == Key::Exit || digit))) {
                menuStep(menuNav.press(key));
            }
            return;
        }
        if (view == View::RoamStatus) {
            if (step && (key == Key::Up || key == Key::Down)) {
                zonePicker.move(key == Key::Up ? -1 : 1);
                pacer.want(UiPacer::List, os::nowMs());
            } else if (press && key == Key::Menu && zonePicker.chosen() == SearchNowRow) {
                toRadio(radio::RoamNow{});
            } else if (press && key == Key::Exit) {
                show(View::Menu);
            }
            return;
        }
        if (view == View::ZonePicker) {
            if (step && (key == Key::Up || key == Key::Down)) {
                zonePicker.move(key == Key::Up ? -1 : 1);
                pacer.want(UiPacer::List, os::nowMs());
            } else if (press && (key == Key::Menu || key == Key::Front1)) {
                const bool ok = channels->selectZone(zonePicker.chosen());
                show(View::Standby);
                if (ok) {
                    useChannel();
                } else {
                    notice("No channels");
                }
            } else if (press && key == Key::Exit) {
                show(View::Standby);
            }
            return;
        }
        // A key on the call screen goes back to standby; Exit does only that.
        if (press && heard.shown) {
            heard.shown = false;
            redrawView();
            if (key == Key::Exit) {
                return;
            }
        }
        // Up and Down step the zone, or the channel as the knob does, as
        // set in the menu; a zone step does nothing in the VFO.
        if (step && (key == Key::Up || key == Key::Down)) {
            const int dir = key == Key::Up ? 1 : -1;
            if (homeUpDown == services::HomeUpDown::Channel) {
                stepChannel(dir);
            } else if (homeUpDown == services::HomeUpDown::Zone && !channels->vfoMode()) {
                entryLength = 0;
                const bool ok = channels->stepZone(dir);
                useChannel();
                logPlace(ok);
            }
        } else if (press && key >= Key::Digit0 && key <= Key::Digit9) {
            if (entryLength < EntryDigits) {
                entry[entryLength++] = static_cast<char>('0' + static_cast<int>(key) - static_cast<int>(Key::Digit0));
            }
            if (entryLength == EntryDigits) {
                tuneEntry();
            } else {
                redrawView();
            }
        } else if (press && key == Key::Menu && entryLength > 0) {
            tuneEntry();
        } else if (press && key == Key::Menu) {
            menuNav.open();
            show(View::Menu);
        } else if (press && key == Key::Exit && entryLength > 0) {
            entryLength = 0;
            redrawView();
        } else if (press && key == Key::Hash) {
            entryLength = 0;
            if (channels->vfoMode()) {
                channels->memoryMode();
            } else {
                channels->tune(channels->current()->receiveHz);
            }
            useChannel();
            redrawView();
        } else if (press && key == Key::Front1) {
            entryLength = 0;
            openZonePicker();
        } else if (press && key == Key::Front2) {
            front2Pressed = true;
            front2Held = false;
        } else if (key == Key::Front2 && type == Type::LongPress && front2Pressed) {
            entryLength = 0;
            front2Held = true;
            swapByKey();
        } else if (key == Key::Front2 && type == Type::Release) {
            if (front2Pressed && !front2Held) {
                entryLength = 0;
                menuNav.open(menu::Group::Channel, true);
                show(View::Menu);
            }
            front2Pressed = false;
            front2Held = false;
        }
    };
    // A side key's function: on the press when it has no long-press
    // function, else on the release before a long press.
    auto sideKey = [&](Key key, KeyDebouncer::EventType type) {
        using Type = KeyDebouncer::EventType;
        const std::size_t k = static_cast<std::size_t>(key) - static_cast<std::size_t>(Key::Side1);
        services::KeyFunction f = services::KeyFunction::None;
        if (type == Type::Press) {
            sidePressed[k] = true;
            sideLongDone[k] = false;
            f = sideLong[k] == services::KeyFunction::None ? sideShort[k] : services::KeyFunction::None;
        } else if (type == Type::LongPress && sidePressed[k]) {
            sideLongDone[k] = true;
            f = sideLong[k];
        } else if (type == Type::Release) {
            if (sidePressed[k] && sideLong[k] != services::KeyFunction::None && !sideLongDone[k]) {
                f = sideShort[k];
            }
            sidePressed[k] = false;
        }
        if (f == services::KeyFunction::Roam) {
            toRadio(radio::RoamNow{});
        } else if (f == services::KeyFunction::SwapSides) {
            swapByKey();
        }
    };
    auto onLockVerdict = [&](Verdict v) {
        if (v == Verdict::Locked || v == Verdict::Unlocked) {
            refreshLockMark();
        }
        switch (v) {
        case Verdict::Pass:
        case Verdict::Ignored:
            break;
        case Verdict::Refused:
            audio::post(audio::Beep{audio::Sound::Refused});
            notice("Keys locked");
            break;
        case Verdict::Locked:
            audio::post(audio::Beep{audio::Sound::Locked});
            log::info("ui") << "keys locked";
            notice("Keys locked");
            break;
        case Verdict::UnlockPrompt:
            notice("* to unlock");
            break;
        case Verdict::Unlocked:
            audio::post(audio::Beep{audio::Sound::Unlocked});
            log::info("ui") << "keys unlocked";
            notice("Keys unlocked");
            break;
        }
    };

    // The screen for a write from the PC goes over any other but the start
    // screen, and keeps the light on.
    os::Ticks lastUpdatingStep = 0;
    auto followUpdate = [&] {
        if (pcWrite != services::PcWrite::None && view != View::Start) {
            useLight(d);
            if (view != View::Updating) {
                if (view == View::Menu && menuNav.choosing()) {
                    // As Exit does: a value only being tried is not kept.
                    menuStep(menuNav.press(Key::Exit));
                }
                entryLength = 0;
                show(View::Updating);
            }
        } else if (pcWrite == services::PcWrite::None && view == View::Updating) {
            show(channels != nullptr ? View::Standby : View::Log);
        }
    };
    auto showSwitchingOff = [&] {
        pacer.takeDrawing();
        view = View::Message;
        d.fillRect(0, 0, d.width(), d.height(), colors::Black);
        drawText(d, fonts::Spleen8x16, (d.width() - 14 * 8) / 2, (d.height() - 16) / 2, "Switching off", colors::White,
            colors::Black);
    };
    // Switched off: only the "switching off" screen, then the backlight
    // and the panel going off.
    auto whileOff = [&](const Message &m) {
        if (std::holds_alternative<SwitchingOff>(m)) {
            showSwitchingOff();
        } else if (const auto *b = std::get_if<Backlight>(&m); b != nullptr && b->level == 0) {
            backlightLit = false;
            d.setBacklight(0);
            services::power::release(services::power::AwakeReason::Display);
            log::info("ui") << "backlight 0";
        } else if (const auto *p = std::get_if<PanelPower>(&m); p != nullptr && !p->on) {
            d.setPanelOn(false);
        }
    };

    while (!os::stopRequested()) {
        if (settingsStore != nullptr) {
            const services::SaveResult saved = settingsStore->flush(os::nowMs());
            if (saved == services::SaveResult::Saved) {
                log::info("ui") << "settings kept in the codeplug";
            } else if (saved == services::SaveResult::Busy) {
                log::info("ui") << "settings wait: the PC is programming";
            } else if (saved == services::SaveResult::Failed) {
                log::warning("ui") << "settings not kept: the codeplug write failed";
            }
        }
        Message m;
        // Switched off, the ui only shows that, then turns the display off;
        // keys, the knobs and everything else are dropped.
        if (system::switchedOff()) {
            if (inbox.receive(m, OffWaitMs)) {
                whileOff(m);
            }
            continue;
        }
        // While something is out of date, only as long as the pacer allows:
        // a message that comes meanwhile is handled first.
        const bool got = inbox.receive(m, pacer.waitMs(os::nowMs(), RedrawStepMs));
        if (got) {
            auto refreshValues = [&] {
                if (HasKeyTest && view == View::KeyTest) {
                    keyTest.drawValues(d);
                }
            };
            lib::visit(lib::Overload{
                           [&](const Backlight &b) {
                               backlightLevel = b.level;
                               d.setBacklight(b.level);
                               backlightLit = true;
                               lastLightUse = os::nowMs();
                               services::power::hold(services::power::AwakeReason::Display);
                               log::info("ui") << "backlight " << b.level;
                           },
                           [&](const BacklightTime &t) {
                               backlightS = t.seconds;
                               useLight(d);
                               log::info("ui") << "light time " << menu::valueText(menu::Item::BacklightTime, backlightS).view();
                               keepSettings();
                           },
                           [&](const ShowTestPattern &) {
                               pacer.takeDrawing();
                               drawTestPattern(d);
                               view = View::TestPattern;
                           },
                           [&](const ShowLog &) { show(View::Log); },
                           [&](const ShowTextInput &) {
                               // Exit then leads to the menu row it is under.
                               menuNav.open(menu::Group::Tools);
                               show(View::TextInput);
                           },
                           [&](const ShowKeyTest &) {
                               if constexpr (HasKeyTest) {
                                   show(View::KeyTest);
                               } else {
                                   log::info("ui") << "no key test in this build";
                               }
                           },
                           [&](const ToggleView &) { show(nextView()); },
                           [&](const PanelPower &p) { d.setPanelOn(p.on); },
                           [&](const Keys &k) {
                               if constexpr (HasKeyTest) {
                                   keyTest.setKeys(d, k.mask, view == View::KeyTest);
                               }
                           },
                           [&](const KeyEvent &e) {
                               using Type = KeyDebouncer::EventType;
                               useLight(d);
                               // A press forgets the one before: only one that reaches
                               // its key's handler below counts for the release.
                               if (e.type == Type::Press && e.key == Key::Front2) {
                                   front2Pressed = false;
                               } else if (e.type == Type::Press && e.key >= Key::Side1 && e.key <= Key::Side3) {
                                   sidePressed[static_cast<std::size_t>(e.key) - static_cast<std::size_t>(Key::Side1)] = false;
                               }
                               if (pcWrite != services::PcWrite::None && !(e.key == Key::Ptt && e.type == Type::Release)) {
                                   return;
                               }
                               // Until the radio's chips are up, at start-up or while one
                               // restarts, every key is refused: nothing may reach them
                               // half set up. A PTT release still goes through.
                               if (!hardwareUp() && !(e.key == Key::Ptt && e.type == Type::Release)) {
                                   refuseNotReady(e.type == Type::Press);
                                   return;
                               }
                               if (e.key == Key::Ptt) {
                                   // Press and release only; a refused press never keys
                                   // the radio, a release always reaches it.
                                   if (e.type == Type::Press || e.type == Type::Release) {
                                       const bool down = e.type == Type::Press;
                                       const Verdict v = keyLock.ptt(down, lockContext());
                                       if (v == Verdict::Pass) {
                                           // The channel first: PTT goes out on the channel shown.
                                           sendChannel();
                                           radio::setPtt(down);
                                       } else {
                                           log::info("ui") << "PTT refused: keys locked";
                                           onLockVerdict(v);
                                       }
                                   }
                                   return;
                               }
                               const Verdict v = keyLock.key(e.key, e.type, lockContext());
                               if (v != Verdict::Pass) {
                                   // Repeats of a refused key stay quiet.
                                   if (e.type != Type::Repeat) {
                                       onLockVerdict(v);
                                   }
                                   return;
                               }
                               if (e.type == Type::Press) {
                                   audio::post(audio::Beep{audio::Sound::Key});
                               }
                               if ((view == View::TextInput || view == View::TextOptions) && e.key < Key::Side1) {
                                   textKey(e.key, e.type);
                                   return;
                               }
                               if (e.key == Key::Exit && e.type == Type::LongPress) {
                                   entryLength = 0;
                                   show(nextView());
                                   return;
                               }
                               if (e.key >= Key::Side1 && e.key <= Key::Side3) {
                                   if (channels != nullptr) {
                                       sideKey(e.key, e.type);
                                   }
                                   return;
                               }
                               if (view == View::Gps) {
                                   if (e.type == Type::Press && (e.key == Key::Exit || e.key == Key::Menu)) {
                                       show(View::Menu);
                                   }
                                   return;
                               }
                               if (view == View::Credits) {
                                   creditsKey(e.key, e.type);
                                   return;
                               }
                               if (channels != nullptr && (view == View::Standby || isList(view))) {
                                   channelKey(e.key, e.type);
                               }
                           },
                           [&](const Transmitting &t) {
                               transmitting = t.on;
                               // PTT transmits on the main side: a call on
                               // the other side is no longer shown.
                               if (t.on && heard.shown && heard.otherSide) {
                                   heard.shown = false;
                                   if (view == View::Standby) {
                                       redrawView();
                                   }
                               }
                               useLight(d);
                               if (view == View::Log) {
                                   drawHeader(d);
                               }
                               refreshLockMark();
                           },
                           [&](const Receiving &r) {
                               receiving = r.on;
                               heardOtherSide = r.on && r.otherSide;
                               useLight(d);
                               refreshLockMark();
                               // With dual watch, the side heard is marked on the
                               // home screen.
                               if (dualWatch && homeShown() && !noticeShown) {
                                   redrawView();
                               }
                           },
                           [&](const DmrCall &c) {
                               if (c.active) {
                                   heard.shown = true;
                                   heard.active = true;
                                   heard.otherSide = c.otherSide;
                                   heard.group = c.group;
                                   heard.source = c.source;
                                   heard.destination = c.destination;
                                   heard.started = os::nowMs();
                                   nameCall(heard, codeplug);
                                   lastLightUse = os::nowMs();
                               } else if (heard.active) {
                                   heard.active = false;
                                   heard.ended = os::nowMs();
                                   copyName(lastCaller, heard.caller);
                                   lastCallerId = heard.source;
                                   lastCallAt = heard.ended;
                               }
                               if (view == View::Standby && !noticeShown) {
                                   redrawView();
                               }
                           },
                           [&](const Roaming &r) {
                               roam.searching = r.searching;
                               roam.lost = r.lost;
                               roam.site = r.site;
                               roam.receiveHz = r.receiveHz;
                               roam.colourCode = r.colourCode;
                               roam.name[0] = '\0';
                               std::array<char, CodeplugSource::SiteNameBytes + 1> name{};
                               if (r.site >= 0 && codeplug != nullptr &&
                                   codeplug->roamingSiteName(roamingZone, static_cast<std::size_t>(r.site), name)) {
                                   copyName(roam.name, name.data());
                               }
                               if (view == View::Standby && !heard.shown && !noticeShown) {
                                   redrawView();
                               }
                               // The Roaming group's status value.
                               if (view == View::Menu && !menuNav.choosing() && menuNav.group() == menu::Group::Roaming &&
                                   !noticeShown) {
                                   drawMenu();
                               }
                           },
                           [&](const Notice &n) {
                               if (view != View::Start) {
                                   notice(n.text);
                               }
                           },
                           [&](const ShowStandby &) {
                               if (channels != nullptr) {
                                   show(View::Standby);
                               }
                           },
                           [&](const SetKeyLock &s) {
                               keyLock.setLocked(s.locked);
                               refreshLockMark();
                               logLockSettings();
                               notice(s.locked ? "Keys locked" : "Keys unlocked");
                           },
                           [&](const BatterySave &b) {
                               setBatterySave(b.mode);
                               keepSettings();
                           },
                           [&](const SetAutoRoaming &r) {
                               autoRoaming = r.on;
                               toRadio(radio::RoamAutomatic{autoRoaming});
                               keepSettings();
                           },
                           [&](const MicrophoneGain &g) {
                               auto set = [](std::int8_t db, std::optional<std::uint8_t> &kept) {
                                   if (db == MicrophoneGain::Unchanged) {
                                       return false;
                                   }
                                   kept = db == MicrophoneGain::FromCodeplug ? std::nullopt
                                                                             : std::optional(static_cast<std::uint8_t>(db));
                                   return true;
                               };
                               const bool dmr = set(g.dmrDb, dmrMicGainDb);
                               if (set(g.fmDb, fmMicGainDb) || dmr) {
                                   postMicrophoneGain();
                                   keepPreferences();
                               }
                               logMicrophoneGain();
                           },
                           [&](const SetDualWatch &w) {
                               if (channels != nullptr) {
                                   setDualWatch(w.on);
                               }
                           },
                           [&](const SwapSides &) {
                               if (channels != nullptr) {
                                   swapByKey();
                               }
                           },
                           [&](const WatchRefused &r) {
                               otherSideRefused = r.on;
                               if (dualWatch && homeShown() && !noticeShown) {
                                   redrawView();
                               }
                           },
                           [&](const KeyLockSettings &s) {
                               keyLock.setSettings(s.settings);
                               refreshLockMark();
                               logLockSettings();
                           },
                           [&](const KeyLockReport &) { logLockSettings(); },
                           [&](const SelectChannel &s) {
                               // Debug feature.
                               if (channels == nullptr) {
                                   return;
                               }
                               bool ok = !channels->vfoMode() || channels->memoryMode();
                               if (ok && s.zone != SelectChannel::KeepZone) {
                                   ok = channels->selectZone(s.zone);
                               }
                               if (ok && s.position > 0) {
                                   ok = s.position <= channels->zoneSize() &&
                                       channels->step(static_cast<int>(s.position) - static_cast<int>(channels->position()));
                               }
                               if (s.zone != SelectChannel::KeepZone || s.position > 0) {
                                   heard.shown = false;
                                   show(View::Standby);
                                   useChannel();
                               }
                               logPlace(ok);
                           },
                           [&](const SettingsReport &) {
                               if (settingsStore != nullptr) {
                                   settingsStore->report();
                               }
                               if (codeplug == nullptr) {
                                   return;
                               }
                               // As the codeplug holds them now.
                               if (const auto s = codeplug->settings()) {
                                   log::info("ui") << "codeplug: squelch " << s->squelchA << '/' << s->squelchB << ", zone "
                                                   << s->zoneA << '/' << s->zoneB << ", light " << s->backlightLevel << ' '
                                                   << menu::valueText(menu::Item::BacklightTime, s->backlightS).view() << ", battery save "
                                                   << s->batterySave << ", auto lock " << s->keyLock.autoLockMs / 1000
                                                   << " s, GPS " << (s->gps ? "on" : "off") << " systems "
                                                   << s->gpsSystems << ", " << menu::valueText(menu::Item::TimeZone, s->timeZoneMinutes).view()
                                                   << ", auto roaming " << (s->roaming.automatic ? "on" : "off")
                                                   << ", roaming zone " << s->roaming.zone;
                               }
                               if (const auto p = codeplug->preferences()) {
                                   const services::HomeLayout &h = p->home;
                                   log::info("ui") << "preferences record: home screen " << static_cast<int>(h.top) << ' '
                                                   << (h.clock ? 1 : 0) << ' ' << static_cast<int>(h.big) << ' '
                                                   << static_cast<int>(h.middle) << ' ' << static_cast<int>(h.beside) << ' '
                                                   << static_cast<int>(h.bottom) << ", menu help "
                                                   << (p->menuHelp ? "on" : "off") << ", up/down "
                                                   << static_cast<int>(p->upDown) << ", speaker amplifier "
                                                   << (p->keepAmplifier ? "stays on" : "auto") << ", volume range "
                                                   << (p->allRoundVolume ? "all-round" : "by the codeplug") << ", mic gain DMR "
                                                   << keptGainText(p->dmrMicGainDb).view() << ", FM "
                                                   << keptGainText(p->fmMicGainDb).view();
                               } else {
                                   log::info("ui") << "no preferences record";
                               }
                           },
                           [&](const EncoderClicks &c) {
                               // Refused clicks are dropped.
                               static std::int32_t lastClicks = 0;
                               const std::int32_t moved = c.clicks - lastClicks;
                               lastClicks = c.clicks;
                               useLight(d);
                               if (pcWrite != services::PcWrite::None) {
                                   return;
                               }
                               if (!hardwareUp()) {
                                   refuseNotReady(true);
                                   return;
                               }
                               const Verdict v = keyLock.knob(lockContext());
                               if (v != Verdict::Pass) {
                                   onLockVerdict(v);
                                   return;
                               }
                               if constexpr (HasKeyTest) {
                                   keyTest.setClicks(c.clicks);
                               }
                               refreshValues();
                               if (view == View::TextInput && moved != 0) {
                                   if (textEditor.move(moved) == TextEditor::Result::Changed) {
                                       drawTextScreen();
                                   }
                               } else if (view == View::Credits && moved != 0) {
                                   if (credits.move(moved)) {
                                       drawTextScreen();
                                   }
                               } else if (view == View::TextOptions && moved != 0) {
                                   moveTextOption(moved);
                               } else if (channels != nullptr && moved != 0) {
                                   if (view == View::Menu) {
                                       menuStep(menuNav.turn(moved));
                                   } else if (isList(view)) {
                                       zonePicker.move(moved);
                                       pacer.want(UiPacer::List, os::nowMs());
                                   } else if (view == View::Standby) {
                                       stepChannel(moved);
                                   }
                               }
                           },
                           [&](const EncoderRaw &r) {
                               if constexpr (HasKeyTest) {
                                   keyTest.setRaw(r.raw);
                               }
                               refreshValues();
                           },
                           [&](const Volume &v) {
                               if constexpr (HasKeyTest) {
                                   keyTest.setVolume(v.permille);
                               }
                               refreshValues();
                               audio::post(audio::VolumeKnob{v.permille});
                               const int step = services::volumeStep(v.permille);
                               const bool changed = step != volumeLevel;
                               if (changed && volumeLevel >= 0) {
                                   useLight(d);
                               }
                               volumeLevel = step;
                               if (changed && view == View::Standby) {
                                   // Only what changes: the notice's number and
                                   // bar once it is up; over a whole screen
                                   // still to draw, once that is drawn.
                                   if (!wholePending()) {
                                       drawVolumeNotice(d, step, !(noticeShown && volumeNoticeUp));
                                   }
                                   noticeShown = true;
                                   volumeNoticeUp = true;
                                   noticeUntil = os::nowMs() + NoticeMs;
                               }
                           },
                           [&](const Battery &b) {
                               // The icon only when its fill or colour changes.
                               const BatteryState before = batteryState;
                               batteryState = {b.millivolts, b.level, b.low};
                               const bool iconChanged = b.level != before.level || b.low != before.low ||
                                   (b.millivolts > 0) != (before.millivolts > 0);
                               if (iconChanged && view != View::Start && view != View::TestPattern &&
                                   view != View::Updating && view != View::Message) {
                                   drawBattery(d);
                               }
                           },
                           [&](const Gps &g) {
                               const bool tagChanged = g.on != gpsState.on || g.receiving != gpsState.receiving ||
                                   g.fix.valid != gpsState.fix.valid || g.asleep != gpsState.asleep;
                               gpsState = {g.on, g.receiving, g.fix, g.asleep};
                               if (view == View::Gps) {
                                   if (tagChanged) {
                                       standby.drawStatus(d, standbyState());
                                       drawBattery(d);
                                   }
                                   if (!noticeShown) {
                                       drawGpsScreen(d, gpsState, false);
                                   }
                               } else if (tagChanged) {
                                   refreshLockMark();
                                   // The GPS group's status value.
                                   if (view == View::Menu && !menuNav.choosing() && menuNav.group() == menu::Group::Gps &&
                                       !noticeShown) {
                                       drawMenu();
                                   }
                               }
                           },
                           [&](const PcWriting &w) {
                               pcWrite = w.what;
                               if (view == View::Updating) {
                                   redrawView();
                               }
                           },
                           [&](const SwitchingOff &) { showSwitchingOff(); },
                       },
                m);
        }
        if (keyLock.update(lockContext())) {
            audio::post(audio::Beep{audio::Sound::Locked});
            log::info("ui") << "keys locked (auto lock)";
            refreshLockMark();
            notice("Keys locked");
        }
        if (noticeShown && static_cast<std::int32_t>(os::nowMs() - noticeUntil) >= 0) {
            noticeShown = false;
            volumeNoticeUp = false;
            redrawView();
        }
        // The start screen stays until the radio is ready, and at least its
        // own time.
        const bool startShown = static_cast<std::int32_t>(os::nowMs() - startUntil) >= 0;
        if (view == View::Start && startShown && !radio::ready() && !startingShown) {
            startingShown = true;
            drawStarting(d);
        }
        if (view == View::Start && startShown && radio::ready()) {
            show(channels != nullptr ? View::Standby : HasKeyTest ? View::KeyTest
                                                                  : View::Log);
            setBatterySave(batterySave);
            gps::post(gps::Systems{gpsSystems});
            if (gpsAtStart) {
                gps::post(gps::Power{true});
            }
            useChannel();
        }
        followUpdate();
        if (pacer.channelDue(os::nowMs(), !got)) {
            sendChannel();
        }
        if (pacer.drawingDue(os::nowMs(), !got)) {
            drawPending();
        }
        // The backlight goes off after its time, never during a signal or
        // a transmission.
        if (backlightLit && backlightS != 0 && !transmitting && !receiving && view != View::Message &&
            os::nowMs() - lastLightUse >= static_cast<os::Ticks>(backlightS) * 1000) {
            backlightLit = false;
            d.setBacklight(0);
            services::power::release(services::power::AwakeReason::Display);
        }
        // The GPS screen wants a position every second while open.
        if ((view == View::Gps) != gpsScreenNeed) {
            gpsScreenNeed = view == View::Gps;
            gps::post(gps::Need{services::GpsSchedule::Client::Screen, gpsScreenNeed ? 1000u : 0u});
        }
        // The home screen's rows that change by themselves: only those whose
        // values changed are drawn again.
        if (homeShown() && !noticeShown && !wholePending() && os::nowMs() - lastHomeCheck >= HomeCheckMs) {
            lastHomeCheck = os::nowMs();
            standby.refresh(d, *channels, standbyState());
        }
        // The call screen: its time each second, back to standby a moment
        // after the call.
        if (view == View::Standby && heard.shown && !noticeShown) {
            const os::Ticks second = os::nowMs() / 1000;
            if (!heard.active && os::nowMs() - heard.ended >= CallHoldMs) {
                heard.shown = false;
                redrawView();
            } else if (heard.active && second != lastSecond && !wholePending()) {
                lastSecond = second;
                standby.drawCallTime(d, callInfo());
            }
        }
        if (view == View::Updating && !noticeShown && !wholePending()) {
            const os::Ticks step = os::nowMs() / UpdatingStepMs;
            if (step != lastUpdatingStep) {
                lastUpdatingStep = step;
                drawUpdating(d, pcWrite, step, false);
            }
        }
        if (view == View::TextInput && !noticeShown && textEditor.tick(os::nowMs()) == TextEditor::Result::Changed) {
            drawTextScreen();
        }
        if (view == View::RoamStatus && !noticeShown) {
            const os::Ticks second = os::nowMs() / 1000;
            if (second != lastSecond) {
                lastSecond = second;
                fillRoamStatus(zonePicker);
                pacer.want(UiPacer::List, os::nowMs());
            }
        }
        if (view == View::Log && !wholePending()) {
            const os::Ticks second = os::nowMs() / 1000;
            if (second != lastSecond) {
                lastSecond = second;
                drawHeader(d);
            }
            if (!noticeShown && logView.dirty()) {
                pacer.want(UiPacer::Log, os::nowMs());
            }
        }
    }
}

} // namespace

void start(Display &d, CodeplugSource *c, const board::Input *i, board::SettingsStore *k)
{
    display = &d;
    codeplug = c;
    input = i;
    settingsStore = k;
    log::setTap(onLogLine);
    uiTask.start("ui", 4, uiMain, nullptr);
}

bool post(const Message &message)
{
    if (display == nullptr) {
        return false;
    }
    return inbox.send(message);
}

bool postWaiting(const Message &message)
{
    constexpr os::Ticks WaitStepMs = 50;
    while (display != nullptr && !os::stopRequested()) {
        if (inbox.send(message, WaitStepMs)) {
            return true;
        }
    }
    return false;
}

} // namespace dmm::app::ui
