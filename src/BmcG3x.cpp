#ifdef CPAPDASH_WITH_BMC

// BMC / React Health Luna G3, the newer card layout ("G3X", firmware G3-2.11.x).
// docs/BMC_FORMAT.md, "The G3X layout", is the format with how each fact was
// measured; this file is the reading of it.

#include "BmcG3x.h"

#include "cpapdash/parser/EDFParser.h"
#include "cpapdash/parser/FlowEvents.h"

#include <algorithm>
#include <cmath>
#include <limits>

namespace cpapdash::parser {

namespace {

constexpr double kNaN = std::numeric_limits<double>::quiet_NaN();
constexpr int kHz = kBmcG3xWaveHz;
constexpr uint16_t kInvalid = 0xFFFF;

uint16_t le16(const uint8_t* p) { return static_cast<uint16_t>(p[0] | (p[1] << 8)); }

uint32_t le32(const uint8_t* p) {
    return static_cast<uint32_t>(p[0]) | (static_cast<uint32_t>(p[1]) << 8) |
           (static_cast<uint32_t>(p[2]) << 16) | (static_cast<uint32_t>(p[3]) << 24);
}

// year-1900, month, day, hour, minute, second.
std::optional<BmcCivilSeconds> stampAt(const uint8_t* p) {
    return bmcCivilSeconds(1900 + p[0], p[1], p[2], p[3], p[4], p[5]);
}

bool before(const BmcG3xSecond& a, const BmcG3xSecond& b) {
    return a.stamp != b.stamp ? a.stamp < b.stamp : a.millis < b.millis;
}

// The first record at or after civil second `s`.
std::vector<BmcG3xSecond>::const_iterator firstAt(const BmcCard& card, BmcCivilSeconds s) {
    return std::lower_bound(card.g3x.begin(), card.g3x.end(), s,
                            [](const BmcG3xSecond& r, BmcCivilSeconds t) { return r.stamp < t; });
}

bool isAhiType(int type) {
    return type == bmc_g3x_event::kApnea || type == bmc_g3x_event::kObstructiveApnea ||
           type == bmc_g3x_event::kClearAirwayApnea ||
           type == bmc_g3x_event::kObstructiveHypopnea ||
           type == bmc_g3x_event::kCentralHypopnea;
}

// One session as 50 Hz series from its first second. A record is placed by its
// stamp AND its milliseconds: the seconds alone step +2 then +0 now and then,
// which the milliseconds resolve. NaN = no record there.
struct Wave {
    std::vector<double> patient;   // L/min
    std::vector<double> pressure;  // cmH2O
};

Wave sessionWave(const BmcCard& card, const BmcSessionSpan& span) {
    Wave w;
    // One second more than the span: a record stamped late in the last second
    // runs into the next.
    const size_t n = static_cast<size_t>(span.end - span.start + 2) * kHz;
    w.patient.assign(n, kNaN);
    w.pressure.assign(n, kNaN);
    for (auto it = firstAt(card, span.start); it != card.g3x.end() && it->stamp <= span.end; ++it) {
        const size_t at = static_cast<size_t>(it->stamp - span.start) * kHz + it->millis * kHz / 1000;
        bool all_zero = true;
        for (int i = 0; i < kHz; ++i)
            if (it->pressure[i] != 0) all_zero = false;
        for (int i = 0; i < kHz && at + i < n; ++i) {
            w.patient[at + i] = it->patient_flow[i] * 0.1;
            // All 50 exactly 0 is the channel not written, not 0 cmH2O.
            if (!all_zero) w.pressure[at + i] = it->pressure[i] / 100.0;
        }
    }
    return w;
}

bool touchesNoReading(const std::vector<double>& v, long from, long to) {
    for (long i = from; i <= to; ++i)
        if (i < 0 || static_cast<size_t>(i) >= v.size() || std::isnan(v[i])) return true;
    return false;
}

std::vector<EDFParser::BreathCycle> measuredBreaths(const Wave& w) {
    auto breaths = EDFParser::detectBreaths(w.patient, kHz);
    breaths.erase(std::remove_if(breaths.begin(), breaths.end(),
                                 [&w](const EDFParser::BreathCycle& b) {
                                     return touchesNoReading(w.patient, b.start_idx, b.end_idx);
                                 }),
                  breaths.end());
    return breaths;
}

std::chrono::system_clock::time_point atMillis(BmcCivilSeconds s, int ms) {
    return bmcToTimePoint(s) + std::chrono::milliseconds(ms);
}

}  // namespace

std::optional<BmcG3xSecond> decodeBmcG3xRecord(const uint8_t* r) {
    namespace b = bmc_g3x_byte;
    if (le16(r + b::kSync) != kBmcG3xSync) return std::nullopt;
    const auto stamp = stampAt(r + b::kStamp);
    if (!stamp) return std::nullopt;
    BmcG3xSecond out;
    out.stamp = *stamp;
    out.millis = le16(r + b::kMillis);
    if (out.millis > 999) return std::nullopt;
    out.session_number = le16(r + b::kSessionNumber);
    for (int i = 0; i < kHz; ++i) {
        // The 100-word blocks hold each sample twice: every other word.
        out.patient_flow[i] = static_cast<int16_t>(le16(r + b::kPatientFlow + 4 * i));
        out.pressure[i] = static_cast<int16_t>(le16(r + b::kPressure + 4 * i));
        out.total_flow_sum += static_cast<int16_t>(le16(r + b::kTotalFlow + 4 * i));
    }
    out.leak = le16(r + b::kLeak);
    out.tidal_volume = le16(r + b::kTidalVolume);
    out.minute_vent = le16(r + b::kMinuteVent);
    out.resp_rate = le16(r + b::kRespRate);
    out.set_pressure = le16(r + b::kSetPressure);
    out.set_above_min = le16(r + b::kSetAboveMin);
    return out;
}

std::vector<BmcG3xEventRecord> decodeBmcG3xEvents(const uint8_t* data, size_t len, int* refused) {
    std::vector<BmcG3xEventRecord> out;
    int bad = 0;
    for (size_t off = 0; off + kBmcG3xEventRecordBytes <= len; off += kBmcG3xEventRecordBytes) {
        const uint8_t* r = data + off;
        if (le16(r) != kBmcG3xEventSync) {
            bool fill = true;
            for (size_t i = 0; i < kBmcG3xEventRecordBytes; ++i)
                if (r[i] != 0xFF) fill = false;
            if (!fill) ++bad;
            continue;
        }
        const auto onset = stampAt(r + 20);
        const int ms = le16(r + 26);
        if (!onset || ms > 999) {
            ++bad;
            continue;
        }
        BmcG3xEventRecord e;
        e.session_number = le16(r + 2);
        e.type = r[16];
        e.onset = *onset;
        e.onset_millis = ms;
        e.duration_ms = le32(r + 28);
        out.push_back(e);
    }
    // Written mostly as each event ends, so not in onset order.
    std::stable_sort(out.begin(), out.end(), [](const BmcG3xEventRecord& a, const BmcG3xEventRecord& b) {
        return a.onset != b.onset ? a.onset < b.onset : a.onset_millis < b.onset_millis;
    });
    if (refused) *refused = bad;
    return out;
}

std::vector<BmcDaySummary> decodeBmcG3xIndex(const uint8_t* data, size_t len) {
    std::vector<BmcDaySummary> out;
    if (!data) return out;
    for (size_t off = kBmcG3xIndexBlockBytes; off + kBmcG3xIndexBlockBytes <= len;
         off += kBmcG3xIndexBlockBytes) {
        const uint8_t* b = data + off;
        if (le16(b) != kBmcSync) continue;
        if (b[0x80] != 'I' || b[0x81] != 'T') continue;
        const auto noon = bmcCivilSeconds(1900 + b[8], b[9], b[10], 12, 0, 0);
        if (!noon) continue;
        BmcDaySummary d;
        d.session_number = le16(b + 2);
        d.sleep_day_noon = *noon;
        d.blower_seconds = static_cast<int>(le32(b + 0x94));
        d.mask_seconds = static_cast<int>(le32(b + 0x98));
        if (d.blower_seconds <= 0 && d.mask_seconds <= 0) continue;  // a day with no use
        d.runs = le16(b + 0xA4);
        d.ahi_x10 = le16(b + 0xD0 + 2 * 10);
        out.push_back(d);
    }
    std::stable_sort(out.begin(), out.end(), [](const BmcDaySummary& a, const BmcDaySummary& b) {
        return a.session_number < b.session_number;
    });
    return out;
}

size_t bmcRecordBytes(const uint8_t* data, size_t len) {
    if (data && len >= kBmcG3xRecordBytes && le16(data) == kBmcG3xSync) return kBmcG3xRecordBytes;
    return kBmcPacketBytes;
}

std::optional<BmcCivilSeconds> bmcRecordStamp(const uint8_t* record, size_t record_bytes) {
    if (record_bytes == kBmcG3xRecordBytes) {
        const auto r = decodeBmcG3xRecord(record);
        return r ? std::optional<BmcCivilSeconds>(r->stamp) : std::nullopt;
    }
    const auto p = decodeBmcPacket(record);
    return p ? std::optional<BmcCivilSeconds>(p->stamp) : std::nullopt;
}

void applyBmcIndex(BmcCard& card, const uint8_t* idx, size_t len) {
    if (card.layout != BmcLayout::G3X || !idx || len == 0) return;
    card.days = decodeBmcG3xIndex(idx, len);
    card.notes.summary_only_days = 0;
    for (auto& s : card.sessions) s.mask_off_seconds = 0;

    for (auto& day : card.days) {
        std::vector<BmcSessionSpan*> spans;
        day.data_seconds = 0;
        for (auto& s : card.sessions)
            if (s.session_number == day.session_number) {
                spans.push_back(&s);
                day.data_seconds += s.seconds;
            }
        day.summary_only = 2 * day.data_seconds < day.blower_seconds;
        if (day.summary_only) {
            ++card.notes.summary_only_days;
            continue;
        }
        // The machine's own mask-off time for the day, shared across the day's
        // sessions in proportion to their length (the card does not say which
        // seconds they were); largest remainder, so the day's total is exact.
        const int off = std::min(std::max(0, day.blower_seconds - day.mask_seconds), day.data_seconds);
        if (off == 0 || spans.empty()) continue;
        std::vector<std::pair<double, BmcSessionSpan*>> rest;
        int given = 0;
        for (auto* s : spans) {
            const double share = static_cast<double>(off) * s->seconds / day.data_seconds;
            s->mask_off_seconds = static_cast<int>(std::floor(share));
            given += s->mask_off_seconds;
            rest.push_back({share - s->mask_off_seconds, s});
        }
        std::stable_sort(rest.begin(), rest.end(),
                         [](const auto& a, const auto& b) { return a.first > b.first; });
        for (auto& [frac, s] : rest) {
            if (given >= off) break;
            if (s->mask_off_seconds < s->seconds) ++s->mask_off_seconds, ++given;
        }
    }
}

namespace bmc_g3x {

void appendFile(BmcCard& card, const uint8_t* data, size_t len) {
    for (size_t off = 0; off + kBmcG3xRecordBytes <= len; off += kBmcG3xRecordBytes) {
        ++card.notes.packets;
        auto r = decodeBmcG3xRecord(data + off);
        if (!r) {
            ++card.notes.refused_packets;
            continue;
        }
        if (!card.g3x.empty() && before(*r, card.g3x.back())) card.notes.out_of_order = true;
        card.g3x.push_back(*r);
    }
}

void finishCard(BmcCard& card, const std::vector<uint8_t>& evt_file) {
    card.layout = BmcLayout::G3X;
    card.notes.layout = BmcLayout::G3X;
    card.notes.serial = card.serial;

    // In time order on the cards measured, all but a 14 ms clock correction;
    // sorted anyway. Stable, so of two equal stamps the first written is kept.
    std::stable_sort(card.g3x.begin(), card.g3x.end(), before);
    std::vector<BmcG3xSecond> unique;
    unique.reserve(card.g3x.size());
    for (auto& r : card.g3x) {
        if (!unique.empty() && unique.back().stamp == r.stamp && unique.back().millis == r.millis) {
            ++card.notes.duplicate_seconds;
            continue;
        }
        unique.push_back(r);
    }
    card.g3x = std::move(unique);
    card.g3x.shrink_to_fit();

    // A session is a blower run: a gap of more than 60 s, or a new session
    // number (the machine's therapy day, which turns over at noon even while
    // the blower runs), starts the next one.
    card.sessions.clear();
    for (const auto& r : card.g3x) {
        if (card.sessions.empty() || r.stamp - card.sessions.back().end > kBmcSessionGapSeconds ||
            r.session_number != card.sessions.back().session_number) {
            BmcSessionSpan s;
            s.start = r.stamp;
            s.session_number = r.session_number;
            card.sessions.push_back(s);
        }
        auto& s = card.sessions.back();
        s.end = r.stamp;
        ++s.seconds;
    }
    card.notes.sessions = static_cast<int>(card.sessions.size());

    if (!evt_file.empty())
        card.g3x_events = decodeBmcG3xEvents(evt_file.data(), evt_file.size(),
                                             &card.notes.refused_event_records);

    // Each event to its session. Sessions are in time order and do not
    // overlap, so the candidates for an onset are the few around it. A session
    // of the event's own number takes it when the event overlaps it at all: an
    // apnea begun seconds before the noon turnover carries the new day's number,
    // and the machine counts it in that day.
    const auto& spans = card.sessions;
    for (auto& e : card.g3x_events) {
        e.session_index = -1;
        // Long enough for any apnea or hypopnea; type 66's field is no duration.
        const int64_t dur = std::min<int64_t>(e.duration_ms / 1000, 120);
        auto it = std::upper_bound(spans.begin(), spans.end(),
                                   e.onset + dur + kBmcG3xEventSlackSeconds,
                                   [](BmcCivilSeconds t, const BmcSessionSpan& s) { return t < s.start; });
        int best = -1;
        int64_t best_miss = 0;
        bool best_same = false;
        while (it != spans.begin()) {
            --it;
            if (it->end + kBmcG3xEventSlackSeconds < e.onset) break;
            const bool same = it->session_number == e.session_number;
            const int64_t miss = e.onset < it->start ? it->start - e.onset
                                 : e.onset > it->end ? e.onset - it->end : 0;
            // Another day's session must hold the onset itself.
            if (!same && miss > kBmcG3xEventSlackSeconds) continue;
            // Its own session number wins; then the session it is inside.
            if (best < 0 || (same && !best_same) || (same == best_same && miss < best_miss)) {
                best = static_cast<int>(it - spans.begin());
                best_miss = miss;
                best_same = same;
            }
        }
        e.session_index = best;
        if (best < 0 && isAhiType(e.type)) ++card.notes.events_outside_session;
    }
}

std::unique_ptr<ParsedSession> sessionFromCard(const BmcCard& card, const BmcSessionSpan& span,
                                               const std::string& device_id,
                                               const std::string& device_name, BmcNotes* notes,
                                               bool flow_apneas) {
    auto session = std::make_unique<ParsedSession>();
    session->device_id = device_id;
    session->device_name = device_name;
    session->serial_number = card.serial;
    session->manufacturer = DeviceManufacturer::BMC;
    session->session_start = bmcToTimePoint(span.start);
    session->session_end = bmcToTimePoint(span.end + 1);
    // Therapy time: the records (one a second, blower on), less the mask-off
    // share the machine's .idx gives this session. Without an .idx, blower-on.
    session->duration_seconds = std::max(0, span.seconds - span.mask_off_seconds);
    session->data_records = span.seconds;
    session->file_complete = true;
    session->status = ParsedSession::Status::COMPLETED;

    struct Minute {
        double leak_sum = 0, leak_min = 0, leak_max = 0, rr_sum = 0, vt_sum = 0, mv_sum = 0,
               set_sum = 0, total_sum = 0;
        int leak_n = 0, rr_n = 0, vt_n = 0, mv_n = 0, set_n = 0, total_n = 0;
        int seconds = 0;
    };
    std::map<int64_t, Minute> minutes;
    std::optional<double> min_setting;
    for (auto it = firstAt(card, span.start); it != card.g3x.end() && it->stamp <= span.end; ++it) {
        auto& m = minutes[(it->stamp - span.start) / 60];
        ++m.seconds;
        m.total_sum += it->total_flow_sum;
        m.total_n += kHz;
        if (it->leak != kInvalid) {
            const double leak = it->leak / 10.0;
            m.leak_min = m.leak_n ? std::min(m.leak_min, leak) : leak;
            m.leak_max = m.leak_n ? std::max(m.leak_max, leak) : leak;
            m.leak_sum += leak;
            ++m.leak_n;
            session->native_samples.leak.push_back(leak);
        }
        // Held from one breath to the next; 0 is no breath yet, not a value of 0.
        if (it->tidal_volume != kInvalid && it->tidal_volume != 0) {
            m.vt_sum += it->tidal_volume;
            ++m.vt_n;
        }
        if (it->minute_vent != kInvalid && it->minute_vent != 0) {
            m.mv_sum += it->minute_vent / 10.0;
            ++m.mv_n;
        }
        if (it->resp_rate != kInvalid && it->resp_rate != 0) {
            m.rr_sum += it->resp_rate;
            ++m.rr_n;
        }
        if (it->set_pressure != kInvalid && it->set_pressure != 0) {
            const double set = it->set_pressure / 100.0;
            m.set_sum += set;
            ++m.set_n;
            session->native_samples.therapy.push_back(set);
            if (it->set_above_min <= it->set_pressure)
                min_setting = (it->set_pressure - it->set_above_min) / 100.0;
        }
    }

    const Wave wave = sessionWave(card, span);
    const int per_minute = 60 * kHz;
    const auto breaths = measuredBreaths(wave);
    std::map<int64_t, std::vector<EDFParser::BreathCycle>> breaths_by_minute;
    for (const auto& b : breaths) breaths_by_minute[b.start_idx / per_minute].push_back(b);

    for (const auto& [index, m] : minutes) {
        BreathingSummary row(bmcToTimePoint(span.start + index * 60));
        const size_t lo = static_cast<size_t>(index) * per_minute;
        const size_t hi = std::min(wave.patient.size(), lo + per_minute);

        // Unmeasured is never 0: a minute counts only when half its records'
        // samples landed in it.
        double fsum = 0, fmax = 0, fmin = 0, psum = 0, pmax = 0, pmin = 0;
        int fn = 0, pn = 0;
        for (size_t i = lo; i < hi; ++i) {
            if (!std::isnan(wave.patient[i])) {
                const double f = wave.patient[i];
                fmax = fn ? std::max(fmax, f) : f;
                fmin = fn ? std::min(fmin, f) : f;
                fsum += f;
                ++fn;
            }
            if (!std::isnan(wave.pressure[i])) {
                const double p = wave.pressure[i];
                pmax = pn ? std::max(pmax, p) : p;
                pmin = pn ? std::min(pmin, p) : p;
                psum += p;
                ++pn;
            }
        }
        row.flow_measured = fn > 0 && 2 * fn >= m.seconds * kHz;
        if (row.flow_measured) {
            row.avg_flow_rate = fsum / fn;
            row.max_flow_rate = fmax;
            row.min_flow_rate = fmin;
            // Everything leaving the circuit, vent and leak: the mean total flow,
            // whose zero is 0.
            if (m.total_n) row.total_leak = m.total_sum / m.total_n * 0.1;
        }
        row.pressure_measured = pn > 0 && 2 * pn >= m.seconds * kHz;
        if (row.pressure_measured) {
            row.avg_pressure = psum / pn;
            row.max_pressure = pmax;
            row.min_pressure = pmin;
        }

        if (row.flow_measured) {
            const auto b = breaths_by_minute.find(index);
            EDFParser::calculateRespiratoryMetrics(
                wave.patient, row.pressure_measured ? wave.pressure : std::vector<double>{},
                b == breaths_by_minute.end() ? std::vector<EDFParser::BreathCycle>{} : b->second,
                kHz, static_cast<int>(index), row);
        }
        // The machine's own words where it reports them.
        row.respiratory_rate = m.rr_n ? std::optional<double>(m.rr_sum / m.rr_n) : std::nullopt;
        row.tidal_volume = m.vt_n ? std::optional<double>(m.vt_sum / m.vt_n) : std::nullopt;
        row.minute_ventilation = m.mv_n ? std::optional<double>(m.mv_sum / m.mv_n) : std::nullopt;
        row.leak_rate = std::nullopt;
        if (m.leak_n) {
            row.leak_rate = m.leak_sum / m.leak_n;
            row.leak_min = m.leak_min;
            row.leak_max = m.leak_max;
        }
        row.flow_limitation = std::nullopt;  // not shown to hold on this machine
        if (m.set_n) row.therapy_pressure = m.set_sum / m.set_n;
        session->breathing_summary.push_back(row);
    }
    session->has_summary = !session->breathing_summary.empty();

    // Breath by breath. No record word has been tied to a breath's end time on
    // this layout, so the volume is the flow's own integral.
    const auto onset0 = bmcToTimePoint(span.start);
    session->breaths.reserve(breaths.size());
    for (const auto& b : breaths) {
        Breath out;
        out.onset = onset0 + std::chrono::microseconds(
                                 static_cast<long long>(b.start_idx * (1e6 / kHz)));
        out.tidal_volume = b.tidal_volume;
        out.inspiratory_time = b.inspiratory_time;
        out.expiratory_time = b.expiratory_time;
        out.flow_limitation = 0;
        session->breaths.push_back(out);
    }

    if (min_setting) {
        DeviceSettings settings;
        settings.min_pressure = *min_setting;
        session->settings = settings;
    }

    // The machine's own events assigned to this session (finishCard).
    int emitted = 0;
    const auto self = std::lower_bound(
        card.sessions.begin(), card.sessions.end(), span.start,
        [](const BmcSessionSpan& s, BmcCivilSeconds t) { return s.start < t; });
    const int self_index = self != card.sessions.end() && self->start == span.start
                               ? static_cast<int>(self - card.sessions.begin())
                               : -1;
    const auto first = std::lower_bound(
        card.g3x_events.begin(), card.g3x_events.end(), span.start - kBmcG3xEventSlackSeconds - 120,
        [](const BmcG3xEventRecord& e, BmcCivilSeconds s) { return e.onset < s; });
    for (auto it = first;
         it != card.g3x_events.end() && it->onset <= span.end + kBmcG3xEventSlackSeconds; ++it) {
        const auto& e = *it;
        // A span not of this card (a caller's own) takes the events inside it.
        if (self_index >= 0 ? e.session_index != self_index
                            : (e.onset < span.start || e.onset > span.end))
            continue;
        const auto at = atMillis(e.onset, e.onset_millis);
        const double dur = e.duration_ms / 1000.0;
        std::optional<SleepEvent> ev;
        switch (e.type) {
            case bmc_g3x_event::kApnea:
                ev = SleepEvent(EventType::APNEA, at, dur);
                ev->details = "BMC apnea, not classified by the machine";
                break;
            case bmc_g3x_event::kObstructiveApnea:
                ev = SleepEvent(EventType::OBSTRUCTIVE, at, dur);
                break;
            case bmc_g3x_event::kClearAirwayApnea:
                ev = SleepEvent(EventType::CLEAR_AIRWAY, at, dur);
                break;
            case bmc_g3x_event::kObstructiveHypopnea:
                ev = SleepEvent(EventType::HYPOPNEA, at, dur);
                ev->details = "obstructive hypopnea";
                break;
            case bmc_g3x_event::kCentralHypopnea:
                ev = SleepEvent(EventType::HYPOPNEA, at, dur);
                ev->details = "central hypopnea";
                break;
            default:
                if (notes) ++notes->span_types[e.type];
                break;
        }
        if (ev) {
            session->events.push_back(*ev);
            ++emitted;
        }
    }
    session->has_events = !session->events.empty();
    if (notes) notes->events_emitted = emitted;

    // An AHI: the five types are what the machine's own AHI sums.
    session->calculateMetrics();

    if (flow_apneas) session->computed_events = flowApneas(card, span, nullptr);
    return session;
}

std::vector<SleepEvent> flowApneas(const BmcCard& card, const BmcSessionSpan& span,
                                   FlowEventStats* stats) {
    const Wave wave = sessionWave(card, span);
    const auto breaths = measuredBreaths(wave);
    std::vector<double> leak(static_cast<size_t>(span.end - span.start + 1), kNaN);
    for (auto it = firstAt(card, span.start); it != card.g3x.end() && it->stamp <= span.end; ++it)
        if (it->leak != kInvalid) leak[static_cast<size_t>(it->stamp - span.start)] = it->leak / 10.0;

    const auto t0 = bmcToTimePoint(span.start);
    auto found = detectFlowApneas(breaths, wave.patient, kHz, t0, leak, 1.0, FlowEventParams{}, stats);
    found.erase(std::remove_if(found.begin(), found.end(),
                               [&](const SleepEvent& e) {
                                   const double from_s =
                                       std::chrono::duration<double>(e.timestamp - t0).count();
                                   const long a = static_cast<long>(std::floor(from_s * kHz));
                                   const long b = static_cast<long>(
                                       std::ceil((from_s + e.duration_seconds) * kHz));
                                   return touchesNoReading(wave.patient, a, b - 1);
                               }),
                found.end());
    return found;
}

BmcWaveform waveform(const BmcCard& card, BmcCivilSeconds from, BmcCivilSeconds to) {
    BmcWaveform out;
    out.start = from;
    out.sample_rate = kHz;
    if (to <= from) return out;
    const size_t n = static_cast<size_t>(to - from) * kHz;
    out.flow.assign(n, kNaN);
    out.pressure.assign(n, kNaN);
    for (const auto& span : card.sessions) {
        if (span.end < from || span.start >= to) continue;
        const Wave w = sessionWave(card, span);
        const BmcCivilSeconds a = std::max(from, span.start);
        const BmcCivilSeconds b = std::min(to, span.end + 1);
        const size_t src = static_cast<size_t>(a - span.start) * kHz;
        const size_t dst = static_cast<size_t>(a - from) * kHz;
        const size_t len = static_cast<size_t>(b - a) * kHz;
        std::copy_n(w.patient.begin() + src, len, out.flow.begin() + dst);
        std::copy_n(w.pressure.begin() + src, len, out.pressure.begin() + dst);
    }
    return out;
}

}  // namespace bmc_g3x

}  // namespace cpapdash::parser

#endif  // CPAPDASH_WITH_BMC
