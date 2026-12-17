#include "cpapdash/parser/EDFWriter.h"

#include "cpapdash/parser/EDFFile.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>

namespace cpapdash::parser {

namespace {

// A header field: the text, space-padded to its width, never longer.
void putField(std::vector<uint8_t>& out, const std::string& text, size_t width) {
    const size_t n = std::min(text.size(), width);
    out.insert(out.end(), text.begin(), text.begin() + static_cast<long>(n));
    out.insert(out.end(), width - n, static_cast<uint8_t>(' '));
}

std::string numberField(double v) {
    char buf[32];
    // Whole numbers print without a point, as EDF writers do; others with as
    // many decimals as fit the field, trimmed of trailing zeros.
    if (std::fabs(v - std::round(v)) < 1e-9) {
        std::snprintf(buf, sizeof(buf), "%.0f", v);
    } else {
        std::snprintf(buf, sizeof(buf), "%.6g", v);
    }
    return buf;
}

std::string intField(long long v) {
    char buf[32];
    std::snprintf(buf, sizeof(buf), "%lld", v);
    return buf;
}

std::string two(int v) {
    char buf[8];
    std::snprintf(buf, sizeof(buf), "%02d", v);
    return buf;
}

const char* const kMonths[] = {"JAN", "FEB", "MAR", "APR", "MAY", "JUN",
                               "JUL", "AUG", "SEP", "OCT", "NOV", "DEC"};

// The no-data marker: int16 -32768. It means nothing only below a signal's
// digital minimum (EDFFile::dataSamples); where the range takes it in, it
// would read as a value.
constexpr long kNoDataMarker = -32768;

// The records a signal's samples reach: a last part-filled one included when
// the signal can carry the marker for the samples it lacks, else only whole
// ones, as before.
size_t recordsReached(const EDFWriteSignal& s) {
    if (s.samples_per_record <= 0) return 0;
    const auto per = static_cast<size_t>(s.samples_per_record);
    const bool can_pad = std::min(s.dig_min, s.dig_max) > kNoDataMarker;
    return can_pad ? (s.samples.size() + per - 1) / per : s.samples.size() / per;
}

}  // namespace

std::vector<uint8_t> writeEDF(const EDFWriteSpec& spec) {
    std::vector<uint8_t> out;
    if (spec.signals.empty() || spec.record_duration <= 0) return out;
    size_t records = SIZE_MAX;
    for (const auto& s : spec.signals) records = std::min(records, recordsReached(s));
    if (records == 0 || records == SIZE_MAX) return out;

    const size_t ns           = spec.signals.size();
    const size_t header_bytes = 256 + 256 * ns;
    out.reserve(header_bytes);

    // ── main header (256) ──
    putField(out, "0", 8);
    putField(out, spec.patient, 80);
    putField(out, spec.recording, 80);
    putField(out, two(spec.start.day) + "." + two(spec.start.month) + "." + two(spec.start.year % 100), 8);
    putField(out, two(spec.start.hour) + "." + two(spec.start.minute) + "." + two(spec.start.second), 8);
    putField(out, intField(static_cast<long long>(header_bytes)), 8);
    putField(out, "", 44);                       // plain EDF, as a ResMed's files are
    putField(out, intField(static_cast<long long>(records)), 8);
    putField(out, numberField(spec.record_duration), 8);
    putField(out, intField(static_cast<long long>(ns)), 4);

    // ── signal headers (256 each, field by field across all signals) ──
    for (const auto& s : spec.signals) putField(out, s.label, 16);
    for (size_t i = 0; i < ns; i++) putField(out, "", 80);          // transducer
    for (const auto& s : spec.signals) putField(out, s.phys_dim, 8);
    for (const auto& s : spec.signals) putField(out, numberField(s.phys_min), 8);
    for (const auto& s : spec.signals) putField(out, numberField(s.phys_max), 8);
    for (const auto& s : spec.signals) putField(out, intField(s.dig_min), 8);
    for (const auto& s : spec.signals) putField(out, intField(s.dig_max), 8);
    for (size_t i = 0; i < ns; i++) putField(out, "", 80);          // prefiltering
    for (const auto& s : spec.signals) putField(out, intField(s.samples_per_record), 8);
    for (size_t i = 0; i < ns; i++) putField(out, "", 32);          // reserved

    // ── data records: for each record, each signal's samples, int16 LE ──
    for (size_t r = 0; r < records; r++) {
        for (const auto& s : spec.signals) {
            const double span_phys = s.phys_max - s.phys_min;
            const double span_dig  = static_cast<double>(s.dig_max - s.dig_min);
            const size_t base      = r * static_cast<size_t>(s.samples_per_record);
            for (int k = 0; k < s.samples_per_record; k++) {
                const size_t i = base + static_cast<size_t>(k);
                long d = s.dig_min;
                double v = i < s.samples.size() ? s.samples[i] : 0.0;
                if (i >= s.samples.size()) {
                    d = kNoDataMarker;                                    // past its samples: no data
                } else if (!(v == v) && s.has_null_digital) {
                    d = s.null_digital;                                   // the machine's null, unscaled
                } else {
                    if (!(v == v)) v = 0.0;                               // NaN reads as zero
                    v = std::clamp(v, s.phys_min, s.phys_max);
                    if (span_phys > 0 && span_dig > 0)
                        d = std::lround(s.dig_min + (v - s.phys_min) * span_dig / span_phys);
                    d = std::clamp(d, static_cast<long>(s.dig_min), static_cast<long>(s.dig_max));
                }
                const auto u = static_cast<uint16_t>(static_cast<int16_t>(d));
                out.push_back(static_cast<uint8_t>(u & 0xFF));
                out.push_back(static_cast<uint8_t>(u >> 8));
            }
        }
    }
    return out;
}

std::string resmedRecordingField(const WallClock& start, const std::string& serial,
                                 int model_id, int vid) {
    const int m = std::clamp(start.month, 1, 12);
    std::string s = "Startdate " + two(start.day) + "-" + kMonths[m - 1] + "-" +
                    intField(start.year) + " X X X";
    if (!serial.empty()) s += " SRN=" + serial;
    if (model_id > 0) s += " MID=" + intField(model_id);
    if (vid > 0) s += " VID=" + intField(vid);
    return s;
}

std::string resmedFileName(const WallClock& start, const std::string& kind) {
    char buf[48];
    std::snprintf(buf, sizeof(buf), "%04d%02d%02d_%02d%02d%02d_%s.edf", start.year, start.month,
                  start.day, start.hour, start.minute, start.second, kind.c_str());
    return buf;
}

namespace {

// A signal in a ResMed file's own scale: its physical range over a digital
// range that puts physical zero at digital zero, as the machine's card files
// do, so a reader that takes raw * gain without the offset reads the value.
EDFWriteSignal cardSignal(const char* label, const char* dim, double lo, double hi, int dig_lo,
                          int dig_hi, int per_record) {
    EDFWriteSignal s;
    s.label              = label;
    s.phys_dim           = dim;
    s.phys_min           = lo;
    s.phys_max           = hi;
    s.dig_min            = dig_lo;
    s.dig_max            = dig_hi;
    s.samples_per_record = per_record;
    return s;
}

}  // namespace

std::vector<uint8_t> writeResMedBRP(const StreamedBRP& brp) {
    const size_t n = std::min(brp.flow_lpm.size(), brp.press_cmh2o.size());
    EDFWriteSpec spec;
    spec.recording       = resmedRecordingField(brp.start, brp.serial);
    spec.start           = brp.start;
    spec.record_duration = 1.0;
    // Flow in L/s as the card has it (the BRP reader multiplies by 60), 0.002
    // L/s a step; the caller's L/min is divided here.
    EDFWriteSignal flow = cardSignal("Flow.40ms", "L/s", -2.0, 3.0, -1000, 1500, 25);
    flow.samples.reserve(n);
    for (size_t i = 0; i < n; i++) flow.samples.push_back(brp.flow_lpm[i] / 60.0);
    EDFWriteSignal press = cardSignal("Press.40ms", "cmH2O", 0.0, 40.0, 0, 2000, 25);
    press.samples.assign(brp.press_cmh2o.begin(), brp.press_cmh2o.begin() + static_cast<long>(n));
    spec.signals = {flow, press};
    return writeEDF(spec);
}

std::vector<uint8_t> writeResMedPLD(const StreamedPLD& pld) {
    struct Chan {
        const char*                label;
        const char*                dim;
        double                     hi;
        int                        dig_hi;
        const std::vector<double>* v;
    };
    // In the machine's order: the three pressures first (the reader's prefix
    // logic relies on nothing but the labels, the order is for a human). The
    // ranges are an AirSense 11's own, each from zero.
    const Chan chans[] = {
        {"MaskPress.2s", "cmH2O", 40.0, 2000, &pld.mask_press_cmh2o},
        {"Press.2s", "cmH2O", 50.0, 2500, &pld.press_cmh2o},
        {"EprPress.2s", "cmH2O", 30.0, 1500, &pld.epr_press_cmh2o},
        {"Leak.2s", "L/s", 2.0, 100, &pld.leak_lps},
        {"RespRate.2s", "bpm", 90.0, 450, &pld.resp_rate},
        {"TidVol.2s", "L", 4.0, 200, &pld.tidal_volume_l},
        {"MinVent.2s", "L/min", 30.0, 240, &pld.minute_vent_lpm},
        // An ASV's only (a real AirCurve 11 ASV card's header and place);
        // left out, as every empty channel is, on any other machine.
        {"TgtVent.2s", "L/min", 30.0, 240, &pld.target_vent_lpm},
        {"Snore.2s", "", 5.0, 250, &pld.snore},
        {"FlowLim.2s", "", 1.0, 100, &pld.flow_limitation},
    };
    size_t n = SIZE_MAX;
    for (const auto& c : chans)
        if (!c.v->empty()) n = std::min(n, c.v->size());
    if (n == SIZE_MAX) return {};

    EDFWriteSpec spec;
    spec.recording       = resmedRecordingField(pld.start, pld.serial);
    spec.start           = pld.start;
    spec.record_duration = 2.0;
    for (const auto& c : chans) {
        if (c.v->empty()) continue;
        EDFWriteSignal s = cardSignal(c.label, c.dim, 0.0, c.hi, 0, c.dig_hi, 1);
        s.samples.assign(c.v->begin(), c.v->begin() + static_cast<long>(n));
        spec.signals.push_back(std::move(s));
    }
    return writeEDF(spec);
}

std::vector<uint8_t> writeResMedSAD(const StreamedSAD& sad) {
    const size_t n = std::max(sad.spo2_pct.size(), sad.pulse_bpm.size());
    if (n == 0) return {};
    // A second with no reading is -1, as the machine's own SAD writes it
    // (digital -1 under a digital minimum of 0): OSCAR reads -1 as null and
    // holds the last reading across it, where a 0 drew the pulse down to
    // zero and broke the SpO2 into dots. Our reader takes
    // anything not above 0 as no reading, so -1 and 0 parse the same.
    auto padded = [n](const std::vector<double>& v) {
        std::vector<double> out(n, std::nan(""));
        for (size_t i = 0; i < v.size(); i++) out[i] = v[i];
        return out;
    };
    EDFWriteSpec spec;
    spec.recording       = resmedRecordingField(sad.start, sad.serial);
    spec.start           = sad.start;
    spec.record_duration = 1.0;
    // One digital step a unit, physical equal to digital, as the machine's SAD.
    EDFWriteSignal spo2 = cardSignal("SpO2", "%", 0.0, 100.0, 0, 100, 1);
    spo2.samples        = padded(sad.spo2_pct);
    spo2.has_null_digital = true;
    EDFWriteSignal pulse = cardSignal("Pulse", "bpm", 0.0, 300.0, 0, 300, 1);
    pulse.samples        = padded(sad.pulse_bpm);
    pulse.has_null_digital = true;
    spec.signals = {spo2, pulse};
    return writeEDF(spec);
}

namespace {

// CRC-16/CCITT-FALSE: polynomial 0x1021, initial 0xFFFF, no reflection, no
// final XOR. Measured on a machine's own EVE and CSL: every record checks.
uint16_t crc16CcittFalse(const uint8_t* data, size_t n) {
    uint16_t c = 0xFFFF;
    for (size_t i = 0; i < n; i++) {
        c = static_cast<uint16_t>(c ^ (static_cast<uint16_t>(data[i]) << 8));
        for (int b = 0; b < 8; b++)
            c = static_cast<uint16_t>((c & 0x8000) ? ((c << 1) ^ 0x1021) : (c << 1));
    }
    return c;
}

}  // namespace

std::vector<uint8_t> writeResMedAnnotations(const ResMedAnnotationFile& file) {
    constexpr size_t kAnnBytes = 62;   // 31 two-byte samples
    std::vector<EDFWriteAnnotation> all;
    all.push_back({0.0, 0.0, "Recording starts"});
    all.insert(all.end(), file.annotations.begin(), file.annotations.end());

    std::vector<uint8_t> out;
    out.reserve(768 + all.size() * (kAnnBytes + 2));
    // ── main header (256), as the machine writes it ──
    putField(out, "0", 8);
    putField(out, "X X X X", 80);
    putField(out, resmedRecordingField(file.start, file.serial, file.model_id, file.vid), 80);
    putField(out, two(file.start.day) + "." + two(file.start.month) + "." + two(file.start.year % 100), 8);
    putField(out, two(file.start.hour) + "." + two(file.start.minute) + "." + two(file.start.second), 8);
    putField(out, "768", 8);
    putField(out, "EDF+D", 44);
    putField(out, intField(static_cast<long long>(all.size())), 8);
    putField(out, "0.00", 8);
    putField(out, "2", 4);
    // ── two signal headers ──
    putField(out, "EDF Annotations", 16);
    putField(out, "Crc16", 16);
    putField(out, "", 160);                                      // transducer x2
    putField(out, "", 16);                                       // dimension x2
    putField(out, "-32768.0", 8); putField(out, "-32768.0", 8);  // physical min
    putField(out, "32767.00", 8); putField(out, "32767.00", 8);  // physical max
    putField(out, "-32768", 8);   putField(out, "-32768", 8);    // digital min
    putField(out, "32767", 8);    putField(out, "32767", 8);     // digital max
    putField(out, "", 160);                                      // prefiltering x2
    putField(out, "31", 8);       putField(out, "1", 8);         // samples per record
    putField(out, "", 64);                                       // reserved x2

    // ── one record per annotation ──
    for (const auto& a : all) {
        std::vector<uint8_t> rec;
        const std::string keep = std::string("+0") + '\x14' + '\x14' + '\0';
        rec.insert(rec.end(), keep.begin(), keep.end());
        const std::string head = "+" + numberField(a.onset_s) + '\x15' +
                                 numberField(std::max(0.0, a.duration_s)) + '\x14';
        // The text takes what is left of the record, less its closing 0x14 0x00.
        const size_t room = kAnnBytes - std::min(kAnnBytes, rec.size() + head.size() + 2);
        const std::string text = a.text.substr(0, room);
        rec.insert(rec.end(), head.begin(), head.end());
        rec.insert(rec.end(), text.begin(), text.end());
        rec.push_back(0x14);
        rec.push_back(0x00);
        rec.resize(kAnnBytes, 0x00);
        const uint16_t crc = crc16CcittFalse(rec.data(), rec.size());
        rec.push_back(static_cast<uint8_t>(crc & 0xFF));
        rec.push_back(static_cast<uint8_t>(crc >> 8));
        out.insert(out.end(), rec.begin(), rec.end());
    }
    return out;
}

std::vector<uint8_t> writeResMedSTRRecord(const uint8_t* str, size_t len,
                                          const std::vector<uint8_t>& base, long long day,
                                          const STRDayValues& values) {
    EDFFile edf;
    if (!str || len == 0 || !edf.open(str, len)) return {};
    if (static_cast<long long>(std::lround(edf.record_duration)) != 86400) return {};

    // Where each signal's samples sit in a record.
    struct Slot {
        const EDFSignal* sig;
        size_t           at;
    };
    std::vector<Slot> slots;
    size_t record_bytes = 0;
    for (const auto& s : edf.signals) {
        if (s.bytes_per_sample != 2 || s.samples_per_record < 0) return {};
        slots.push_back({&s, record_bytes});
        record_bytes += static_cast<size_t>(s.samples_per_record) * 2;
    }
    if (record_bytes == 0) return {};
    if (!base.empty() && base.size() != record_bytes) return {};

    std::vector<uint8_t> rec = base.empty() ? std::vector<uint8_t>(record_bytes, 0xFF) : base;
    auto put = [&rec](size_t at, long d) {
        const auto u = static_cast<uint16_t>(static_cast<int16_t>(d));
        rec[at]     = static_cast<uint8_t>(u & 0xFF);
        rec[at + 1] = static_cast<uint8_t>(u >> 8);
    };
    auto digital = [](const EDFSignal& s, double v) {
        if (!(v == v)) return -1L;                       // NaN: no data
        const double lo = std::min(s.phys_min, s.phys_max), hi = std::max(s.phys_min, s.phys_max);
        v = std::clamp(v, lo, hi);
        const double span_phys = s.phys_max - s.phys_min;
        const double span_dig  = static_cast<double>(s.dig_max - s.dig_min);
        long d = s.dig_min;
        if (span_phys != 0 && span_dig != 0)
            d = std::lround(s.dig_min + (v - s.phys_min) * span_dig / span_phys);
        return std::clamp(d, static_cast<long>(std::min(s.dig_min, s.dig_max)),
                          static_cast<long>(std::max(s.dig_min, s.dig_max)));
    };
    auto find = [&slots](const std::string& label) -> const Slot* {
        for (const auto& sl : slots)
            if (sl.sig->label == label && sl.sig->samples_per_record >= 1) return &sl;
        return nullptr;
    };

    for (const auto& [label, v] : values.values) {
        if (label == "Date" || label == "Crc16" || label == "MaskOn" || label == "MaskOff") continue;
        if (const Slot* sl = find(label)) put(sl->at, digital(*sl->sig, v));
    }

    if (!values.sessions.empty()) {
        const Slot* on  = find("MaskOn");
        const Slot* off = find("MaskOff");
        for (const Slot* sl : {on, off}) {
            if (!sl) continue;
            const bool is_on = sl == on;
            for (int k = 0; k < sl->sig->samples_per_record; k++) {
                long d = -1;
                if (static_cast<size_t>(k) < values.sessions.size()) {
                    const auto& s = values.sessions[static_cast<size_t>(k)];
                    d = digital(*sl->sig, is_on ? s.first : s.second);
                }
                put(sl->at + static_cast<size_t>(k) * 2, d);
            }
        }
    }

    // The Date is the day's number itself, as the machine writes it.
    if (const Slot* sl = find("Date")) put(sl->at, static_cast<long>(day));
    if (const Slot* sl = find("Crc16")) {
        const uint16_t crc = crc16CcittFalse(rec.data(), sl->at);
        rec[sl->at]     = static_cast<uint8_t>(crc & 0xFF);
        rec[sl->at + 1] = static_cast<uint8_t>(crc >> 8);
    }
    return rec;
}

namespace {

struct STRSig {
    const char* label;
    const char* dim;
    double      pmin, pmax;
    int         dmin, dmax, spr;
};

// An AirSense 10's STR.edf signals, in the machine's order, as its own header
// carries them (read from an AirSense 10 AutoSet's card, MID=36 VID=39).
const std::vector<STRSig>& airSense10STRLayout() {
    static const std::vector<STRSig> l = {
        {"Date", "", 0, 24836, 0, 24836, 1},
        {"MaskOn", "min.", 0, 1440, 0, 1440, 10},
        {"MaskOff", "min.", 0, 1440, 0, 1440, 10},
        {"MaskEvents", "", 0, 255, 0, 255, 1},
        {"Duration", "min.", 0, 1440, 0, 1440, 1},
        {"OnDuration", "min.", 0, 1440, 0, 1440, 1},
        {"PatientHours", "hrs", 0, 65534, 0, 65534, 1},
        {"Mode", "", 0, 16, 0, 16, 1},
        {"S.RampEnable", "", 0, 16, 0, 16, 1},
        {"S.RampTime", "min.", 5, 45, 5, 45, 1},
        {"S.C.StartPress", "cmH2O", 4, 20, 200, 1000, 1},
        {"S.C.Press", "cmH2O", 4, 20, 200, 1000, 1},
        {"S.EPR.ClinEnable", "", 0, 16, 0, 16, 1},
        {"S.EPR.EPREnable", "", 0, 16, 0, 16, 1},
        {"S.EPR.Level", "cmH2O", 1, 3, 50, 150, 1},
        {"S.EPR.EPRType", "", 0, 16, 0, 16, 1},
        {"S.AS.Comfort", "", 0, 16, 0, 16, 1},
        {"S.AS.StartPress", "cmH2O", 4, 20, 200, 1000, 1},
        {"S.AS.MaxPress", "cmH2O", 4, 20, 200, 1000, 1},
        {"S.AS.MinPress", "cmH2O", 4, 20, 200, 1000, 1},
        {"S.SmartStart", "", 0, 16, 0, 16, 1},
        {"S.PtAccess", "", 0, 16, 0, 16, 1},
        {"S.ABFilter", "", 0, 16, 0, 16, 1},
        {"S.Mask", "", 0, 16, 0, 16, 1},
        {"S.Tube", "", 0, 16, 0, 16, 1},
        {"S.ClimateControl", "", 0, 16, 0, 16, 1},
        {"S.HumEnable", "", 0, 16, 0, 16, 1},
        {"S.HumLevel", "", 1, 8, 1, 8, 1},
        {"S.TempEnable", "", 0, 16, 0, 16, 1},
        {"S.Temp", "\xC2\xB0" "C", 16, 30, 160, 300, 1},
        {"HeatedTube", "", 0, 16, 0, 16, 1},
        {"Humidifier", "", 0, 16, 0, 16, 1},
        {"BlowPress.95", "cmH2O", 0, 45, 0, 2250, 1},
        {"BlowPress.5", "cmH2O", 0, 45, 0, 2250, 1},
        {"Flow.95", "L/s", 0, 3, 0, 1500, 1},
        {"Flow.5", "L/s", 0, 3, 0, 1500, 1},
        {"BlowFlow.50", "L/min", 0, 250, 0, 25000, 1},
        {"AmbHumidity.50", "mg/L", 0, 100, 0, 100, 1},
        {"HumTemp.50", "\xC2\xB0" "C", 0, 95, 0, 950, 1},
        {"HTubeTemp.50", "\xC2\xB0" "C", 0, 40, 0, 400, 1},
        {"HTubePow.50", "", 0, 100, 0, 100, 1},
        {"HumPow.50", "", 0, 100, 0, 100, 1},
        {"SpO2.50", "%", 0, 100, 0, 100, 1},
        {"SpO2.95", "%", 0, 100, 0, 100, 1},
        {"SpO2.Max", "%", 0, 100, 0, 100, 1},
        {"SpO2Thresh", "min.", 0, 1440, 0, 1440, 1},
        {"MaskPress.50", "cmH2O", 0, 30, 0, 1500, 1},
        {"MaskPress.95", "cmH2O", 0, 30, 0, 1500, 1},
        {"MaskPress.Max", "cmH2O", 0, 30, 0, 1500, 1},
        {"TgtIPAP.50", "cmH2O", 0, 30, 0, 1500, 1},
        {"TgtIPAP.95", "cmH2O", 0, 30, 0, 1500, 1},
        {"TgtIPAP.Max", "cmH2O", 0, 30, 0, 1500, 1},
        {"TgtEPAP.50", "cmH2O", 0, 30, 0, 1500, 1},
        {"TgtEPAP.95", "cmH2O", 0, 30, 0, 1500, 1},
        {"TgtEPAP.Max", "cmH2O", 0, 30, 0, 1500, 1},
        {"Leak.50", "L/s", 0, 2, 0, 100, 1},
        {"Leak.95", "L/s", 0, 2, 0, 100, 1},
        {"Leak.70", "L/s", 0, 2, 0, 100, 1},
        {"Leak.Max", "L/s", 0, 2, 0, 100, 1},
        {"MinVent.50", "L/min", 0, 30, 0, 240, 1},
        {"MinVent.95", "L/min", 0, 30, 0, 240, 1},
        {"MinVent.Max", "L/min", 0, 30, 0, 240, 1},
        {"RespRate.50", "bpm", 0, 50, 0, 250, 1},
        {"RespRate.95", "bpm", 0, 50, 0, 250, 1},
        {"RespRate.Max", "bpm", 0, 50, 0, 250, 1},
        {"TidVol.50", "L", 0, 4, 0, 200, 1},
        {"TidVol.95", "L", 0, 4, 0, 200, 1},
        {"TidVol.Max", "L", 0, 4, 0, 200, 1},
        {"AHI", "", 0, 240, 0, 2400, 1},
        {"HI", "", 0, 240, 0, 2400, 1},
        {"AI", "", 0, 240, 0, 2400, 1},
        {"OAI", "", 0, 240, 0, 2400, 1},
        {"CAI", "", 0, 240, 0, 2400, 1},
        {"UAI", "", 0, 240, 0, 2400, 1},
        {"RIN", "", 0, 240, 0, 2400, 1},
        {"CSR", "", 0, 1440, 0, 1440, 1},
        {"Fault.Device", "", 0, 16, 0, 16, 1},
        {"Fault.Alarm", "", 0, 16, 0, 16, 1},
        {"Fault.Humidifier", "", 0, 16, 0, 16, 1},
        {"Fault.HeatedTube", "", 0, 16, 0, 16, 1},
        {"Crc16", "", -32768, 32767, -32768, 32767, 1},
    };
    return l;
}

// Days since 1970-01-01 to a civil date (Howard Hinnant's days_from_civil
// inverse), with no host time zone involved.
WallClock noonOfDay(long long z) {
    z += 719468;
    const long long era = (z >= 0 ? z : z - 146096) / 146097;
    const long long doe = z - era * 146097;
    const long long yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
    const long long doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
    const long long mp  = (5 * doy + 2) / 153;
    const int d = static_cast<int>(doy - (153 * mp + 2) / 5 + 1);
    const int m = static_cast<int>(mp < 10 ? mp + 3 : mp - 9);
    const int y = static_cast<int>(yoe + era * 400 + (m <= 2 ? 1 : 0));
    return WallClock{y, m, d, 12, 0, 0};
}

}  // namespace

std::vector<uint8_t> writeResMedAirSense10STR(const ResMedSTRFile& file) {
    if (file.serial.empty() || file.last_day < file.first_day) return {};
    const long long n = file.last_day - file.first_day + 1;

    // The frame: header and every record as the day-off record (all -1).
    EDFWriteSpec spec;
    spec.start           = noonOfDay(file.first_day);
    spec.recording       = resmedRecordingField(spec.start, file.serial, file.model_id, file.vid);
    spec.record_duration = 86400.0;
    size_t record_bytes  = 0;
    for (const auto& s : airSense10STRLayout()) {
        EDFWriteSignal w;
        w.label = s.label;
        w.phys_dim = s.dim;
        w.phys_min = s.pmin;
        w.phys_max = s.pmax;
        w.dig_min = s.dmin;
        w.dig_max = s.dmax;
        w.samples_per_record = s.spr;
        w.has_null_digital = true;
        w.null_digital     = -1;
        w.samples.assign(static_cast<size_t>(n * s.spr), std::nan(""));
        record_bytes += static_cast<size_t>(s.spr) * 2;
        spec.signals.push_back(std::move(w));
    }
    std::vector<uint8_t> str = writeEDF(spec);
    if (str.empty()) return {};
    const size_t header = 256 * (spec.signals.size() + 1);
    if (str.size() != header + static_cast<size_t>(n) * record_bytes) return {};

    // Each day: its own values when we have them, else the day-off record.
    // Either way the Date and the Crc16 are the machine's.
    std::vector<const STRDayValues*> by_day(static_cast<size_t>(n), nullptr);
    for (const auto& d : file.days)
        if (d.day >= file.first_day && d.day <= file.last_day)
            by_day[static_cast<size_t>(d.day - file.first_day)] = &d.values;
    static const STRDayValues kDayOff;
    for (long long k = 0; k < n; k++) {
        const STRDayValues& v = by_day[static_cast<size_t>(k)] ? *by_day[static_cast<size_t>(k)] : kDayOff;
        const auto rec = writeResMedSTRRecord(str.data(), str.size(), {}, file.first_day + k, v);
        if (rec.size() != record_bytes) return {};
        std::copy(rec.begin(), rec.end(), str.begin() + static_cast<long>(header + static_cast<size_t>(k) * record_bytes));
    }
    return str;
}

}  // namespace cpapdash::parser
