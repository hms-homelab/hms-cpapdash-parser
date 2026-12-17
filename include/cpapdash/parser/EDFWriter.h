#pragma once
//
// EDF files written by us, in the layout the readers in this library already
// take. A night that reaches us as a live stream rather than as card files (an
// AirSense 11 over its own Bluetooth) is laid out as the BRP and PLD files the
// card would have carried, so everything from the parser on is untouched.
//
// Two layers. writeEDF() lays out any plain EDF: the 256-byte main header, one
// 256-byte signal header per signal, then the data records as little-endian
// int16, physical values quantised into each signal's digital range exactly
// as EDFFile::readSignal() scales them back. writeResMedBRP() and
// writeResMedPLD() name and scale the signals the way parseBRPFile() and
// parsePLDFile() look for them, in the units and ranges an AirSense 11 writes
// on its own card:
//
//   BRP, 1 s records:  Flow.40ms (L/s, -2..3 over -1000..1500: the reader
//                      multiplies by 60), Press.40ms (cmH2O, 0..40 over
//                      0..2000), 25 per record
//   PLD, 2 s records:  MaskPress.2s (0..40), Press.2s (0..50), EprPress.2s
//                      (0..30) in cmH2O at 0.02 a step, Leak.2s (L/s, 0..2:
//                      the reader multiplies by 60), RespRate.2s (/min, 0..90),
//                      TidVol.2s (L, 0..4: the reader multiplies by 1000),
//                      MinVent.2s (L/min, 0..30), Snore.2s (0..5), FlowLim.2s
//                      (0..1), one per record
//   SAD, 1 s records:  SpO2 (%), Pulse (bpm), one per record, a unit a step;
//                      0 is "no reading", which parseSADFile() already filters
//                      out
//
// Physical zero is digital zero on every signal, as on the card, so a reader
// that takes a value as raw * gain without the offset (as ResMed's own files
// allow) reads it right.
//
// The recording field carries "SRN=<serial>" the way the machine writes it, so
// parseDeviceInfo() reads the machine's serial from a streamed file as from a
// card's.
//
// writeResMedSTRRecord() writes one day of an STR into the layout of an STR
// the same machine wrote, so a day the machine reported another way (its
// Bluetooth summary) can sit among the days its card carried.
//
#include "cpapdash/parser/WallClock.h"

#include <cstddef>
#include <cstdint>
#include <string>
#include <utility>
#include <vector>

namespace cpapdash::parser {

/// One signal to write: its header fields and its physical samples.
struct EDFWriteSignal {
    std::string label;                 // up to 16 characters
    std::string phys_dim;              // up to 8
    double      phys_min = -1.0;
    double      phys_max = 1.0;
    int         dig_min  = -32768;
    int         dig_max  = 32767;
    int         samples_per_record = 1;
    std::vector<double> samples;       // physical values; clamped to [phys_min, phys_max]
    // A NaN sample is written as this digital value when set (it may lie
    // outside [dig_min, dig_max]: a ResMed's SAD writes -1 under a digital
    // minimum of 0 for a second with no reading, and OSCAR reads -1 as null).
    // Unset, a NaN is written as physical 0.
    bool        has_null_digital = false;
    int         null_digital     = -1;
};

// WallClock, the machine's own time a file is stamped with, is in WallClock.h.

struct EDFWriteSpec {
    std::string patient   = "X X X X";   // up to 80
    std::string recording;               // up to 80: resmedRecordingField() for a ResMed layout
    WallClock   start;
    double      record_duration = 1.0;   // seconds per data record
    std::vector<EDFWriteSignal> signals;
};

/// Lay out the file. The record count is the fewest records any signal's
/// samples reach, a last part-filled record included (hms-cpap #212: 273
/// samples in 25-sample records are 11 records, not 10 with 23 dropped). In
/// that last record each signal's missing samples are written as the no-data
/// marker, int16 -32768 (0x8000), which this library's readers take as no
/// sample (EDFFile::dataSamples): the file's samples read back exactly, and
/// the time it holds is what they cover. Nothing is invented in their place.
/// The marker means nothing only below a signal's digital minimum, so a
/// signal whose digital range takes in -32768 reaches whole records only,
/// and its trailing samples are dropped, as they always were. Empty when
/// there is no signal or no record.
std::vector<uint8_t> writeEDF(const EDFWriteSpec& spec);

/// "Startdate 17-OCT-2026 X X X SRN=<serial> MID=<model> VID=<vid>", the
/// recording field a ResMed writes (MID and VID left out when 0).
std::string resmedRecordingField(const WallClock& start, const std::string& serial,
                                 int model_id = 0, int vid = 0);

/// "20261017_062013_BRP.edf": the name a ResMed gives the file, from the
/// machine's wall clock; kind is "BRP", "PLD", "SAD", "EVE" or "CSL".
std::string resmedFileName(const WallClock& start, const std::string& kind);

/// A streamed night's breathing, 25 Hz each. Flow is given in L/min and
/// written in L/s, as the card has it. The two vectors are trimmed to the
/// shorter.
struct StreamedBRP {
    WallClock   start;
    std::string serial;
    std::vector<double> flow_lpm;       // L/min
    std::vector<double> press_cmh2o;    // cmH2O
};
std::vector<uint8_t> writeResMedBRP(const StreamedBRP& brp);

/// A streamed night's slow channels, one value per 2 s record, in the units
/// the PLD reader expects. Vectors are trimmed to the shortest non-empty one;
/// an empty vector leaves that signal out of the file.
struct StreamedPLD {
    WallClock   start;
    std::string serial;
    std::vector<double> mask_press_cmh2o;
    std::vector<double> press_cmh2o;        // the therapy (inspiratory) pressure
    std::vector<double> epr_press_cmh2o;    // the expiratory pressure
    std::vector<double> leak_lps;           // L/s
    std::vector<double> resp_rate;          // breaths per minute
    std::vector<double> tidal_volume_l;     // litres
    std::vector<double> minute_vent_lpm;    // L/min
    std::vector<double> target_vent_lpm;    // L/min, an ASV's target (TgtVent.2s); empty: none
    std::vector<double> snore;              // the machine's index
    std::vector<double> flow_limitation;    // 0..1
};
std::vector<uint8_t> writeResMedPLD(const StreamedPLD& pld);

/// A streamed night's oximetry, one value per second in the units the SAD
/// reader expects. A NaN is "no reading" and is written as digital -1, as the
/// machine's own SAD writes it: OSCAR reads -1 as null, and our reader takes
/// it as the sensor absent for that second (never as a value). The
/// shorter vector is padded with NaN to the longer; both empty, no file.
struct StreamedSAD {
    WallClock   start;
    std::string serial;
    std::vector<double> spo2_pct;       // 0..100
    std::vector<double> pulse_bpm;      // beats per minute
};
std::vector<uint8_t> writeResMedSAD(const StreamedSAD& sad);

/// One EDF+ annotation. A ResMed stamps a respiratory event at its END:
/// `onset_s` is when the event finished, seconds from the file's start, and
/// `duration_s` how long it lasted (0 for a marker such as "CSR Start").
struct EDFWriteAnnotation {
    double      onset_s    = 0.0;
    double      duration_s = 0.0;
    std::string text;                  // "Obstructive Apnea", "CSR Start", ...
};

/// The machine's event files (EVE: its scored events; CSL: its Cheyne-Stokes
/// stretches), in the layout an AirSense 11 writes them: EDF+D, two signals,
/// "EDF Annotations" (31 samples, 62 bytes) and "Crc16" (1 sample), records
/// of no duration, ONE annotation per record after the record's own time-
/// keeping TAL, the first record always "Recording starts", and each record's
/// 62 annotation bytes followed by their CRC-16/CCITT-FALSE, little-endian.
/// An annotation whose text does not fit a record is cut to fit.
struct ResMedAnnotationFile {
    WallClock   start;
    std::string serial;
    int         model_id = 0;   // MID= in the recording field, left out when 0
    int         vid      = 0;   // VID=, likewise
    std::vector<EDFWriteAnnotation> annotations;   // in onset order; "Recording starts" is added
};
std::vector<uint8_t> writeResMedAnnotations(const ResMedAnnotationFile& file);

/// One day of a ResMed STR, as a writer fills it. `values` sets one-sample
/// signals by label, each in that signal's own physical unit (Leak.50 in L/s,
/// Duration in minutes, ...). `sessions` sets MaskOn/MaskOff: {on, off} in
/// minutes from the day's start (its noon), in order. A label the layout does
/// not carry is ignored.
struct STRDayValues {
    std::vector<std::pair<std::string, double>> values;
    std::vector<std::pair<double, double>>      sessions;
    bool empty() const { return values.empty() && sessions.empty(); }
};

/// One daily record of an STR (records of 86400 s, one per day), in the layout
/// of `str`: an STR.edf the machine wrote, whose header gives the signals,
/// their ranges and their order (its records are not read). The record starts
/// as `base`, a record of that same layout (the machine's own record of the
/// day), or, when `base` is empty, as the machine's day-off record: every
/// sample -1, the value a ResMed writes for "no data". Then:
///
///   - each value whose label the layout carries is quantised into its
///     signal's digital range as EDFFile::readSignal() scales it back, a value
///     beyond the physical range clamped to it, never wrapped;
///   - when `sessions` is not empty, MaskOn/MaskOff take them in order, as
///     many as the layout has slots for, and every slot after them is -1;
///   - Date (when the layout has one) is `day`, days since 1970-01-01;
///   - Crc16 (when the layout has one) is the CRC-16/CCITT-FALSE of the
///     record's bytes before it, little-endian.
///
/// Anything `values` does not name keeps the base's sample, so nothing is
/// written that the caller did not have. Empty when `str` is not an STR or a
/// non-empty `base` is not one record of its layout.
std::vector<uint8_t> writeResMedSTRRecord(const uint8_t* str, size_t len,
                                          const std::vector<uint8_t>& base, long long day,
                                          const STRDayValues& values);

/// A whole STR for a machine whose own STR was never received, built from
/// what is held of its nights. The layout is an AirSense 10's (81
/// signals, the labels, units, ranges and samples per record the machine's own
/// header carries, 198-byte daily records starting at noon). One record per
/// day from `first_day` to `last_day` (days since 1970-01-01, inclusive): a day
/// in `days` is written with writeResMedSTRRecord() from its values, every
/// other day as the machine writes a day it was not used (every sample -1, the
/// Date, the Crc16). The recording field names the machine (SRN, MID, VID) as
/// its card would. A day outside the range is ignored. Empty when the range is
/// empty or the serial is.
struct ResMedSTRDay {
    long long    day = 0;     // days since 1970-01-01
    STRDayValues values;
};
struct ResMedSTRFile {
    std::string serial;
    int         model_id = 36;   // MID=; an AirSense 10 AutoSet is 36
    int         vid      = 39;   // VID=
    long long   first_day = 0;
    long long   last_day  = -1;
    std::vector<ResMedSTRDay> days;
};
std::vector<uint8_t> writeResMedAirSense10STR(const ResMedSTRFile& file);

}  // namespace cpapdash::parser
