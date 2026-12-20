# Setting up roaming

With roaming, one DMR channel per talkgroup covers a whole repeater
network: the channel keeps its talkgroup and slot, and the radio puts it
on whichever repeater of the network answers best. This page shows how to
set it up in the codeplug and how to use it.

Roaming works on DMR channels only. FM channels always use their own
frequency.

## What the codeplug needs

All of it goes into the codeplug with a codeplug tool, such as QDMR or
the AnyTone CPS, and is written to the radio as usual (see
`docs/hw-tests/programming.md`). The names below are QDMR's YAML keys;
the CPS has the same items under Roaming Channel, Roaming Zone, the
digital channels and the optional settings.

### 1. One roaming channel per frequency pair

In a network where repeaters far apart share frequencies, a roaming
channel stands for a frequency pair, not for one repeater: the radio
works with whichever repeater on that pair it reaches.

| Item | What to enter |
| --- | --- |
| Receive frequency | The pair's repeater output |
| Transmit frequency | The pair's repeater input |
| Colour code | The colour code used on the pair; tools that leave it out use the channel's |
| Name | Short, such as the pair's channel name; the working screen shows it for the pair in use |

Its time slot is not used: the slot comes from the channel, so the same
pair serves channels on either slot.

The radio cannot tell apart two repeaters on the same pair and colour
code; in places where both are in reach it hears them as one.

### 2. A roaming zone with all the pairs

A roaming zone lists the frequency pairs the radio may move between, up
to 64. Put in every pair the network's repeaters use, so that whichever
repeater is in reach can be found. The roaming zone's name shows in the
menu. A codeplug can hold several roaming zones, for example one per
band; the radio uses one at a time.

**Order matters:** in each roaming zone, put the pairs you use most at
the top of the roaming zone's list. The radio tries and listens to them
first until it has heard which repeaters are strong where it is. Each
roaming zone can order the same pairs its own way.

Choose the roaming zone used at start as the default roaming zone in
the general settings (QDMR: `settings.anytone.roamingSettings.defaultZone`).

### 3. One digital channel per talkgroup, with roaming on

For each talkgroup, a digital channel as usual: its contact (the
talkgroup), time slot and colour code. Turn roaming on for it (QDMR:
`roaming` set to the default zone, which is QDMR's default for a digital
channel; in the CPS, the channel's roaming option left on).

Choosing the channel puts its own repeater in use: its frequencies and
colour code. Set them to one of the roaming zone's pairs, such as your
local repeater's, so that roaming knows that repeater; a channel whose
pair is not in the roaming zone works on its own frequencies until a
search or auto roaming moves it.

A talkgroup that you use on both time slots, for example one that some
repeaters carry on slot 1 and others on slot 2, needs two channels: the
same contact, one channel on slot 1 and one on slot 2. The slot always
comes from the channel, never from the repeater, so pick the channel
whose slot the repeater in use carries the talkgroup on.

A direct (simplex) channel, which receives and transmits on one
frequency, never roams, whatever its roaming setting: roaming moves
between repeaters. Other channels you never want to roam, such as a
duplex hotspot's, get roaming off. QDMR versions without the fix in
https://github.com/hmatuschek/qdmr/pull/1036 write every digital channel
with roaming on; after such a write, turn the channel's roaming option
off in the CPS.

### 4. A side key for searching

Set a side key's short or long press to Roaming (QDMR: one of
`settings.anytone.keySettings.funcKeyAShort` … `funcKeyCLong`, the side
keys PF1 to PF3, set to `Roaming`). Pressing it makes the radio look for
the best repeater now.

### 5. Auto roaming (optional)

With auto roaming on (QDMR: `settings.anytone.roamingSettings.autoRoam`),
the radio also listens to the other pairs between calls and moves by
itself to a better repeater it has heard. It never transmits to find one
by itself: it only listens. The codeplug's start, delay, period and range
check settings are not used.

With auto roaming off the radio does nothing on its own: it stays tuned
to the repeater in use, for example to keep hearing that repeater's
local calls (TG 9), and never listens elsewhere. PTT on a repeater that
does not answer, the roam key and Search now still search; with nothing
heard by listening, a search follows the roaming zone's order after the
repeaters earlier searches heard. Menu > Roaming > Automatic changes this
setting on the radio.

### Example

A network on three frequency pairs, each shared by several repeaters,
and two talkgroups, the second on both slots, in QDMR's YAML (the
frequencies, IDs and names are made up):

```yaml
roamingChannels:
  - id: rch1
    name: R1
    rxFrequency: 439.1000 MHz
    txFrequency: 431.5000 MHz
  - id: rch2
    name: R2
    rxFrequency: 439.1250 MHz
    txFrequency: 431.5250 MHz
  - id: rch3
    name: R3
    rxFrequency: 439.1500 MHz
    txFrequency: 431.5500 MHz
roamingZones:
  - id: roam1
    name: Network
    channels: [rch1, rch2, rch3]
channels:
  - dmr:
      id: ch1
      name: Local TG
      rxFrequency: 439.1000 MHz
      txFrequency: 431.5000 MHz
      colorCode: 1
      timeSlot: TS2
      contact: cont1
      roaming: !<!default> ""
  - dmr:
      id: ch2
      name: Wide TG TS1
      rxFrequency: 439.1000 MHz
      txFrequency: 431.5000 MHz
      colorCode: 1
      timeSlot: TS1
      contact: cont2
      roaming: !<!default> ""
  - dmr:
      id: ch3
      name: Wide TG TS2
      rxFrequency: 439.1000 MHz
      txFrequency: 431.5000 MHz
      colorCode: 1
      timeSlot: TS2
      contact: cont2
      roaming: !<!default> ""
settings:
  anytone:
    keySettings:
      funcKeyCShort: Roaming
    roamingSettings:
      autoRoam: true
      defaultZone: roam1
```

## Using roaming

- **Changing talkgroup:** turn the knob or pick another channel. A
  channel of the same repeater (the same pair and colour code) keeps the
  repeater in use; its talkgroup and slot apply at once, without a
  search. A channel of another repeater, or one chosen after a channel
  that does not roam, starts on its own repeater; from there auto
  roaming, when on, moves as usual. Changing a channel's settings in the
  menu keeps the repeater in use.
- **The working screen** shows `DMR ROAMING`, and under the channel name
  the pair in use: its frequency, the slot, the colour code and the
  roaming channel's name. While the radio looks for a repeater, the line
  says `Searching...`; `No repeater` means the repeater in use faded out or
  did not answer a wake-up, and has not been heard since. A repeater that
  is merely quiet is no reason for a warning: many never send beacons.
- **Searching on the key:** press the side key set to Roaming. The radio
  tries the repeater in use, then the ones it heard lately, strongest
  first, then the rest of the list, waking quiet ones, and stops at the
  first with a good signal. `No repeater answered` means none answered.
- **PTT:** before a call the radio wakes the repeater in use. If it does
  not answer, or no repeater is in use yet, the radio searches and the
  call goes out through the repeater it found, as long as PTT is still
  held. This is the same with auto roaming off.
- **`No DMR`** at PTT or on the side key: the radio's DMR part is not
  working (for example after a failed start); no search runs and nothing
  is sent.
- **Listening** (auto roaming on): while the repeater in use is not
  clearly good, the radio briefly listens to the other pairs, without
  transmitting: during the
  repeater's own beacons or hang time while it is heard, and for a
  minute at a time: as soon as the repeater gets worse, then every 10
  minutes while it is good, and at least every 6 minutes while it is weak
  or not heard. It never leaves during a call or within 10 s of one.
- **Auto roaming** moves to a repeater heard clearly stronger (6 dB)
  while the one in use is good or weak, and to the strongest one heard
  when the one in use was not heard for 2 minutes, or not yet. Never during a call.
- **Menu > Roaming > Automatic** turns auto roaming on or off. **Roam
  zone** picks another of the codeplug's roaming zones; the pair in use
  stays in use when the new roaming zone has it. Both are written to the
  codeplug (`docs/settings-storage.md`). **Status** shows the state of
  the pair in use, whether that is the channel's own (`Own repeater`:
  `In use`, `Not used`, or `None` when the channel's pair is not in the
  roaming zone), then each pair heard by its roaming channel's name,
  with its level and how long ago, a pointer marking the one in use; on
  an FM channel it reads `DMR only`, on a direct channel `Direct`.
- On an FM or direct channel the key says `Not roaming`.

## Notes

- Repeaters that send beacons are found by listening; ones that do not
  are found from their traffic or by a search.
- Each search wakes quiet repeaters with a short transmission at the
  channel's power, so it uses a little battery and air time; a search
  over many pairs takes a few seconds.
- The repeater in use is shared by the roaming channels of one repeater;
  the radio starts again from the channel's own repeater after a restart.
