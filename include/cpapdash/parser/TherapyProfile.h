#pragma once

// Which ResMed therapy a day ran in, and that therapy's own pressures.
//
// A ResMed keeps a profile for every therapy it offers and writes them all: an
// AirSense 11's STR carries S.VA.*, S.S.*, S.ST.*, S.T.*, S.AV.* and S.AA.*
// with values even on an AutoSet, and its Bluetooth settings history carries
// every profile in every record. So the labels present say nothing about the
// therapy in force; only the day's Mode (on a card) or the record's active
// profile (over Bluetooth) does, and the day's bi-level and ASV pressures are
// that one therapy's.
//
// THE MODE CODES. The STR's Mode numbers mean different things per family and
// per series (SDD-064), and none is published. Only a code seen on a real card
// is read here:
//
//   AirCurve 11 (S.S.* labels):   4 Spont (S), 8 VAuto
//   AirCurve 10 (S.BL.* labels):  6 VAuto
//   AutoSet (any family):         1
//
// ST, Timed, ASV and ASVAuto have no code seen on a card yet, so a card day in
// any other Mode keeps the pressures its labels gave (the reading before this
// file) and is never named. Over Bluetooth the settings history names the
// active profile by its own mode (AirSense11Settings.h), so every therapy's
// pressures are known there, while its STR Mode stays unwritten until a card
// shows the code.

#include "cpapdash/parser/Models.h"

#include <map>
#include <string>

namespace cpapdash::parser {

enum class ResMedTherapy { Unknown, Cpap, AutoSet, AutoSetForHer, Spont, ST, Timed, VAuto, Asv, AsvAuto };

// The therapy a card day's Mode names, read within the machine's family and
// series (the series from the settings labels the day carries). Unknown for a
// code no card has shown in that family and series.
ResMedTherapy therapyOfStrMode(STRDailyRecord::Family family, int mode,
                               const std::map<std::string, double>& settings);

// The therapy of a profile in the AirSense 11 settings history, by the mode
// code its field 1 carries (1 CPAP, 2 AutoSet, 4 Spont, 5 S/T, 6 Timed,
// 7 VAuto, 8 ASV, 9 ASVAuto, 12 AutoSet for Her). Unknown for any other.
ResMedTherapy therapyOfSpoolMode(int spool_mode);

// The STR Mode code of a therapy on an AirSense/AirCurve 11, when a card has
// shown it; -1 when none has.
int strModeOfTherapy(ResMedTherapy therapy);

// The day's bi-level and ASV pressures from the ACTIVE therapy's own labels in
// `settings` (STR labels, a value above 0 is set), in place of whatever the
// labels of every profile filled:
//
//   Spont   bl_ipap S.S.IPAP,  bl_epap S.S.EPAP
//   ST      bl_ipap S.ST.IPAP, bl_epap S.ST.EPAP
//   Timed   bl_ipap S.T.IPAP,  bl_epap S.T.EPAP
//   VAuto   bl_max_ipap S.VA.MaxIPAP, bl_min_epap S.VA.MinEPAP, bl_ps S.VA.PS
//   ASV     bl_epap S.AV.EPAP; asv_epap, asv_min_ps, asv_max_ps, asv_start_press (S.AV.*)
//   ASVAuto bl_min_epap S.AA.MinEPAP; asvauto_min_epap, asvauto_max_epap,
//           asv_min_ps, asv_max_ps, asv_start_press (S.AA.*)
//
// A CPAP or AutoSet machine (family) or therapy has none: all are cleared.
// An Unknown therapy on a bi-level, ASV or unknown family leaves the record as
// it is.
void applyTherapySettings(STRDailyRecord& r, STRDailyRecord::Family family, ResMedTherapy active,
                          const std::map<std::string, double>& settings);

} // namespace cpapdash::parser
