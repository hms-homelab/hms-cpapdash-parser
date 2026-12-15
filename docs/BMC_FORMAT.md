# BMC / React Health Luna SD card format

What `BmcParser` reads, and where each fact comes from. Every statement is either
**measured** on a real card or taken from **BMC_RESmart** (github.com/headrotor/BMC_RESmart,
MIT licensed, "Copyright (c) 2019 headrotor"), which decodes the older RESmart GII.
Where the two disagree, the measurement wins and the difference is called out.

The measurement cards:

- a BMC **G2S B20A** (an auto bi-level, sold in the US as the React Health Luna family),
  firmware string `G2.1-`, about 6.6 hours of therapy over two nights plus several
  short sessions;
- a BMC **G3 A20** (an auto CPAP), firmware string `G3-2.00.`, one night of about
  3.1 hours plus four short sessions filmed on the machine's own screen (Pressure,
  Flow and Leak, live) from 2.5 to 20 cmH2O and up to 170 L/min of flow.

Both decode with the same framing and the same word positions. Neither card is in this
repository and neither ever will be. The synthetic fixtures in `tests/` are written to
the same layout.

A newer Luna G3 firmware (`G3-2.11.`) writes a different layout, which this document
calls **G3X** after the name OSCAR's release notes give it. It has its own section,
"The G3X layout", at the end; everything before that section is the older layout.

An independent reader (OSCAR 2.0.1, run as a black box, its source not consulted) was
used to confirm the meaning of the fields marked **oracle**. Fields marked **screen**
were read against the G3's own display, frame by frame, with the card's packets
aligned to the video. A public reverse-engineering note, github.com/riaancillie/BmcCpapData
(its format documents `02-nnnfile.md` and `0c-waveforms.md` only), agrees where it is
cited as **corroboration**; it was not the source of any number here.

## Files

All files share one base name, the machine's serial number:

| File | Content |
|---|---|
| `<serial>.000`, `.001`, ... | Raw per-second data, numbered in sequence. |
| `<serial>.evt` | The machine's own event records. |
| `<serial>.idx` | Index; layout not decoded. |
| `<serial>.log` | Log; layout not decoded. The firmware string is ASCII at offset 2060 (`G3-2.00.`..., `G2.1-`...); not read by the parser. |
| `<serial>.USR` | Device and **patient** details. The parser reads one thing from it, the **model string**: ASCII at offset 8854, at most 12 bytes, ended by a zero (`G3 A20`, `G2S B20A`). It reads the file only up to the end of that field; nothing else in it is read, surfaced or logged. |

Other files on the card (display language packs named like `nP2-24.ENG`) are firmware
assets and are ignored.

The serial is not always the `NNCNNNNN` shape BMC_RESmart describes (`16C01034`): the
measurement card's is eight digits. Detection therefore keys on an eight-character
alphanumeric `.usr` whose base name is shared by a `.evt`. A G3X card has no `.usr`;
see "The G3X layout" for how it is told.

## Raw data: one 256-byte packet per second

Each packet (BMC_RESmart; confirmed on every packet of the measurement card):

| Bytes | Content |
|---|---|
| 0-239 | 120 little-endian `uint16` words |
| 240-247 | 4 more words (unused on this card) |
| 248-249 | year, `uint16` LE |
| 250-254 | month, day, hour, minute, second, one byte each |
| 255 | unknown |

`0xFFFF` in a word means "not valid" (BMC_RESmart; seen on respiratory rate in the first
seconds of a session).

**Packets are not stored in time order.** On the measurement card the machine's clock
was set once, and packets written afterwards sit after packets stamped 2 h 41 min
later. A reader must sort by the timestamp. (OSCAR does not, and loses every session
written after the jump: 1.9 hours of therapy on this card.)

Two packets can carry the same second; the first is kept.

### Words

| Word | Meaning | Source |
|---|---|---|
| 0 | `0xAAAA` sync | BMC_RESmart, measured |
| 1 | **Session number**, the same number the `.evt` records carry | measured; BMC_RESmart calls it "Reslex", which does not hold here |
| 2 | **EPAP**, 0.5 cmH2O per unit | measured + oracle (BMC_RESmart calls it IPAP) |
| 3 | **IPAP**, 0.5 cmH2O per unit | measured + oracle (BMC_RESmart calls it EPAP) |
| 4-28 | **Pressure**, 25 Hz, signed; the scale depends on the model (see "Pressure") | measured on both models, screen (G3); corroboration ("Pressure Wave", no units) |
| 29-53 | 25 Hz channel, **not pressure**, meaning unknown; not read | measured (it moves 1.1 to 2.8 codes per cmH2O and fits no pressure); corroboration guesses snoring |
| 54-78 | **Total flow**, 25 Hz, signed: L/min = (code - 383) / 10 (see "Flow") | measured, screen; corroboration (x10, no zero named) |
| 79-83, 84-88 | two 5 Hz groups, about 8,000 to 30,000, rising with pressure; meaning unknown, not read | measured |
| 98 | **Leak**, 0.1 L/min per unit, capped at 1000 | measured + oracle + screen (BMC_RESmart calls it SpO2) |
| 99 | **Tidal volume**, mL, the last breath's, held until the next | measured (tracks the flow's inspiratory volume, r 0.95 / 0.92 per minute); corroboration |
| 101 | **Minute ventilation**, 0.1 L/min per unit | measured; corroboration |
| 104 | **Respiratory rate**, breaths/min | measured + oracle (BMC_RESmart puts it at word 100) |
| 105 | **I:E as Te/Ti**, x10 (expiration over inspiration) | measured: against the breaths in the flow, Te/Ti fits (r 0.91 / 0.88, median difference 0.05 / 0.00) and Ti/Te does not (r -0.82 / -0.88). The corroborating note reads it the other way round |

Words 99, 101, 104 and 105 are written once per breath, 1 to 2 seconds after it ends.
They are 0 before a session's first breath and while nothing is breathed; the parser
reads 0 in words 99, 101, 104 and 105 as "no reading", not as a value (a short
session of word 104 = 0 is no rate, not a rate of 0). The SpO2/pulse words
BMC_RESmart names hold junk when no oximeter is attached and are not read.

The 25 samples of a channel are in time order, and contiguous from one packet to the
next: the step across a packet boundary is the same size as a step within one.

On the measurement card word 3 is always word 2 + 8 (4 cmH2O of pressure support) and
both move during the night: an auto bi-level.

The parser reports IPAP per minute as `therapy_pressure` and EPAP per minute as
`epr_pressure`, the fields a ResMed AirCurve's IPAP and EPAP use.

### Pressure (words 4-28)

cmH2O = (code - zero) / gain, per model:

| Model | Scale | How measured | Range seen |
|---|---|---|---|
| `G3 A20` | code / 10 | end-expiratory pauses against the set pressure over a night (324 windows, rms 0.18 cmH2O); the machine's own Pressure display (rms 0.45 cmH2O frame by frame; every set-pressure plateau from 5 to 20 within 0.1 cmH2O) | 2.5 to 20 cmH2O |
| `G2S B20A` | (code - 102) / 23.23 | end-expiratory pauses against EPAP over two nights (85 windows, rms 0.08 cmH2O). No screen reading: no G2S was at hand to film | EPAP 4.5 to 10 cmH2O fitted; IPAP to 14 seen |

A zero-offset line fails on the G2S (rms 0.69 cmH2O), and code / 10 would read it
about 24 cmH2O high: the scale really does differ between models. **A model not in
this table gets no pressure waveform**, and neither does a card read without its
`.USR`; each new model needs its own fit first. The per-minute IPAP and EPAP (words 3
and 2) are reported for every model.

The channel is the pressure the machine itself shows as "Pressure", not a copy of the
setting: it swings with the breath (on the G3 about +0.06 cmH2O per L/min of patient
flow, roughly -1.4 in expiration and +1.6 in inspiration at 4 cmH2O). Whether it is
sensed at the outlet or estimated at the mask cannot be told from the card, so it is
not called mask pressure.

A second in which all 25 samples are exactly 0 (seen on the G3 in sessions with the
blower running at a set pressure and nobody breathing) is the machine not writing
the channel, and is read as no pressure, not as 0 cmH2O.

### Flow (words 54-78)

The channel is **total flow**: everything leaving the machine, the mask's vent and any
leak included. Signed 16-bit; negative codes are rare (a few samples a night on the G3).

**Total flow, L/min = (code - 383) / 10.** Measured against the G3's own Flow display,
which shows total flow (with negatives shown as 0.0):

| Session | Free fit (L/min per code, zero) | rms of (code - 383) / 10 |
|---|---|---|
| 4 cmH2O, normal breathing | 0.0966, 371 (block bootstrap 0.091 to 0.100, 345 to 384) | 3.1 L/min |
| 7 cmH2O, breathing, a leak, the hose capped | 0.0990, 382.8 (0.093 to 0.101, 372 to 386) | 1.25 L/min |
| 5 to 20 cmH2O, flow to 170 L/min, leak to 92 L/min | 0.0984, 374 | median residual within 0.3 L/min in every band but one (+0.9 at 110 to 140) |

At gain 0.1 the zero is 382.6, 383.3 and 384.3 in those sessions, and 384.2 on the
steady capped stretch: no drift between 4 and 7 cmH2O. No saturation was seen: the
largest code was 2,105 (172 L/min), with no flat top. The rms figures are mostly
timing on fast swings: the display refreshes about every 0.17 s.

What these show is that the card agrees with the machine's own display. Whether that
display is right in physical units would take a calibration syringe or an in-line
flowmeter; it was not checked. The G2S was not filmed; its nights give the same leak
response (11.5 against 11.6 codes per L/min of leak), the same zero (374 against 369,
fitted from the mean flow) and the same gain from words 99 and 101, so it is read the
same way.

**Patient flow** is total flow minus the leak level, (code - leak level) / 10 L/min,
positive in inspiration. The leak level is the mean flow over each whole breath:
first a centred 12 s mean, breaths found against it (zero crossings with a 2.5 L/min
hysteresis), then each breath's own mean placed at its centre and joined linearly.
Patient flow does not use the zero at all. It is what the parser charts and what its
breath detector reads, the same quantity as a ResMed's flow; the machine's screen shows
total flow, so at a pause the screen reads about the vent flow (some 15 L/min at
4 cmH2O) where the chart reads 0.

On a bi-level the vent passes more during IPAP, which a per-breath leak level counts
as inspiration: integrated patient flow reads Vt about 20 to 25% above word 99 on the
G2S (about 8 to 9% on the CPAP-mode G3). The parser reports the machine's words 99 and 101 for volumes,
not that integral.

### What the parser reports per minute

| Field | From |
|---|---|
| `avg/max/min_flow_rate` | patient flow, L/min |
| `total_leak` | mean total flow, (mean code - 383) / 10: vent plus leak |
| `avg/max/min_pressure` | words 4-28 at the model's scale |
| `tidal_volume`, `minute_ventilation` | words 99 and 101 |
| `respiratory_rate` | word 104 |
| `inspiratory_time`, `expiratory_time`, `ie_ratio` | the breaths found in patient flow; `ie_ratio` is Ti/Te as for every other machine, and a minute with no breath found takes it from word 105 turned round. A breath touching a sample with no flow reading (a second missing from the card, or one at the leak cap) is dropped, not carried across the gap |
| `leak_rate`, `leak_min`, `leak_max` | word 98 |
| `flow_limitation` | not reported: the score depends on the leak level and has not been shown to hold on this machine |

**Unmeasured is never 0.** `pressure_measured` is false for a minute of a model with
no measured scale, or where fewer than half of the minute's seconds carry a pressure
reading; `flow_measured` is false where fewer than half carry flow, which includes
every second with the leak at the 1000 cap (the mask is off: what flows is not
breathing). The fields are then 0 placeholders and every session figure leaves them
out. A missing word 99 or 101 leaves `tidal_volume` or `minute_ventilation` empty.

Each breath in `breaths` carries the machine's word 99 for that breath (the first new
value in the three seconds after it ends) as its tidal volume, or the integral when
the word has none. `BmcParser::waveform` returns the 25 Hz patient flow and pressure
of any stretch of a card, calibrated the same way, for a view zoomed into a night.

### Sessions

Packets are grouped into sessions by time: a gap of more than 60 seconds between
consecutive stamps starts a new session. Duration is the count of packets, one second
each.

## Events (`.evt`)

After a 2048-byte region (a 128-byte header shared with `.idx` and `.log`, then `0xFF`
fill), 32-byte records:

| Bytes | Content |
|---|---|
| 0-1 | `0xAAAA` |
| 2-3 | session number (word 1 of the raw packets) |
| 4-5 | type |
| 6-7 | zero |
| 8-11 | onset, `uint32` LE, **seconds since noon of the session's sleep day** |
| 12-15 | duration, `uint32` LE, seconds |
| 16-31 | mostly zero; meaning unknown |

The sleep day of a session number is the date of its first packet (by time), or the day
before if that packet is before noon. Every apnea-length record of the measurement card
falls inside a recorded session under this anchor.

| Type | Meaning | Source |
|---|---|---|
| 1 | Clear airway (central) apnea | oracle: 16 of 16 on the night checked |
| 2 | Obstructive apnea | oracle: 26 of 26, and the single one of a second session to the minute |
| 4, 5, 7 | spans of minutes to hours; meaning unknown | measured |
| 8, 9, 10 | span a whole session; meaning unknown | measured |

The index is reported as an AHI (`IndexKind::AHI`): the machine classifies its own
apneas, and on the night the independent reader also scored, the two indices are equal
(9.61). No hypopnea type appeared on the measurement card; a record of a type not listed
here is counted in the parser's notes rather than dropped, so one would be visible.

The span types (4, 5, 7-10) are not emitted as events: they are periods of state, not
annotations, and counting hours-long records as events would wreck every event
statistic. They are counted in the parser's notes instead.

## The header shared by `.idx`, `.evt`, `.log`

128 bytes: eight spaces, zeros, a file-type code at offset 0x20 (`.idx` 1, `.log` 4,
`.evt` 6), the serial as ASCII at 0x34. Not otherwise interpreted.

## The G3X layout

Written by Luna G3 firmware `G3-2.11.` (measured on `G3-2.11.02.33`). OSCAR's public
release notes call these cards "G3X", mention central and obstructive hypopneas on them,
and mention cards that hold summary data only; those notes were used only to decide
where to look. Every fact below is **measured** on two cards of this firmware (about a
month of therapy, 658,849 records, and a single night, 21,590 records); neither card is
in this repository. OSCAR was not used as an oracle for this layout. The synthetic
fixtures in `tests/test_bmc_g3x.cpp` are written to it.

### Files

| File | Content |
|---|---|
| `<serial>.000`, `.001`, ... | Data: one 2048-byte record per second the blower runs. Each file is 64 MiB (32,768 records) but the last. |
| `<serial>.evt` | Event records, 32 bytes each from offset 0 (no header region). |
| `<serial>.idx` | A 2048-byte header, then one 2048-byte block per therapy day: where the day's records and events are, and the machine's own summary of the day. |
| `<serial>.set` | Settings records; not read by the parser. |
| `<serial>.log` | Log; not read. |

There is **no `.usr`**, and the serial is eleven characters. A card is detected by its
files: a stem of 8 to 12 alphanumerics with at least six digits that names both a
numbered data file and a `.evt`, `.idx` or `.set`. The reader is chosen by the first
data record's sync: `0xAAAD` is G3X, `0xAAAA` the older layout. A card with data files
and a `.set` but no `.evt` reads as sessions with no events.

**The data files are one stream.** Each file's first record is stamped one second after
the previous file's last, and the `.idx` gives offsets into their concatenation. They are
read in numbered order.

### G3X record (2048 bytes, little endian)

| Bytes | Content | How measured |
|---|---|---|
| 0-1 | `0xAAAD` sync | every record of both cards |
| 2-3 | **session number**, a therapy-day counter (below) | |
| 4-9 | year - 1900, month, day, hour, minute, second | |
| 10-11 | **milliseconds** of the stamp, 0 to 999 | with them the stamps rise strictly; without them the seconds step +2 then +0 now and then, which they resolve |
| 386-585 | **total flow**, 50 Hz, each sample written twice, signed, 0.1 L/min, zero at 0 | total minus patient flow is flat within a second and follows the vent curve plus the leak word |
| 586-785 | **pressure**, 50 Hz, each sample written twice, 0.01 cmH2O | r 0.998 per minute with the set pressure; median 4.93 at a 5.00 setting |
| 1322-1323 | **leak**, 0.1 L/min, the vent excluded | in a per-minute model total flow = vent(pressure) + k x leak, k 0.99 and 0.97 |
| 1324-1325 | **tidal volume**, mL | per breath r 0.89 / 0.90 with the integrated patient flow, median ratio 0.96 |
| 1326-1327 | **minute ventilation**, 0.1 L/min | r 0.91 per minute with tidal volume x rate |
| 1328-1329 | **respiratory rate**, breaths/min | median ratio to the breath rate in the flow 1.00 and 0.96 |
| 1390-1589 | **patient flow**, 50 Hz, each sample written twice, signed, 0.1 L/min, + inspiration | breath period median 4.8 s, integrated inspiratory volume median 435 mL |
| 1674-1675 | set pressure minus the **minimum-pressure setting**, 0.01 cmH2O (five copies to 1683) | constant per settings period, equal to the `.set` minimum |
| 1900-1901 | **set pressure**, 0.01 cmH2O (a copy at 1902) | equals the `.evt` pressure-change value within 3 s in 92% of changes |

The 50 Hz channels are continuous across records. Other blocks vary (a channel that
tracks pressure and flow and may be blower speed, a second pressure 0.12 to 0.24 cmH2O
below the first, slow 10 Hz groups); their meaning is not established and they are not
read. No word was found for I:E, Ti or Te.

Tidal volume, minute ventilation and rate change once per breath and are 0 before the
first breath: 0 is read as no reading, as in the older layout. A second whose 50
pressure samples are all exactly 0 is no pressure reading.

### Order, sessions and the therapy day

Records are in time order (one 14 ms clock correction in 658,848 steps); the parser
sorts by stamp and milliseconds anyway, and drops a record whose stamp and milliseconds
repeat one already read. Holes of 1.5 to 5 s occur inside a blower run: missing seconds,
not new runs. A record is placed in the waveform by its milliseconds.

The session number counts **therapy days**, not mask-on periods: it stays the same over
every blower run of one noon-to-noon day, turns over at 12:00:00 (within a second) even
while the blower runs, and a day with no use takes no number. The parser's sessions are
blower runs: a gap of more than 60 s, **or a new session number**, starts the next one,
so a run across noon is split where the machine splits it. A night is the sleep day of
its sessions, noon to noon, as for the older layout.

### G3X events (`.evt`)

| Bytes | Content |
|---|---|
| 0-1 | `0xAAAE` sync |
| 2-3 | session number |
| 4-15 | `0xFF` fill |
| 16 | **type** |
| 17-19 | type-dependent; not read |
| 20-25 | **onset**: year - 1900, month, day, hour, minute, second (wall clock, not seconds since noon) |
| 26-27 | onset milliseconds |
| 28-31 | **duration in ms**, uint32 (type 66: two values instead) |

Records are written mostly as an event ends, so they are **not in onset order**; the
parser sorts them. An event belongs to the session its onset falls in (within 2 s); a
session of the event's own number takes it when the event overlaps it at all, because an
event begun seconds before the noon turnover carries the new day's number and the
machine counts it in that day.

Which types form the machine's indices is measured from the `.idx`: each of its per-type
index slots equals 10 x count / hours for one type, and its AHI slot is the sum of five
types. The obstructive / central reading of those five rests on the machine's own
auto-pressure response, measured as the set pressure in the minute after an event
against the 5 s before:

| Type | Duration | Pressure raised after | In the machine's | Reported as |
|---|---|---|---|---|
| 3 | 10 to 49 s | 90% | apnea index | `OBSTRUCTIVE` (obstructive apnea) |
| 4 | 11 to 57 s | 23% | apnea index | `CLEAR_AIRWAY` (clear-airway apnea) |
| 2 | 10 to 51 s | 30% | apnea index, summed with 3 and 4 | `APNEA` (an apnea the machine does not classify) |
| 7 | 10 to 52 s | 79% | hypopnea index | `HYPOPNEA`, details "obstructive hypopnea" |
| 8 | 10 to 36 s | 26% | hypopnea index | `HYPOPNEA`, details "central hypopnea" |

All five count toward the AHI (`IndexKind::AHI`), as they do in the machine's. Every
other type is counted in the parser's notes and never emitted: type 10 (a separate index
slot, not in the AHI), 9 and 67 (spans of minutes to hours), 11 and 14 to 16 (seconds
long, around inspiration), 12 and 13 (one pair per breath), 64 and 65 (blower start and
stop), 66 (a setting change).

### `.idx`

Each 2048-byte block after the header (offsets within the block):

| Offset | Content |
|---|---|
| 0x00 | `0xAAAA`, session number (uint16 at 0x02) |
| 0x08 | sleep day: year - 1900, month, day, 12 |
| 0x10, 0x14, 0x18 | data stream byte start, end, length: exactly the day's first and last record |
| 0x1C, 0x20, 0x24 | `.evt` byte start, end, length |
| 0x80 | `IT` |
| 0x94 | **usage with the blower on**, seconds, uint32: the day's record count within 0.4% |
| 0x98 | **usage with the mask on**, seconds, uint32 |
| 0xA4 | blower runs, uint16 |
| 0xD0 + 2i | indices x 10 per mask-on hour, uint16; i = 10 is the **AHI** |

The two usages are equal on almost every day. Where they differ the card shows long
stretches with the blower on and no breathing, and the machine's indices divide by the
**mask-on** figure. No record field reproduces mask-on time second by second.

The rest of a block (settings copies, usage blocks, version strings, and identifier
strings) is not read and never surfaced.

### Therapy time and summary-only days

A session's `duration_seconds`, which every index divides by, is **mask-on time where
the card has an `.idx`**: the session's records less its share of the day's mask-off
time (the `.idx` blower-on minus mask-on seconds). The card does not say which seconds
those were, so the day's mask-off time is shared among its sessions in proportion to
their length; a night's total is the machine's mask-on time. Without an `.idx` it is
blower-on time, one second per record. `data_records` is always the record count.

A day the `.idx` summarises but for which the card holds under half the blower time as
records is **summary only** (`BmcDaySummary::summary_only`, counted in
`BmcNotes::summary_only_days`). Its few records are reported as what they are; the
machine's hours and AHI stay in `BmcCard::days` and are never turned into therapy time
or events, as a summary is never a parsed session for any other machine.

### What the parser reports per minute (G3X)

| Field | From |
|---|---|
| `avg/max/min_flow_rate` | patient flow, L/min |
| `total_leak` | mean total flow: vent plus leak |
| `avg/max/min_pressure` | the pressure channel, cmH2O (no per-model scale: this layout writes 0.01 cmH2O) |
| `therapy_pressure` | the set pressure |
| `tidal_volume`, `minute_ventilation`, `respiratory_rate` | the record words |
| `leak_rate`, `leak_min`, `leak_max` | the leak word |
| `inspiratory_time`, `expiratory_time`, `ie_ratio` | the breaths found in patient flow, never across a missing second |
| `epr_pressure`, `flow_limitation` | not reported: exhalation relief and flow limitation are not pinned on this layout |

`flow_measured` and `pressure_measured` follow the same half-the-minute rule as the
older layout. Each breath's tidal volume is the flow's integral (no record word has been
tied to a breath's end). `settings.min_pressure` is the minimum-pressure setting.
`BmcParser::waveform` returns 50 Hz patient flow and pressure (`sample_rate` 50).

### Checked against the machine

On every day of the month-long card with therapy data (31 days), the parser's events
per type are the `.evt`'s, its therapy hours are the machine's `.idx` mask-on hours within
0.05 h, and its AHI is the machine's own `.idx` AHI within 0.2 (the machine rounds its
index to 0.1 per hour). `tools/bmc_probe` prints that comparison for any G3X card.
