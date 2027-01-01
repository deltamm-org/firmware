# DMR roaming: design

How a roaming channel chooses and keeps a repeater: listen first, wake a
repeater only when the user is about to talk, and move only on clear
evidence. The design is kept small on purpose. It is based on real world
measurements and simulation; the simulation used real repeater
information from BrandMeister, with invented towns and dense networks
added, so that it does not fit one place.

The codeplug stays in the D878UVII format, so codeplug tools such as
QDMR keep writing it. Everything learned on the air lives in the radio.

## 1. What the standards say

### DMR conventional (Tier II)

ETSI TS 102 361-2 (voice and generic services) leaves roaming out of scope
in so many words. There is no standard way for a radio to roam between
conventional repeaters. A repeater sends no site identity, no neighbour
list and no quality parameters; what a radio can learn from it on the air
is its frequency, colour code, slot timing and signal level.

The `CT_CSBK_Beacon` of TS 102 361-2 (clause 6.2.2.3.1) is not a roaming
beacon: it carries slot timing between radios in TDMA direct mode.

### DMR trunking (Tier III), ETSI TS 102 361-4

Tier III has the only DMR rules for finding a site. The radio searches for
a control channel (TSCC) that runs all the time.

- **Acquisition** (6.3.2) is two steps. *Verification*: the channel
  carries this network's system code. *Confirmation*: its signal quality
  is above a threshold. The radio holds two thresholds (6.3.2.3): a higher
  one to acquire a channel while hunting, a lower one to stay on it once
  confirmed.
- **Leaving** (6.3.3.1): signal quality below the staying threshold, no
  decodable control PDU for `T_Nosig` (1 s to 15 s), a different system
  code `NSYSerr` (1 to 3) times in a row, or being moved by the network.
- **Hunting** (Annex D, informative) runs in stages, most likely first:
  1. *Resume*: back to the control channel last confirmed.
  2. *Commanded / single channel*: the channel the network named, or the
     one last confirmed on this network, kept in non-volatile storage
     across power-off.
  3. *Short hunt*: a stored list of likely channels, room for 64, at least
     `Nmax_Ch` = 50. One example strategy runs the list twice, the first
     pass taking only a channel above a higher level (`L_Short`), the
     second anything usable. Another samples the whole list and takes the
     best. A channel may appear several times to favour it.
  4. *Comprehensive hunt*: every channel the network may use. Can be
     switched off in personalization.

  The order within a stage is left open, but should not always start at
  the same place: start at a random position, or go in random order.
- **Network help** (6.7.1): the control channel announces adjacent sites
  (channel and system code), which the radio may use to put likely
  channels first in its hunt. *Vote Now* invites idle radios to leave
  briefly and sample a named neighbour; the network holds back call
  set-up for `VOTE_BLK` (2 to 10) TDMA frames meanwhile, because a radio
  away sampling misses its calls. Sites may carry priorities 1 to 7 (or
  0, none); how a radio weighs priority against signal is left to the
  maker.

### TETRA, ETSI EN 300 392-2

TETRA's mobile link entity (clause 18.3.4) has the most complete rules
for leaving a cell for a better one:

- **Surveillance** of the serving cell: its path loss parameter C1, in
  dB above the minimum level for access.
- **Monitoring** neighbours (from the neighbour list the cell
  broadcasts), or **scanning** them, which costs time on the serving
  cell. Monitoring may run all the time, or start only when the serving
  cell falls below a threshold and stop again above the threshold plus a
  hysteresis (18.3.4.5.1). A measurement older than 60 s is not used.
- **Ranking** of neighbours strictly by measured downlink quality.
- **States** (18.3.4.5.4 to 18.3.4.5.6):
  - *Improvable*: for 5 s the serving cell has been below
    `SLOW_RESELECT_THRESHOLD`, and a neighbour has been better by
    `SLOW_RESELECT_HYSTERESIS`. Change cell.
  - *Relinquishable*: for 5 s the serving cell has been below
    `FAST_RESELECT_THRESHOLD`, and a neighbour has been better by
    `FAST_RESELECT_HYSTERESIS`. Change cell, even to one with fewer
    services.
  - *Usable* neighbour: for 5 s above the fast threshold plus its
    hysteresis.
  - In each case no cell change in the last 15 s.
  - *Radio link failure*: C1 < 0, or the downlink cannot be decoded.
- The four parameters run 0 dB to 30 dB in 2 dB steps (18.5.4). The slow
  threshold sits above the fast one.

### LTE, 3GPP TS 36.304

- **Stored information cell selection** (5.2.3): the phone first tries
  the carriers and cells it stored before. Only if none of them is
  suitable does it search every band (initial cell selection). In both,
  the first suitable cell is taken. The search does not start from
  channel 0.
- **Measuring neighbours only when needed** (5.2.4.2): while the serving
  cell is above `S_IntraSearch`, the phone may skip neighbour
  measurements altogether.
- **Ranking** (5.2.4.6): a hysteresis `Qhyst` is added to the serving
  cell's measurement and a per-neighbour offset `Qoffset` to each
  neighbour's. A neighbour must rank higher for `Treselection` seconds,
  and the phone must have stayed at least 1 s on the serving cell, before
  it moves.

### Repeater beacons

A repeater set to send beacons keys its output for a few seconds at a
fixed interval while it is idle. It sends idle bursts on both slots,
with its colour code and slot timing, the same as when it hangs after a
call, and does not send a beacon while it is busy. A beacon is therefore
a short, periodic transmission that lets a radio measure a repeater
without transmitting. It names nothing but the colour code. Each
repeater is set up with its own beacon period, 10 s to 210 s, and length,
0.72 s to 16.32 s; 60 s and about 4.3 s are the usual setting.

## 2. Our situation

| | Tier III / TETRA / LTE | Conventional DMR repeaters |
|---|---|---|
| Serving site on the air | always (control channel) | only during calls, hang time, beacons |
| Neighbour list | broadcast by the network | none |
| Site identity | system code, cell ID | frequency and colour code |
| Measuring a neighbour | in gaps of the serving channel | leaves the serving channel: deaf to it meanwhile |
| Asking a site to answer | not needed | wake-up: a transmission per repeater |

What follows from this:

1. A quiet repeater looks the same as one out of reach. The repeater in
   use can be measured only when it transmits.
2. One receiver: every moment on another frequency is a moment the radio
   cannot hear its own repeater.
3. A wake-up keys a repeater for everyone and costs battery. Listening
   comes first; waking only when the user is about to talk.
4. Networks are sparse: most repeaters have no other repeater, or one or
   two, within reach. Some send beacons, many do not, and beacon periods
   and lengths vary. Nothing may depend on beacon timing.
5. The radio sits idle most of the time. Listening is done in bursts so
   that the battery saver still gets its time.

## 3. Design

### 3.1 Levels

The radio judges a repeater by the level it receives from it, against a
floor for each band that the board sets: -100 dBm on 2 m and on 70 cm.
The value was selected based on simulation and field testing. The floor
is a reference the thresholds count from, not the receiver's noise
floor.

The thresholds count from the floor:

| Name | Value | |
|---|---|---|
| Strong | floor + 24 dB | no listening, no moving at or above it |
| Weak | floor + 14 dB | below it: look for a better repeater |
| Usable | floor + 10 dB | a search that wakes repeaters stops here |

Strong and Weak each end only 3 dB back past their level, so that a level
wavering about either does not flip the state of the repeater in use. A
new level after one went old is judged afresh.

The level lags behind the signal (3.3), so Strong and Weak sit well above
where calls begin to cut: that the radio notices late must not mean that
it looks for another repeater too late. They leave room too for fading
while moving, and for the repeater hearing the radio worse than the radio
hears it, which the radio cannot measure. The values were selected based
on real world measurements and simulation. Weak says that there is little
room left, Usable that a repeater which answered is good enough to stop
waking others; so Usable is lower.

A strong signal does not help where the noise is strong as well. So the
repeater in use is weak also when its level is less than 20 dB above the
noise on its channel, until it is 23 dB above. The noise is read while
nothing is on the air: the lowest of the last three readings, 20 s apart,
so that another station there for a moment does not count. On a quiet
channel this changes nothing. It only makes the radio look for a better
repeater: repeaters are compared by level alone, as noise at the radio
is the same for all of them, or nearly.

These are fixed thresholds, as commercial DMR radios use: there the
installer sets them per system after a coverage test. A floor learned on
the air would measure the noise around the radio, but whether a
repeater hears the radio depends on the path to it and on the noise at
its site, which the radio cannot measure. The only test of that is a
wake-up: answered, the repeater heard the radio. So the thresholds only
steer listening and moving; a call always wakes the repeater first.

### 3.2 The repeater in use

| State | When |
|---|---|
| Strong | heard lately at or above Strong, or not since 3 dB below it |
| Good | heard lately, neither Strong nor Weak |
| Weak | heard lately below Weak or too close to the noise, or not since 3 dB above it; or heard lately but a wake-up went unanswered |
| Not heard | silent for 121 s; not heard yet; or none in use |

Until then a silent repeater keeps its state: it may be between two
beacons, or idle. By 121 s two beacons a minute apart are missed, and a
period of 2 minutes is not taken for silence. Longer ones are, between
every two beacons: none were found in use. One limit serves every
repeater; the beacon period is not learned.

Silence means out of reach only if the repeater sends beacons. The design
rests on this assumption: the repeaters of an area either all send
beacons, or none does. Where none does, there is little to hear, and so
little to move to. Where only some do, an idle repeater without beacons is
left 121 s after its last call for another that is heard; PTT still works,
as it wakes a repeater.

A channel the user chooses (the knob, Up/Down, the zone list, the start)
starts on its own repeater: the roaming zone's repeater with its
frequencies and colour code, or its own frequencies when the zone has
none such. Only a roaming channel that names the same repeater as the
roaming channel chosen before it keeps the repeater in use, as another
talkgroup there. A change to a channel's settings keeps it too, and so
does swapping dual watch's sides (3.11). From there the repeater changes
only by the rules below: listening and moves with auto roaming on, and
searches.

### 3.3 The heard list

Up to 8 repeaters heard lately, each with its level, how many readings
and when. A level is current for 135 s, not a whole number of minutes:
beacons a minute or two apart would put the oldest reading right on the
limit. So two readings of beacons two minutes apart fit within it, and
one missed beacon a minute apart does not make the level old.

A check or a search reads a repeater once: three level reads 60 ms
apart, fewer if its carrier ends first. Every level, of the repeater in
use or another, is a mean of reads in dBm: unlike a mean of their power,
it does not lean on how many reads there were, so a level of three reads
and one of a whole beacon compare. The repeater in use is read
the same way whether it sends a beacon or a call: a reading is the mean
of its DMR bursts over 5 s of a transmission, one after another while it
goes on, so a beacon gives one and a call one every 5 s. Its last burst
does not count when there are more: its level may be read after the
carrier has gone. A reading cut
short by the end of the transmission counts with 8 bursts or more, unless
the same transmission gave one before: a beacon of more than 5 s is one
reading too. A
check of another repeater during it only pauses it: once back, it goes
on within its 5 s, so a beacon stays one reading. Each burst also keeps
the level current; a carrier alone does neither, since it may be
another signal or noise.

The level is the mean of the last two readings, none older than 135 s.
So a repeater fading during a long call shows as weak within about 10 s,
while one faded reading moves the level only half of the way. It follows
beacons a minute apart within two of them; a third reading would take
another minute. An old level is replaced.

A wake-up the repeater in use did not answer marks it in the list until
it is heard again. A repeater marked so and never heard, with no level,
leaves the list once another repeater is in use.

### 3.4 Busy and idle

From the DMR heard on the repeater in use: **busy** while DMR came in the
last 2 s, or during a call of interest and for 10 s after its end (the
gap between overs; a call that ends without a terminator ends when it is
lost); **idle** while it has been on the air for 1.5 s with idle bursts
only (a beacon, or hang time long after a call). A call starts with idle
bursts too; its header follows well within 1.5 s.

A call of interest is one for this radio, or the radio's own
transmission: a reply may follow it. A call for others counts as idle
bursts: nothing for this radio plays during it or its replies, so
listening goes on, and a repeater carrying other talkgroups' calls back
to back is still checked. A call whose target is not known yet counts as
of interest.

### 3.5 Listening (no transmitting)

Only with auto roaming on; off, the radio never leaves the repeater in
use by itself.

A **check** tunes to another repeater's output for a moment: a carrier,
then slot timing, then a burst with its colour code, whose level is
read. An empty frequency costs about 0.1 s.

- **The repeater in use is Strong:** no listening.
- **A search** is passes for one minute, long enough to span a beacon
  period: check after check without going back in between, then 0.5 s on
  the repeater in use. One comes as soon as the repeater in use turns
  worse (Strong to Good, Good to Weak, and so on), when another may be
  needed; after a move to one that is not Strong, as the first repeater
  found need not be the best; and at the start. After it there is a gap:
  9 minutes while Good (a search every 10 minutes), else 1 minute,
  doubling up to 5, so that a repeater met after a long stretch without
  any is found within minutes; a search for one of the reasons above
  makes it 1 minute again. The gaps were selected based on real world
  measurements. A search
  that runs goes on over a move and over a turn for the better; Strong
  ends it. It neither starts nor goes on while the repeater in use is
  busy.
- **Good or Weak**, between searches: single checks, only while the
  repeater in use is idle (3.4), at most one every 400 ms; nothing for the
  radio comes on its own repeater then anyway. Repeaters that beacon at
  the same time as the one in use are heard this way; others are not, as
  beacon times differ from area to area, which is what the searches are
  for.
- **Order of a pass:** the repeaters heard lately, strongest first, then
  the rest of the zone in its order. Each frequency once a pass.

### 3.6 Moving by itself

Only with auto roaming on (the codeplug's setting, which Menu > Roaming >
Roaming and `roam auto on|off` change), and never while the repeater in
use is busy:

- Strong: never;
- Good: to one heard twice and 6 dB better;
- Weak: to one heard 6 dB better, once is enough;
- Not heard: to the strongest heard, whatever its level.

Moving back needs the same margin the other way, so the radio does not
swing between two repeaters.

### 3.7 Waking (on PTT or the roam key)

PTT wakes the repeater in use. If it does not answer, or the roam key or
Search now is pressed, the radio searches, with auto roaming on or off:

1. the repeater in use, two tries;
2. the repeaters heard lately, strongest first;
3. the rest of the zone in its order, one try each.

It stops at the first repeater at or above Usable; otherwise it takes the
strongest that answered. A repeater that answers is judged by its level
in the heard list, so a current reading from before (a beacon) counts
with the new one: one reading can be a few dB off. A repeater already on
the air needs no wake-up; one that shows a carrier but no timing yet
after a wake-up is slower to start: while its carrier lasts it is not
woken again, but gets as long as one already on the air, and the time of
the tries left. With a carrier but no timing on the air before any
wake-up, none is sent: a search passes the repeater by and does not mark
it. Calls and searches wake a repeater the same way. A repeater in use
that does not answer is marked: weak, until it is heard again or is not
heard.

### 3.8 The zone's order

A roaming zone's repeaters follow the roaming zone's own order. The user
puts the most used ones first: that order decides where a search and a
pass begin until the radio has heard which repeaters are strong. Each
roaming zone can order the same repeaters its own way.

When another roaming zone is chosen, a repeater both roaming zones have
keeps what was heard of it, and the repeater in use stays in use when the
new roaming zone has it; otherwise the channel starts on its own
repeater, as at the start. A pass starts afresh in the new order.

### 3.9 What the user sees

- Under the channel name: the repeater in use, or `Searching...`; with
  dual watch, whose bottom row shows the other side, on the top line
  unless the middle row shows it.
- `Not heard` while the repeater in use is not heard; `No repeater answered`
  when a search found none.
- Menu > Roaming > Status: the state of the repeater in use, by the same
  name as in roaming (Strong, Good, Weak, Not heard), `Weak (SNR)` when
  its level is good but too close to the noise; `Site search` with when
  the next search starts, `soon` when one waits for the repeater in use
  to be free, or `now`; none while Strong; then
  the repeater in use, `---` while nothing was heard of it yet, and each
  other repeater heard, by its name, with its level while current and its
  age, counted from the reading that last set the level (so not reset by
  each burst of a transmission being read), or only its age once the level
  is old, a pointer marking the one in use; on an FM channel `DMR only`.
- Menu > Roaming > Automatic (auto roaming) and Roam zone take effect at
  once and are written to the codeplug. With auto roaming off the radio
  does nothing on its own: no listening and no moves. PTT, the roam key
  and Search now still search, in the order of what those searches heard
  and then the zone's own order.
- The console: `roam` logs the state and the heard list; each check
  (with the level read, also on an empty channel), search, move and change
  of state (with the level and the noise) is
  logged.

### 3.10 Left out on purpose

Simulation and testing showed these cost more than they gave:
learning beacon timing and visiting other repeaters at their beacons,
automatic searches that wake repeaters, the codeplug's range check,
a second weak level with its own margin, listening while the repeater in
use is Strong, a minimum time
between moves, resuming a search where the last one stopped, and learned
noise floors.

### 3.11 With dual watch

The one receiver also watches dual watch's other side, in turn. Roaming
works for one side: the main side's channel when it roams, else the
other side's when that one roams. It hears, listens and moves only while
the receiver is on that side, and the receiver goes there before a
search asked for with the roam key; PTT goes out on the main side, and a
search for a call only on a roaming main side. Going to the other side
pauses an open reading, as a check does. Roaming on the other side sets
only that side's reception, and its wake-ups go out as that side's
channel transmits, never through the main side's transmission. That
side is never heard alongside the main one; while its channel is not
received, roaming waits.

Time away within a battery save cycle with a look at each side (0.6 s)
is taken as battery save's sleep is: a transmission of the repeater in
use lasts longer, and is still heard after it. A longer stay there may
have missed one: that time does not count as silence towards Not heard,
and silence is judged afresh. This rests on transmissions being longer
than that time away; not measured yet.

A search pass leaves the side roaming does not work for unheard while
it lasts: with seven repeaters to check, about 1 s. Under dual watch the
pass breaks off after every two checks, or after one that heard a
carrier and listened on for slot timing, for a look at that side; back
on the repeater in use first, its look there ends at once. The pass goes
on after the look, or after 0.5 s when something keeps the receiver on
roaming's side, and roaming moves only once the pass is over. That side
then goes unheard for about 0.3 s at a time, up to about 0.65 s when a
check hears a carrier and listens on, and a pass over seven repeaters
takes about a fifth longer. A beacon
longer than a pass is still checked while it lasts; a shorter one is
caught less often. The other repeaters' beacon lengths are not measured.

A reading of the repeater in use keeps the receiver on roaming's side
for its first 0.72 s, so that it has its bursts. Back on that side, the
channel is taken for quiet, for a noise reading, only after 100 ms, when
a carrier on the air has been reported; when a noise reading is due, the
look lasts that long.

With both sides roaming channels, the main side's roams, and the other
side listens through its repeater in use and gives roaming nothing.
Swapping the sides keeps the repeater in use when both are roaming
channels, the new main side listened through it, and when roaming moves
with its channel to the other side.

## 4. Open questions

- The thresholds are fixed per band, from measurements at one place. A
  setting may be needed where they do not fit.
- A repeater that never sends beacons can be found only from its traffic
  or by a wake-up.
- Keeping the repeater in use across power-off needs settings that
  survive a power-off.

## Sources

- ETSI TS 102 361-2 V2.3.1 (2016-02), DMR voice and generic services:
  scope (roaming excluded), clause 6.2.2.3.1 (`CT_CSBK_Beacon`).
- ETSI TS 102 361-4 V1.12.1 (2023-07), DMR trunking protocol: clauses
  6.3 (control channel acquisition and retention), 6.7.1 (announcements:
  Vote Now, adjacent sites), Annex A (timers and levels), Annex D
  (control channel hunting).
- ETSI EN 300 392-2 V3.8.1 (2016-08), TETRA air interface: clauses
  18.3.4.1 to 18.3.4.7 (scanning, monitoring, surveillance, ranking,
  reselection criteria), 18.5.4 (reselection parameters).
- 3GPP TS 36.304, LTE idle mode: clauses 5.2.3 (cell selection),
  5.2.4.2 (measurement rules), 5.2.4.6 (ranking).
- BrandMeister's public repeater information: the sites and frequencies
  the simulation used.
