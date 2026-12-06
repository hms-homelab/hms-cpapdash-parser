# Resvent iBreeze SD card format

What `ResventParser` reads, and where each fact comes from. Every statement is
**measured** on one machine's card: a Resvent **iBreeze 20A**, hardware
`V01.11.00`, three sessions of 6, 11 and 18 minutes on one day, in APAP and in
CPAP. No other reader's source was consulted. The card is not in this
repository and never will be; the fixtures in `tests/` are written in code to
the same layout.

What one machine and three short sessions cannot show is listed under
[Not measured yet](#not-measured-yet).

## The card

FAT32. Everything is under `THERAPY/`:

```
THERAPY/
  CONFIG/    settings, key=value text
  CFGDUP/
  LOG/<n>/<n>            a plain text log, no check
  RECORD/<yyyymm>/<dd>/  one folder per day
    STAT        the day's summary
    STAT<ss>    session ss's summary
    W<ss>_<pp>  waveforms, session ss, part pp
    P<ss>_<pp>  trends
    EV<ss>      events
    ALM<ss>     alarms
```

## When the machine writes

- Nothing during therapy. A session's files are all written within about a
  second of the session ending.
- A session of one to three minutes left no record; one of six and a half
  minutes did.
- With no card in the slot the machine keeps the session and writes it when a
  card is back (an 18-minute session recorded with the card out appeared in
  full once the card returned).
- The log gets `[STAT MAIN]: open record.` when a session starts and
  `close record.` when it ends, and one line for each setting changed.

## The check

Every file except the logs starts with four bytes: a CRC of the bytes after
them.

- Polynomial `0x04C11DB7`, start `0xFFFFFFFF`, no bit reflection, no final
  xor, fed as 32-bit little-endian words (the CRC unit of an STM32).
- Taken over the body followed by zeros up to
  `ceil((len(body) + 4) / 256) * 256` bytes.
- Stored little-endian. An empty file is the four bytes `4f 96 5e e5`.
- The machine writes `ff ff ff ff` first and replaces it with the CRC.

Verified on every checked file of the card (56) and on seven earlier versions
of its small settings files. Known values are in `tests/test_resvent.cpp`.

One point is not settled: whether the multiple of 256 is counted on the body
or on the whole file. The two differ only when `len(body) mod 256` is 253,
254, 255 or 0, and no such file has been seen.

## W and P files

After the check, little-endian throughout:

| Offset | Type | Meaning |
|---|---|---|
| 0 | u16 | not known (0 in every file seen) |
| 2 | 6 x u8 | start: year - 2000, month, day, hour, minute, second, on the machine's clock |
| 8 | u16 | header length (`0x20 + 32 * channels`) |
| 10 | u16 | records |
| 12 | u16 | seconds per record |
| 14 | u16 | channels |
| 16 | | zeros to `0x20` |
| 0x20 | 32 bytes a channel | channel descriptors |

A channel descriptor:

| Offset | Type | Meaning |
|---|---|---|
| 0 | char[9] | name, NUL padded |
| 9 | char[9] | unit, NUL padded (empty for a ratio or a percentage) |
| 18 | float | physical minimum |
| 22 | float | physical maximum |
| 26 | i16 | digital minimum |
| 28 | i16 | digital maximum |
| 30 | u16 | samples per record |

The data follows the header: for each record, each channel's samples as i16,
one channel's block after another. A value is
`physical_min + (raw - digital_min) * (physical_max - physical_min) / (digital_max - digital_min)`.
The file is exactly its header and its declared records.

**W, waveforms** (10 s records, 25 samples a second):

| Channel | Unit | Physical | Digital |
|---|---|---|---|
| Pressure | cmH2O | 0..100 | 0..10000 |
| Flow | L/min | -200..200 | -20000..20000 |

**P, trends** (30 s records, one sample every 2 s):

| Channel | Unit | Physical | Digital |
|---|---|---|---|
| Press | cmH2O | 0..40 | 0..4000 |
| IPAP | cmH2O | 0..40 | 0..4000 |
| EPAP | cmH2O | 0..40 | 0..4000 |
| Leak | L/min | 0..120 | 0..1200 |
| Vt | ml | 0..3000 | 0..3000 |
| MV | L/min | 0..40 | 0..4000 |
| RR | Bpm | 0..60 | 0..600 |
| Ti | s | 0..4 | 0..4000 |
| I:E | | 0..3 | 0..3000 |
| SpO2 | | 0..100 | 0..1000 |
| PR | | 0..200 | 0..1000 |

`I:E` is inspiratory over expiratory time (0.65 beside a `Ti` of 1.4 s at 16
breaths a minute). `SpO2` and `PR` read 0 with no oximeter attached. `Leak`
read 0.0 through two sessions and reached 4.7 in the third.

The medians, 95th percentiles and maxima of the trend channels match the
figures the machine writes in the day's `STAT`.

## STAT and STAT<ss>

Text after the check: `key=value`, padded with spaces, one to a line. Both
carry:

`VentId, secStart, secUsed, secHumid, timePB, cntAHI, cntOAI, cntCAI, cntAI,
cntHI, cntRERA, cntSNI, VentMode, cntBreath, cntSelfBreath`

- `secStart`: the session's start as the machine stamps it (see
  [The clock](#the-clock)). `secUsed`: seconds of therapy. `secHumid`: seconds
  the humidifier ran (0 with the chamber empty, 1210 in an 1084 s session
  with it filled).
- The `cnt` fields are the machine's own event counts.
- `VentMode`: 1 is CPAP, 3 is APAP.

`STAT`, the day's file, starts with `Clearup` and goes on with `med`, `p95`
and `max` of `Press, IPAP, EPAP, LEAK, Vt, MV, RR, Ti, IE`, and `min`, `avg`
and `max` of `Spo2` and `PR`. Its `secStart` is the first session's; its
`secUsed` and counts are the sum over the day's sessions; its `VentMode` is
the last session's. The AHI the machine shows on its screen is the day's
`cntAHI` over the day's `secUsed`.

## EV<ss>

Text after the check, one event to a line:

```
ID=17,DT=1796494210,DR=23,GD=0,
```

- `DT`: the event's start, stamped as `secStart` is. `DR`: its length in
  seconds.
- `ID=17`: an obstructive apnea. Six deliberate breath-holds gave six such
  lines, each on a flat stretch of the 25 Hz flow within two seconds at either
  end, and the session's `cntOAI`, `cntAI` and `cntAHI` each read 6.
- `ID=20`: recorded, and counted by none of the `cnt` fields. Five of them,
  two to four seconds long, in a session the machine counted no event in. Its
  meaning is not known; the parser files it as `OTHER`.
- `GD`: not known (0 in every line seen).

A new id names itself when a `cnt` field of the same session rises with it;
that is how 17 was confirmed and how the others are meant to be.

An empty file is the check alone. `ALM<ss>` has only been seen empty.

## The clock

- The header of a W or P file gives the start on the machine's own clock.
  That is the session's time, a label with no zone.
- `secStart` and `DT` are the same clock read as if it were UTC+8: add eight
  hours to get the clock's own reading as seconds since 1970-01-01. A session
  whose header says 02:09:30 has a `secStart` of 18:09:30 the day before.
- The day folder is the date of that stamp, so a session after midnight is in
  the previous date's folder. Every session of a folder is one night.

## Settings

`key=value` files under `THERAPY/CONFIG`, each with the check:

- `TCTRL`: `VentMode` (as above) and `FastParam`. It is rewritten a minute or
  two after a mode change, not at once; a session's own mode is in its
  `STAT<ss>`.
- One file a mode (`N_CPAP`, `N_APAP`, and others): pressures in hundredths
  of a cmH2O. Setting CPAP to 4.0 changed `Press` to 400 in `N_CPAP` alone;
  APAP's range is `PMin` and `PMax` of `N_APAP`.
- `COMFORT`: `Humidity, Preheat, RampTime, RampPress, AutoRamp, AutoStart,
  iPR, MaskType, TubeType, MaskPress, EcompTime, HeatTube`.
- `SYSCFG`: `models` (the machine's name), `sn`, `hw`.

The parser reads the settings the card holds when it is read. A session
recorded before a setting was changed is shown with the newer value, except
its mode, which is its own.

## What the parser does with it

- One `ParsedSession` for each machine session; `ResventParser::parseDay`
  returns a day folder's sessions together. Parts of one session are joined
  in name order.
- A minute row carries the flow and pressure of the waveform and the minute's
  mean of the machine's trends: `Press` as the therapy pressure, `RR`, `Vt`,
  `MV`, `Ti`, `I:E`, and `Leak` with its lowest and highest sample. `IPAP` and
  `EPAP` have no field in the model and are not carried.
- Events are the machine's. Its own counts ride beside ours in
  `machine_reported` and never replace them.
- A file whose check fails is refused. The session is returned without it,
  unless it is the waveform.

## Not measured yet

- A full night, and a session of more than one part (`_02`): parts are joined
  as if one followed the other with no gap.
- Event ids other than 17 and 20, the `GD` field, and an alarm file with
  content.
- `VentMode` numbers other than 1 and 3; the bi-level and timed modes the
  `CONFIG` folder has files for.
- Whether `Leak` is the unintentional or the total leak.
- The codes of `MaskType`, `TubeType` and the rest of `COMFORT`.
- Other models and other firmware.
