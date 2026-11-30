#ifdef CPAPDASH_WITH_LOWENSTEIN

#include "cpapdash/parser/PrismaParser.h"
#include "cpapdash/parser/EDFFile.h"
#include <iostream>
#include <algorithm>
#include <numeric>
#include <cmath>

namespace cpapdash::parser {

namespace {

constexpr double HPA_TO_CMH2O = 1.0197;
constexpr int SAMPLES_PER_MINUTE = 60;  // 1s record duration

struct SignalData {
    std::vector<double> pressure;
    std::vector<double> resp_flow;
    std::vector<double> leak;
    std::vector<double> breath_freq;
    std::vector<double> breath_vol;
    std::vector<double> minute_vent;
    std::vector<double> ie_ratio;
    std::vector<double> obstruct_level;
    std::vector<double> spo2;
    std::vector<double> heart_rate;
    std::vector<double> epap;
    std::vector<double> ipap;
    std::vector<double> eepap;
    std::vector<double> mask_pressure;
};

// Channel spellings, per quantity, in preference order.
//
// Löwenstein does not use one naming scheme. Two firmwares seen in the wild
// disagree on nearly half the set:
//
//   Prisma (18 ch)  Pressure EEPAPsoll IPAPsoll EPAPsoll RespFlow rAMV
//                   BreathVolume BreathFrequency LeakFlowBreath ObstructLevel
//                   SpO2 HeartFrequency SPRstatus InspExpirRel MV
//                   rMVFluctuation TotalLeakage RSBI
//   SMART max (12)  RespFlow LeakFlowBreath ObstructLevel Pressure CPAPPressure
//                   PressureMeasured FlowFull rRMV SPRStatus IPAP EPAP
//                   rMVFluctuation
//
// Matching is EXACT and confined to this table. It used to fall back to a
// substring search, which is silently dangerous on labels this short: with no
// exact "MV" on a SMART max, `MV` matched **rRMV** — a 0-255 relative
// percentage — and it would have been stored as minute ventilation in L/min.
// A wrong therapy number is worse than a missing one, so an unrecognised
// spelling now yields nothing and a new firmware is added here deliberately.
struct ChannelAliases {
    std::vector<double> SignalData::*field;
    std::vector<const char*> labels;
};

// Read all available signals, by exact label only (see ChannelAliases).
SignalData readChannels(EDFFile& edf) {
    SignalData sig;
    static const ChannelAliases kChannels[] = {
        {&SignalData::pressure,       {"Pressure"}},
        {&SignalData::resp_flow,      {"RespFlow"}},
        {&SignalData::leak,           {"LeakFlowBreath"}},
        {&SignalData::breath_freq,    {"BreathFrequency"}},
        {&SignalData::breath_vol,     {"BreathVolume"}},
        {&SignalData::minute_vent,    {"MV"}},
        {&SignalData::ie_ratio,       {"InspExpirRel"}},
        {&SignalData::obstruct_level, {"ObstructLevel"}},
        {&SignalData::spo2,           {"SpO2"}},
        {&SignalData::heart_rate,     {"HeartFrequency"}},
        // SMART max drops the "soll" (setpoint) suffix.
        {&SignalData::epap,           {"EPAPsoll", "EPAP"}},
        {&SignalData::ipap,           {"IPAPsoll", "IPAP"}},
        {&SignalData::eepap,          {"EEPAPsoll"}},
        // The pressure actually measured at the mask, as opposed to the
        // setpoint. Only SMART max reports it, and it was going unread while
        // avg_mask_pressure sat empty (hms-cpap issue 15).
        {&SignalData::mask_pressure,  {"PressureMeasured"}},
    };
    for (const auto& ch : kChannels) {
        for (const char* label : ch.labels) {
            int idx = edf.findSignalExact(label);
            if (idx >= 0) { edf.readSignal(idx, sig.*(ch.field)); break; }
        }
    }
    return sig;
}

// The minutes holding records [from_record, num_records) and the vitals of
// those records. Minutes are aligned to the recording start: the first one
// begins at the start of the minute `from_record` falls in, so a minute read
// across two calls is the same minute the whole-file read makes. The whole-file
// read is from_record 0.
void aggregateRecords(EDFFile& edf, const SignalData& sig,
                      std::chrono::system_clock::time_point start, int from_record,
                      std::vector<BreathingSummary>& minutes,
                      std::vector<VitalSample>& vitals) {
    // Aggregate into per-minute BreathingSummary
    // Most signals are 1 sample/second (except Pressure at 5/s and RespFlow at 10/s)
    // Use the lowest-rate signals for minute boundaries
    int num_records = edf.actual_records;
    int num_minutes = (num_records + SAMPLES_PER_MINUTE - 1) / SAMPLES_PER_MINUTE;

    for (int m = std::max(0, from_record) / SAMPLES_PER_MINUTE; m < num_minutes; ++m) {
        int rec_start = m * SAMPLES_PER_MINUTE;
        int rec_end = std::min(rec_start + SAMPLES_PER_MINUTE, num_records);
        if (rec_start >= rec_end) break;

        auto ts = start + std::chrono::seconds(rec_start);
        BreathingSummary bs(ts);

        // Pressure (may be at higher sample rate - use per-record values)
        if (!sig.pressure.empty()) {
            int pressure_spr = 1;
            int pidx = edf.findSignalExact("Pressure");
            if (pidx < 0) pidx = edf.findSignal("Pressure");
            if (pidx >= 0) pressure_spr = edf.signals[pidx].samples_per_record;

            int ps = rec_start * pressure_spr;
            int pe = std::min(rec_end * pressure_spr, static_cast<int>(sig.pressure.size()));
            if (ps < pe) {
                double sum = 0, mn = 1e9, mx = -1e9;
                for (int i = ps; i < pe; ++i) {
                    double v = sig.pressure[i] * HPA_TO_CMH2O;
                    sum += v;
                    mn = std::min(mn, v);
                    mx = std::max(mx, v);
                }
                bs.avg_pressure = sum / (pe - ps);
                bs.min_pressure = mn;
                bs.max_pressure = mx;
            }
        }

        // Flow (may be at higher sample rate)
        if (!sig.resp_flow.empty()) {
            int flow_spr = 1;
            int fidx = edf.findSignalExact("RespFlow");
            if (fidx < 0) fidx = edf.findSignal("RespFlow");
            if (fidx >= 0) flow_spr = edf.signals[fidx].samples_per_record;

            int fs = rec_start * flow_spr;
            int fe = std::min(rec_end * flow_spr, static_cast<int>(sig.resp_flow.size()));
            if (fs < fe) {
                double sum = 0, mn = 1e9, mx = -1e9;
                for (int i = fs; i < fe; ++i) {
                    sum += sig.resp_flow[i];
                    mn = std::min(mn, sig.resp_flow[i]);
                    mx = std::max(mx, sig.resp_flow[i]);
                }
                bs.avg_flow_rate = sum / (fe - fs);
                bs.min_flow_rate = mn;
                bs.max_flow_rate = mx;
            }
        }

        // 1-sample-per-record signals: simple average over the minute
        auto avgRange = [](const std::vector<double>& v, int s, int e) -> std::optional<double> {
            if (v.empty() || s >= static_cast<int>(v.size())) return std::nullopt;
            e = std::min(e, static_cast<int>(v.size()));
            if (s >= e) return std::nullopt;
            double sum = 0;
            int count = 0;
            for (int i = s; i < e; ++i) {
                if (v[i] != 0) { sum += v[i]; ++count; }
            }
            return count > 0 ? std::optional<double>(sum / count) : std::nullopt;
        };

        bs.leak_rate = avgRange(sig.leak, rec_start, rec_end);
        bs.respiratory_rate = avgRange(sig.breath_freq, rec_start, rec_end);
        bs.tidal_volume = avgRange(sig.breath_vol, rec_start, rec_end);
        bs.minute_ventilation = avgRange(sig.minute_vent, rec_start, rec_end);
        bs.ie_ratio = avgRange(sig.ie_ratio, rec_start, rec_end);

        // Obstruction level: 0-100% -> 0-1 score
        auto ol = avgRange(sig.obstruct_level, rec_start, rec_end);
        if (ol) bs.flow_limitation = *ol / 100.0;

        // EPAP as mask/epr pressure
        auto ep = avgRange(sig.epap, rec_start, rec_end);
        if (ep) bs.epr_pressure = *ep * HPA_TO_CMH2O;

        // Measured mask pressure. Carried at the same multi-sample-per-record
        // rate as Pressure, so index it by its own rate rather than by record.
        if (!sig.mask_pressure.empty()) {
            int mp_spr = 1;
            int midx = edf.findSignalExact("PressureMeasured");
            if (midx >= 0) mp_spr = edf.signals[midx].samples_per_record;

            int ms = rec_start * mp_spr;
            int me = std::min(rec_end * mp_spr,
                              static_cast<int>(sig.mask_pressure.size()));
            double sum = 0;
            int n = 0;
            for (int i = ms; i < me; ++i) {
                if (sig.mask_pressure[i] != 0) { sum += sig.mask_pressure[i]; ++n; }
            }
            if (n > 0) bs.mask_pressure = (sum / n) * HPA_TO_CMH2O;
        }

        minutes.push_back(std::move(bs));
    }

    // Vitals: SpO2 and HeartFrequency at 1 sample/second -> per-second VitalSamples
    if (!sig.spo2.empty() || !sig.heart_rate.empty()) {
        int n = std::max(sig.spo2.size(), sig.heart_rate.size());
        for (int i = std::max(0, from_record); i < n; ++i) {
            auto ts = start + std::chrono::seconds(i);
            VitalSample vs(ts);
            if (i < static_cast<int>(sig.spo2.size()) && sig.spo2[i] > 0) {
                vs.spo2 = sig.spo2[i];
            }
            if (i < static_cast<int>(sig.heart_rate.size()) && sig.heart_rate[i] > 0) {
                vs.heart_rate = static_cast<int>(sig.heart_rate[i]);
            }
            if (vs.spo2 || vs.heart_rate) {
                vitals.push_back(std::move(vs));
            }
        }
    }
}

} // anonymous namespace

bool PrismaParser::parseSignalWmedf(const std::string& filepath, ParsedSession& session) {
    EDFFile edf;
    if (!edf.open(filepath)) {
        std::cerr << "PrismaParser: cannot open WMEDF: " << filepath << std::endl;
        return false;
    }

    session.session_start = edf.getStartTime();
    session.data_records = edf.actual_records;

    if (edf.record_duration > 0 && edf.actual_records > 0) {
        int total_seconds = static_cast<int>(edf.actual_records * edf.record_duration);
        session.duration_seconds = total_seconds;
        session.session_end = *session.session_start +
            std::chrono::seconds(total_seconds);
    }

    const SignalData sig = readChannels(edf);
    aggregateRecords(edf, sig, *session.session_start, 0, session.breathing_summary,
                     session.vitals);
    return true;
}

// ── parseSignalTail (ingest SDD-064 §3.2) ───────────────────────────────────

std::optional<PrismaSignalTail> PrismaParser::parseSignalTail(const uint8_t* data, size_t size,
                                                              long long from_record) {
    EDFFile edf;
    if (!data || !edf.open(data, size) || edf.record_size_bytes <= 0) return std::nullopt;

    PrismaSignalTail out;
    out.header_bytes   = edf.header_bytes;
    out.record_bytes   = edf.record_size_bytes;
    out.record_seconds = edf.record_duration;
    out.start          = edf.getStartTime();
    out.records        = edf.actual_records;
    if (from_record < 0) from_record = 0;
    if (from_record > out.records) {
        out.restarted = true;
        from_record   = 0;
    }
    out.first_record = (from_record / SAMPLES_PER_MINUTE) * SAMPLES_PER_MINUTE;

    const SignalData sig = readChannels(edf);
    aggregateRecords(edf, sig, out.start, static_cast<int>(from_record), out.minutes, out.vitals);
    for (std::size_t i = 0; i < out.minutes.size(); ++i) {
        const long long minute_end = out.first_record + static_cast<long long>(i + 1) * SAMPLES_PER_MINUTE;
        if (minute_end <= out.records) ++out.complete_minutes;
    }
    return out;
}

} // namespace cpapdash::parser

#endif // CPAPDASH_WITH_LOWENSTEIN
