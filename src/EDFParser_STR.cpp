#include "cpapdash/parser/EDFParser.h"
#include "cpapdash/parser/TherapyProfile.h"
#include "cpapdash/parser/WallClock.h"
#include <algorithm>
#include <iostream>
#include <cmath>

namespace cpapdash::parser {

std::vector<STRDailyRecord> EDFParser::parseSTRFile(
    const std::string& filepath,
    const std::string& device_id) {

    EDFFile edf;
    if (!edf.open(filepath)) {
        std::cerr << "STR: Failed to open " << filepath << std::endl;
        return {};
    }

    return parseSTRInternal(edf, device_id);
}

std::vector<STRDailyRecord> EDFParser::parseSTRFromBuffer(
    const uint8_t* data, size_t len,
    const std::string& device_id) {

    EDFFile edf;
    if (!edf.open(data, len)) {
        std::cerr << "STR: Failed to parse buffer" << std::endl;
        return {};
    }

    return parseSTRInternal(edf, device_id);
}

std::vector<STRDailyRecord> EDFParser::parseSTRInternal(
    EDFFile& edf,
    const std::string& device_id) {

    std::vector<STRDailyRecord> records;

    if (static_cast<int>(edf.record_duration) != 86400) {
        std::cerr << "STR: Unexpected record_duration=" << edf.record_duration
                  << " (expected 86400)" << std::endl;
        return records;
    }

    // Helper: read signal into vector, return empty on failure
    auto readSig = [&](const std::string& label) -> std::vector<double> {
        int idx = edf.findSignalExact(label);
        if (idx < 0) return {};
        std::vector<double> data;
        edf.readSignal(idx, data);
        return data;
    };

    // SDD-064: establish the machine FAMILY from the signal set before reading any
    // setting, because the mode enum means different things in different families
    // and the model code cannot separate them (an AirSense and an AirCurve both
    // report MID=46). A machine only writes the settings its family has.
    auto hasPrefix = [&](const std::string& prefix) {
        for (const auto& s : edf.signals)
            if (s.label.rfind(prefix, 0) == 0) return true;
        return false;
    };
    STRDailyRecord::Family family = STRDailyRecord::Family::Unknown;
    if (hasPrefix("S.AV.") || hasPrefix("S.AA."))      family = STRDailyRecord::Family::Asv;
    else if (hasPrefix("S.VA.") || hasPrefix("S.S."))  family = STRDailyRecord::Family::BiLevel;
    else if (hasPrefix("S.AS."))                       family = STRDailyRecord::Family::AutoSet;
    else if (hasPrefix("S.C."))                        family = STRDailyRecord::Family::Cpap;

    // Bi-level settings. Read UNCONDITIONALLY rather than gated on a mode number:
    // the whole defect was trusting the mode to decide which settings exist. A
    // machine that does not have these simply has no such signals and readSig
    // returns empty.
    auto bl_max_ipap_data = readSig("S.VA.MaxIPAP");
    auto bl_min_epap_data = readSig("S.VA.MinEPAP");
    auto bl_ps_data       = readSig("S.VA.PS");
    auto bl_ipap_data     = readSig("S.S.IPAP");
    auto bl_epap_data     = readSig("S.S.EPAP");

    // Read all signals we care about
    auto duration_data     = readSig("Duration");
    auto patient_hours_data = readSig("PatientHours");
    auto mask_events_data  = readSig("MaskEvents");
    auto ahi_data          = readSig("AHI");
    auto hi_data           = readSig("HI");
    auto ai_data           = readSig("AI");
    auto oai_data          = readSig("OAI");
    auto cai_data          = readSig("CAI");
    auto uai_data          = readSig("UAI");
    auto rin_data          = readSig("RIN");
    auto csr_data          = readSig("CSR");

    auto blow_press_95_data = readSig("BlowPress.95");
    auto blow_press_5_data  = readSig("BlowPress.5");
    auto mask_press_50_data = readSig("MaskPress.50");
    auto mask_press_95_data = readSig("MaskPress.95");
    auto mask_press_max_data = readSig("MaskPress.Max");

    auto leak_50_data  = readSig("Leak.50");
    auto leak_95_data  = readSig("Leak.95");
    auto leak_70_data  = readSig("Leak.70");
    auto leak_max_data = readSig("Leak.Max");

    auto spo2_50_data  = readSig("SpO2.50");
    auto spo2_95_data  = readSig("SpO2.95");
    auto spo2_max_data = readSig("SpO2.Max");

    auto resp_rate_50_data  = readSig("RespRate.50");
    auto resp_rate_95_data  = readSig("RespRate.95");
    auto resp_rate_max_data = readSig("RespRate.Max");
    auto tid_vol_50_data    = readSig("TidVol.50");
    auto tid_vol_95_data    = readSig("TidVol.95");
    auto tid_vol_max_data   = readSig("TidVol.Max");
    auto min_vent_50_data   = readSig("MinVent.50");
    auto min_vent_95_data   = readSig("MinVent.95");
    auto min_vent_max_data  = readSig("MinVent.Max");

    auto mode_data          = readSig("Mode");
    auto epr_level_data     = readSig("S.EPR.Level");
    auto press_setting_data = readSig("S.C.Press");
    // AutoSet limits. An AirSense 10 writes them as S.AS.*; an AirSense 11 keeps
    // only S.AS.Comfort under that prefix and writes its limits as S.A.* (every
    // AirSense 11 layout seen, card and Bluetooth-rebuilt, platform SDD-055 D13).
    // S.AFH.* (AutoSet for Her) is NOT read: no card has shown the STR Mode code
    // for AutoSet for Her, so which profile is in force would be a guess.
    auto max_press_data     = readSig("S.AS.MaxPress");
    auto min_press_data     = readSig("S.AS.MinPress");
    if (max_press_data.empty()) max_press_data = readSig("S.A.MaxPress");
    if (min_press_data.empty()) min_press_data = readSig("S.A.MinPress");

    auto fault_device_data = readSig("Fault.Device");
    auto fault_alarm_data  = readSig("Fault.Alarm");

    // ASV settings (Mode=7: ASV Fixed EPAP, Mode=8: ASV Variable EPAP)
    auto asv_start_press_data = readSig("S.AV.StartPress");
    auto asv_epap_data        = readSig("S.AV.EPAP");
    auto asv_max_ps_data      = readSig("S.AV.MaxPS");
    auto asv_min_ps_data      = readSig("S.AV.MinPS");

    // ASVAuto settings (Mode=8 only)
    auto asvauto_min_epap_data = readSig("S.AA.MinEPAP");
    auto asvauto_max_epap_data = readSig("S.AA.MaxEPAP");

    // Target percentiles (ASV daily targets)
    auto tgt_ipap_50_data  = readSig("TgtIPAP.50");
    auto tgt_ipap_95_data  = readSig("TgtIPAP.95");
    auto tgt_ipap_max_data = readSig("TgtIPAP.Max");
    auto tgt_epap_50_data  = readSig("TgtEPAP.50");
    auto tgt_epap_95_data  = readSig("TgtEPAP.95");
    auto tgt_epap_max_data = readSig("TgtEPAP.Max");
    auto tgt_vent_50_data  = readSig("TgtVent.50");
    auto tgt_vent_95_data  = readSig("TgtVent.95");
    auto tgt_vent_max_data = readSig("TgtVent.Max");

    // MaskOn/MaskOff carry several slots per record: 10 on an AirSense 10, 20
    // on an AirSense 11. The count is the signal header's, never assumed: a
    // fixed 10 read an AirSense 11's second day from the first day's slots.
    int mask_on_idx  = edf.findSignalExact("MaskOn");
    int mask_off_idx = edf.findSignalExact("MaskOff");
    std::vector<double> mask_on_data, mask_off_data;
    if (mask_on_idx >= 0)  edf.readSignal(mask_on_idx, mask_on_data);
    if (mask_off_idx >= 0) edf.readSignal(mask_off_idx, mask_off_data);
    const int mask_slots =
        (mask_on_idx >= 0 && mask_off_idx >= 0)
            ? std::min(edf.signals[mask_on_idx].samples_per_record,
                       edf.signals[mask_off_idx].samples_per_record)
            : 0;
    const int mask_stride_on  = mask_on_idx >= 0 ? edf.signals[mask_on_idx].samples_per_record : 0;
    const int mask_stride_off = mask_off_idx >= 0 ? edf.signals[mask_off_idx].samples_per_record : 0;

    // Helper: safe index access for 1-sample-per-record signals
    auto val = [](const std::vector<double>& v, int i) -> double {
        return (i >= 0 && static_cast<size_t>(i) < v.size()) ? v[i] : 0.0;
    };

    // Platform SDD-055 D14: every setting signal ("S.*", and "Mode"), kept under
    // its own label so no setting is dropped for want of a field. One sample per
    // day, like the rest of the STR.
    std::vector<std::pair<std::string, std::vector<double>>> setting_signals;
    for (size_t i = 0; i < edf.signals.size(); ++i) {
        const std::string& label = edf.signals[i].label;
        if (label.rfind("S.", 0) != 0 && label != "Mode") continue;
        if (edf.signals[i].samples_per_record != 1) continue;
        std::vector<double> data;
        edf.readSignal(static_cast<int>(i), data);
        if (!data.empty()) setting_signals.emplace_back(label, std::move(data));
    }

    // Use calendar arithmetic to compute each day's noon (handles DST correctly)
    auto computeNoonForDay = [&edf](int day_offset) -> std::chrono::system_clock::time_point {
        std::tm t = {};
        t.tm_year = edf.start_year - 1900;
        t.tm_mon  = edf.start_month - 1;
        t.tm_mday = edf.start_day + day_offset;  // mktime normalizes overflow
        t.tm_hour = edf.start_hour;
        t.tm_min  = edf.start_minute;
        t.tm_sec  = edf.start_second;
        t.tm_isdst = -1;
        // A label normalises the day the same way (SDD-013).
        return std::chrono::system_clock::from_time_t(wallClockToTimeT(t));
    };

    for (int rec = 0; rec < edf.actual_records; ++rec) {
        double dur = val(duration_data, rec);
        if (dur <= 0) continue;  // no therapy this day

        STRDailyRecord r;
        r.device_id = device_id;
        r.record_date = computeNoonForDay(rec);
        r.duration_minutes = dur;
        r.patient_hours = val(patient_hours_data, rec);
        r.mask_events = static_cast<int>(val(mask_events_data, rec));

        // Official indices
        r.ahi = val(ahi_data, rec);
        r.hi  = val(hi_data, rec);
        r.ai  = val(ai_data, rec);
        r.oai = val(oai_data, rec);
        r.cai = val(cai_data, rec);
        r.uai = val(uai_data, rec);
        r.rin = val(rin_data, rec);
        r.csr = val(csr_data, rec);

        // Pressure
        r.blow_press_95 = val(blow_press_95_data, rec);
        r.blow_press_5  = val(blow_press_5_data, rec);
        r.mask_press_50  = val(mask_press_50_data, rec);
        r.mask_press_95  = val(mask_press_95_data, rec);
        r.mask_press_max = val(mask_press_max_data, rec);

        // Leak -- EDF stores L/s, convert to L/min
        r.leak_50  = val(leak_50_data, rec) * 60.0;
        r.leak_95  = val(leak_95_data, rec) * 60.0;
        r.leak_70  = val(leak_70_data, rec) * 60.0;
        r.leak_max = val(leak_max_data, rec) * 60.0;

        // SpO2 -- -1 means no oximeter data
        double sp50 = val(spo2_50_data, rec);
        double sp95 = val(spo2_95_data, rec);
        double spmax = val(spo2_max_data, rec);
        r.spo2_50  = (sp50 > 0) ? sp50 : 0;
        r.spo2_95  = (sp95 > 0) ? sp95 : 0;
        r.spo2_max = (spmax > 0) ? spmax : 0;

        // Respiratory
        r.resp_rate_50  = val(resp_rate_50_data, rec);
        r.resp_rate_95  = val(resp_rate_95_data, rec);
        r.resp_rate_max = val(resp_rate_max_data, rec);
        r.tid_vol_50    = val(tid_vol_50_data, rec);
        r.tid_vol_95    = val(tid_vol_95_data, rec);
        r.tid_vol_max   = val(tid_vol_max_data, rec);
        r.min_vent_50   = val(min_vent_50_data, rec);
        r.min_vent_95   = val(min_vent_95_data, rec);
        r.min_vent_max  = val(min_vent_max_data, rec);

        // Settings
        r.mode             = static_cast<int>(val(mode_data, rec));
        r.epr_level        = val(epr_level_data, rec);
        r.pressure_setting = val(press_setting_data, rec);
        r.max_pressure     = val(max_press_data, rec);
        r.min_pressure     = val(min_press_data, rec);

        // Every setting the machine wrote for this day, by its own label (D14).
        // Below 0 is the STR's "not set" and stays out.
        for (const auto& [label, data] : setting_signals) {
            if (static_cast<size_t>(rec) >= data.size()) continue;
            const double v = data[static_cast<size_t>(rec)];
            if (v >= 0) r.settings[label] = v;
        }

        // SDD-064. The family comes from the signal set, so it is the same for every
        // day in the file -- a machine does not change what it is overnight.
        // `mode` is left EXACTLY as the machine reported it: rewriting the number
        // would silently change what every previously stored row means. Consumers
        // read the number THROUGH the family instead.
        r.family = family;

        // Bi-level pressures. Only a bi-level writes these, so on any other machine
        // the signals are absent and these stay empty. Zero means "not set" the same
        // way it does for the ASV block below.
        {
            auto optVal = [&val](const std::vector<double>& v, int i) -> std::optional<double> {
                double d = val(v, i);
                return (d > 0) ? std::optional<double>(d) : std::nullopt;
            };
            r.bl_max_ipap = optVal(bl_max_ipap_data, rec);
            r.bl_min_epap = optVal(bl_min_epap_data, rec);
            r.bl_ps       = optVal(bl_ps_data, rec);
            r.bl_ipap     = optVal(bl_ipap_data, rec);
            r.bl_epap     = optVal(bl_epap_data, rec);
        }

        // Faults
        r.fault_device = static_cast<int>(val(fault_device_data, rec));
        r.fault_alarm  = static_cast<int>(val(fault_alarm_data, rec));

        // ASV settings (only populated for ASV modes 7/8)
        if (r.mode == 7 || r.mode == 8) {
            auto optVal = [&val](const std::vector<double>& v, int i) -> std::optional<double> {
                double d = val(v, i);
                return (d > 0) ? std::optional<double>(d) : std::nullopt;
            };

            r.asv_start_press = optVal(asv_start_press_data, rec);
            r.asv_epap        = optVal(asv_epap_data, rec);
            r.asv_max_ps      = optVal(asv_max_ps_data, rec);
            r.asv_min_ps      = optVal(asv_min_ps_data, rec);

            // ASVAuto (Mode=8 only)
            if (r.mode == 8) {
                r.asvauto_min_epap = optVal(asvauto_min_epap_data, rec);
                r.asvauto_max_epap = optVal(asvauto_max_epap_data, rec);
            }
        }

        // Target percentiles. Read whenever the card wrote them, like the
        // bi-level settings above, NOT only in the ASV modes: an AirCurve 10
        // VAuto writes TgtIPAP/TgtEPAP under Mode 6 (hms-cpap #33, a real card
        // 2026-09-15), and gating them on 7/8 dropped them. A machine without
        // the signals gets empty values, as before.
        {
            auto optVal = [&val](const std::vector<double>& v, int i) -> std::optional<double> {
                double d = val(v, i);
                return (d > 0) ? std::optional<double>(d) : std::nullopt;
            };
            r.tgt_ipap_50  = optVal(tgt_ipap_50_data, rec);
            r.tgt_ipap_95  = optVal(tgt_ipap_95_data, rec);
            r.tgt_ipap_max = optVal(tgt_ipap_max_data, rec);
            r.tgt_epap_50  = optVal(tgt_epap_50_data, rec);
            r.tgt_epap_95  = optVal(tgt_epap_95_data, rec);
            r.tgt_epap_max = optVal(tgt_epap_max_data, rec);
            r.tgt_vent_50  = optVal(tgt_vent_50_data, rec);
            r.tgt_vent_95  = optVal(tgt_vent_95_data, rec);
            r.tgt_vent_max = optVal(tgt_vent_max_data, rec);
        }

        // AirCurve parity: an AirCurve writes every therapy's profile on every
        // day, so the pressures above are all of them. Where the day's Mode
        // names its therapy on a card that has been seen (TherapyProfile.h),
        // the day keeps that therapy's pressures only; any other Mode keeps
        // what the labels gave.
        applyTherapySettings(r, family, therapyOfStrMode(family, r.mode, r.settings), r.settings);

        // MaskOn/MaskOff -- the header's slots per record, values are minutes since noon
        if (!mask_on_data.empty() && !mask_off_data.empty()) {
            for (int slot = 0; slot < mask_slots; ++slot) {
                const size_t on_idx  = static_cast<size_t>(rec) * mask_stride_on + slot;
                const size_t off_idx = static_cast<size_t>(rec) * mask_stride_off + slot;
                if (on_idx >= mask_on_data.size() || off_idx >= mask_off_data.size()) break;

                double on_min  = mask_on_data[on_idx];
                double off_min = mask_off_data[off_idx];

                // -1 means unused slot
                if (on_min < 0 || off_min < 0) continue;
                // both 0 with valid other = session at noon (unlikely), skip
                if (on_min == 0 && off_min == 0) continue;
                // on == off means zero-length (skip)
                if (on_min == off_min) continue;

                auto on_tp  = r.record_date + std::chrono::seconds(static_cast<int>(on_min * 60));
                auto off_tp = r.record_date + std::chrono::seconds(static_cast<int>(off_min * 60));
                r.mask_pairs.push_back({on_tp, off_tp});
            }
        }

        records.push_back(std::move(r));
    }

    return records;
}

} // namespace cpapdash::parser
