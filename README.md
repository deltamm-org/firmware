# DeltaMM

Open firmware for DMR and FM handheld radios, written from scratch in
C++20.

<img src="docs/images/standby.png" width="320" alt="DeltaMM home screen: channel name, frequency, power, voltage and tones">

The first target is the AnyTone D878UVII. The radio features sit apart
from the board support, so a new radio, or the desktop simulator, is a
new board folder rather than a fork.

DeltaMM is for licensed radio amateurs. It is not affiliated with or
endorsed by AnyTone or the makers of the chips it drives.

## Features

**FM radio.** Receive and transmit using the radio's own factory
calibration. Squelch levels, repeater offsets, four power levels, a
transmit timeout, and transmit limits from the radio's own band setting,
always inside the amateur bands. CTCSS and DCS tones both ways,
with the codeplug's squelch mode (implemented, not yet tested on the
radio).

**DMR radio.** Voice calls so far: receive and transmit through a
repeater, using the radio's own calibration. Calls on the channel's
talkgroup, its receive group list or to the radio itself are heard,
others stay muted; through a repeater only the channel's slot. A heard call fills the screen with the
caller's callsign and name from the codeplug's contacts and user
directory. PTT wakes an idle repeater and calls the channel's contact.
Direct (simplex) calls, voice enhancement and the shaped amplifier
keying at High and Turbo are implemented, not yet tested on the radio.

**Roaming.** A DMR repeater channel with roaming on works through a
repeater of the codeplug's roaming zone, so one channel per talkgroup
covers a whole network. With auto roaming on, between calls the radio
learns the repeaters' beacons, visits the others briefly to keep their
levels, and moves to a clearly better repeater by itself.
Searches, on a side key set to roaming or when PTT finds no repeater,
try the most likely repeaters first. The codeplug's repeater range check
is followed. Menu > Roaming sets auto roaming and the roaming zone, and
its Status shows what the radio hears. How to
set roaming up and use it is in `docs/roaming-setup.md`, the design in
`docs/design/roaming.md`; moving between two real repeaters is still to
be tested.

**Channels.** Channels, zones and the VFO come from the codeplug already
on the radio. Pick zones from a list, step channels with the knob, or type
a frequency on the keypad.

**Dual watch.** With dual watch on (the codeplug's setting, or Menu >
Channel > Dual watch), the one receiver listens to the other side as well
as the main side, in turn: about 80 ms on each, longer on a side with a
signal that may be for the radio. It stays on a side while its speaker is
open or a DMR call for the radio goes on, and for 2.2 s after; a new
carrier keeps it there for a while, and DMR traffic while its call is
read, for up to 0.72 s of voice; a DMR call for others, another colour
code, or a repeater sending only its idle fill sends it on, and a DMR
carrier that goes on is read again every 2.2 s. A conversation keeps the
receiver between its overs, and the other side goes unheard meanwhile: on
DMR, after a call for the radio or its own transmission, while the
repeater's hang time lasts; on FM, while the repeater's tail lasts after
an over or the radio's own transmission (up to 10 s), and 2.2 s after. A
second channel that receives as the main side does (on DMR the same
repeater, colour code and slot) is heard alongside, with no switching.
While dual watch switches, a side with its squelch off opens on a carrier,
as at the lowest level. PTT always transmits on the main side, and a
channel change there waits while the other side is heard, unless PTT comes
first. With battery save, each cycle looks at both sides, then sleeps.
Roaming works for the main side's channel, or for the other side's when
only that one roams: it listens and moves while the receiver is on that
side, and with both roaming the other side listens through the main side's
repeater in use. A search for the other side wakes its repeaters as that
side's channel transmits; the main side's transmission stays as it is.
While the other side's channel is not received, roaming for it waits. A
search breaks off after every two checks of other repeaters, or after one
that heard a carrier, for a look at the side roaming does not work for. The
home screen shows the main side's letter on the top line, and the other
side in the bottom row in place of what the layout puts there; the letter
of the side heard lights green, the main side's red while transmitting,
and the top line says RX ONLY for a receive-only main channel, or, when
the middle row does not show it, where a roaming one works through. On the
home screen P2 held or a side key set to the main channel switch, or Menu
> Channel > Main side, makes the other side the main one. While the
receiver is on one side, a call that starts on the other is heard only
once the receiver comes there, as with one channel and battery save.

**Interface.** A home screen in rows that the menu sets (talkgroup or
zone, the time, the channel or contact large, frequency or a signal
meter, power with the voltage or volume, and details, the last caller or
the GPS position), and a short grouped settings menu. Settings changed on
the radio are kept in the codeplug (`docs/settings-storage.md`). Key lock
covers the keypad, side keys and knob, with auto lock and forced lock.

**Audio.** The volume knob goes from very quiet to loud, the same on FM
and DMR, or follows the codeplug's maximum volume. Microphone gain in dB
for FM and for DMR, or the codeplug's levels. The speaker amplifier can
stay on between sounds, so an earpiece does not pop. A faint hiss, and the
buzz of DMR signals, are then heard between calls too, and battery save
and dual watch are audible: the sound comes and goes as the receiver
sleeps, and its level changes from side to side. For a steady sound, turn
both off.

**Text input.** Text written on the keypad as on classic mobile phones,
with predictive text in English and, when chosen at build time, Finnish:
one press per letter, the likeliest word first, likely longer words
offered, and suggestions for many words the dictionary lacks. Until a
feature needs text, Menu > Tools > Text input tries it out
(`docs/predictive-text.md`).

**Battery.** Battery save cycles the receiver while the radio is idle,
whether its screen is lit or not, on FM and DMR channels, with the
codeplug's setting: it looks for a signal about every 360 ms (180 ms with
Fast wake) and sleeps in between, so the start of a call may be missed: up
to about half a second on FM, more on a channel that opens on a tone, and
up to about a second on DMR, which also waits for the slot timing. The
backlight goes off after its light time. A battery monitor, and auto
power-off after a time without use (set from the console for now).

**GPS.** The built-in receiver, on or off with the codeplug's setting or
from the menu, using the satellite systems the codeplug or the menu
chooses (GPS, BeiDou, GLONASS). A GPS screen with position, altitude,
satellites, speed and UTC time, and a GPS mark in the status bar. With
battery save on, the receiver sleeps between fixes and wakes in time for
the next one the clock or the GPS screen needs; the mark is amber while
it sleeps.

**Clock.** The radio's real-time clock keeps UTC while the radio is off; a
GPS fix corrects it. The home screen shows the local time from the
codeplug's time zone.

**Programming.** Codeplug tools that speak the radio's own programming
protocol read and write the codeplug over USB, tested with QDMR, and
update the contact list, up to 500,000 DMR users.

**Platform.** Beeps and backlight. A USB log with a debug console, and
crash details kept across restarts.

**Tools.** `dmm-radio` backs up the radio, prepares the update files and
flashes them.

## Roadmap

1. Scan
2. Calibration tool
3. APRS, Bluetooth, recording, DTMF and selective calling
4. Complete DMR: talkgroups and contacts picked on the radio, private
   call set-up and replies, call log, talker alias, radio check and the
   other DMR functions, SMS and data

## Getting started

### 1. Build

Host build: unit tests, simulators and `dmm-radio`. It needs Qt 6.8 with
Qt Quick and Qt Serial Port; without Qt, the core libraries and their
tests build.

```sh
cmake --preset host -DCMAKE_PREFIX_PATH=/path/to/Qt/6.8.x/gcc_64
cmake --build --preset host
ctest --preset host
build/host/boards/sim_qt/simqt     # the simulator
```

Firmware, with the Arm GNU Toolchain 14.2 or newer on `PATH` or in
`ARM_GNU_TOOLCHAIN`:

```sh
cmake --preset fw-d878uv2-release -DDMM_STOCK_FIRMWARE=/path/to/firmware.CDD
cmake --build --preset fw-d878uv2-release
```

If a configure failed, for example before the toolchain was found,
configure again from scratch with `--fresh` (or delete the build folder):
a failed first configure can leave the build without optimisation, and
such firmware does not start.

Predictive text uses the word lists in `third_party/words` (ODC-By
1.0). `-DDMM_DICTIONARIES=en` (the default), `fi`, `en,fi` or an empty
value chooses which languages get a dictionary; the others are written
without prediction. `docs/predictive-text.md` has the details.

The D878UVII's DMR baseband chip, the SCT3258, needs a 2 KB boot program
made for that chip, loaded into it at every power-on. The build takes it
from your own copy of the radio's factory firmware update file
(`DMM_STOCK_FIRMWARE`) and checks its hash. Everything that uses the
SCT3258, FM audio included, is built when this option is given.

### 2. Back up the radio

Save the radio's per-unit data (calibration and radio information) while
the factory firmware is still on it:

```sh
dmm-radio backup          # 2-5 minutes, includes the whole system area
dmm-radio backup --quick  # calibration and radio information only
dmm-radio list
```

Backups go to your user data folder, outside this repository. A backup is
marked verified once every check passes.

### 3. Flash

DeltaMM is sent through the radio's own update mode (power on holding
PTT and PF3, the top key) as three update files. They are made from the
DeltaMM image and your factory `.spi` and `.CDI` files, once a verified
backup exists:

```sh
cmake --preset fw-d878uv2-release -DDMM_STOCK_FIRMWARE=/path/to/firmware.CDD \
    -DDMM_RADIO_TOOL=/path/to/dmm-radio
cmake --build --preset fw-d878uv2-release --target update-files
```

Start `dmm-radio flash` with the radio switched on normally: it reads
which radio it is and checks that this radio has a verified backup. Then
switch the radio off and on in update mode (red LED blinking) while the
tool waits, up to ten minutes with `--wait 600`:

```sh
dmm-radio flash --wait 600 build/fw-d878uv2-release/boards/anytone_d878uv2/package/DeltaMM_<version>.CDD
```

On a radio already in update mode, name it with `--radio <id>` (the
backup folder's name). The radio starts the new firmware when the
transfer ends.
`docs/update-mode.md` describes update mode.

The radio's boot loader stays as it is, so the factory firmware can be
flashed back the same way at any time, `dmm-radio flash --wait 600
<factory .CDD>` included. Each release has a hardware checklist in
`docs/hw-tests/`.

## Using the radio

| Key | Standby screen |
| --- | --- |
| Channel knob | Next or previous channel, or VFO step |
| Up, Down | Next or previous zone; as set in Settings > Home screen > Up/Down |
| `0`-`9` | Type a frequency |
| `#` | Switch between VFO and memory |
| P1 | Zone list |
| P2 | Channel settings (squelch, power); hold: swap the main side, A or B |
| Menu | The menu |
| Hold `*` | Lock keys; Menu then `*` unlocks |
| Hold Exit | Back to standby; in the log, the key test in debug builds |

The menu lists what is used while operating first: Channel (squelch,
squelch type, power, dual watch, main side), Roaming (on or off, status, roaming zone), GPS
(on or off, status, satellite systems) and Display (brightness, light
time, help text). Settings holds the setup in groups: Audio (volume
range, speaker amplifier, DMR and FM microphone gain), Home screen (a
preset, or what each row shows, and what Up and Down do), Keys (what
the lock covers, auto lock), Battery (battery save) and Clock (time
zone).
Tools opens the log, the text input and the credits and shows the
version; debug builds also have the key test there (built in any build with `-DDMM_KEY_TEST=ON`). The panel
under the list says what the chosen row does (Display > Help text Off
hides it). Menu opens a group or a row's value screen, and a digit from
1 to 9 opens the row at that place.
On a value screen the squelch, squelch type, brightness and time zone
take effect as soon as they are chosen; Menu keeps the value, Exit puts
back the one in use before. Exit goes back one level, onto the row it
came from. A value changed in the menu is kept across restarts
(`docs/settings-storage.md`).
Choosing GPS > Status opens the GPS screen, and Exit or Menu goes back to
the list. The console's `gps raw on`
logs every sentence the receiver sends; `gps query`, `gps restart` and
`gps send` talk to the receiver itself; `gps need <s>` asks for a
position every so many seconds (0: none). `time` logs the clock, and
`time set YYYY-MM-DD HH:MM:SS` sets it (UTC).

The GPS mark in the status bar, shown while the GPS is on:

| Colour | Receiver |
| --- | --- |
| Green | has a fix |
| Grey | is searching for satellites |
| Amber | sleeps between fixes (battery save on) |
| Red | sends no data |

### Writing text

Press each letter's key once, without minding which letter comes out: the
word settles as it grows. For "antenna" press 2 6 8 3 6 6 2, then 0 for a
space.

| Key | Does |
| --- | --- |
| 2-9 | A letter; held, the digit |
| 0 | A space, which also ends the word |
| 1 | Punctuation; inside a word an apostrophe, as in "don't" |
| * | Another word for the same keys; after the last one, spell the word with repeated presses and press Menu to keep it |
| * after a word, or held | The symbols: move with the knob, Up and Down or 2, 4, 6 and 8, and take one with Menu. * and # there write themselves |
| # | Abc, abc or ABC; twice quickly, prediction on or off; held, numbers and back |
| Down | Takes the longer word when its end shows dimmed, else moves the cursor |
| Up, knob | Move the cursor |
| Exit | Deletes a letter; held, goes on, soon by whole words; on an empty text, leaves |
| P1 | Options: prediction, language, clear the text |
| Menu | Accepts the text |

With prediction off, or in a language without a dictionary, press a key
several times to step through its letters: 2 twice for "b".
`docs/predictive-text.md` tells more.

## Programming the codeplug

The radio codeplug can be updated using the original CPS software or compatible software.

While it is written, the screen says "Updating codeplug" over a moving bar
and stays lit, and the keys, PTT and the channel knob do nothing. Keep the
radio on until it restarts by itself.

The same software updates the contact list, the directory of DMR users
that callsigns and names are looked up in; the screen then says "Updating
contacts". A list of 320,000 users takes about 5 minutes. The radio takes
the list into use only when all of it has arrived, and then restarts. A
transfer cut short leaves the old list in place, and within about 10
seconds the radio goes on as before. Switched off in the last moment
before the restart, it can be left with a mix of both lists, until the
list is written again.

## Log and console

A radio running DeltaMM shows up as two USB serial ports, "DeltaMM data"
and "DeltaMM log". Open the log port with any terminal program at any
speed; lines written before the port was opened arrive first. Type `help`
for the console commands.

## Project layout

| Folder | Contents |
| --- | --- |
| `lib/` | Containers and utilities, heap-free and OS-free |
| `os/` | Task, queue and mutex API: FreeRTOS on radios, Qt threads on the PC |
| `hal/` | CPU core and MCU support, one folder per MCU family |
| `drivers/` | Chip drivers |
| `services/` | Radio, storage, log, power and the interfaces the app uses |
| `app/` | User interface and features |
| `boards/` | One folder per radio, plus the simulators |
| `tools/` | PC tools, `dmm-radio` among them |
| `tests/` | Host unit tests |
| `docs/hw-tests/` | One hardware checklist per release |
| `docs/update-mode.md` | Flashing through the boot loader |

`ARCHITECTURE.md` describes how the parts fit together, `AGENTS.md`
lists the coding and commit rules, and `CREDITS.md` thanks the people who
helped.

## Disclaimer

DeltaMM comes without any warranty. Installing it voids the radio's type
approval for anything but amateur use; you are responsible for
transmitting only where and how your licence allows. AnyTone and the chip
names used here are trademarks of their owners.

## Licence

MIT, see `LICENSE.md`. The Spleen font in `third_party/spleen/`, the
glyph tables made from it in `services/src/fonts/` and the 5x8 font's
Latin-1 glyphs in `tools/fontgen/` are BSD-2-Clause. The word lists in
`third_party/words/`, and the dictionaries built from them into a
firmware image, are ODC-By 1.0. Menu > Tools > Credits names these
on the radio. The repository follows the REUSE specification.
