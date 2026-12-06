// Resvent iBreeze (SDD-016). docs/RESVENT_FORMAT.md has the format and where
// each fact comes from.
#include "cpapdash/parser/ResventParser.h"

#include "cpapdash/parser/EDFParser.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <sstream>

namespace cpapdash::parser {

namespace {

namespace fs = std::filesystem;

uint16_t le16(const uint8_t* p) { return static_cast<uint16_t>(p[0] | (p[1] << 8)); }
uint32_t le32(const uint8_t* p) {
    return static_cast<uint32_t>(le16(p)) | (static_cast<uint32_t>(le16(p + 2)) << 16);
}
float lef32(const uint8_t* p) {
    const uint32_t raw = le32(p);
    float f;
    std::memcpy(&f, &raw, sizeof f);
    return f;
}

void say(std::string* why, const std::string& text) {
    if (why) *why = text;
}
void note(std::vector<std::string>* problems, const std::string& text) {
    if (problems) problems->push_back(text);
}

// A fixed-width field: up to its first NUL, trailing spaces dropped.
std::string field(const uint8_t* p, size_t width) {
    std::string s(reinterpret_cast<const char*>(p), width);
    s = s.substr(0, s.find('\0'));
    while (!s.empty() && s.back() == ' ') s.pop_back();
    return s;
}

std::string trimmed(std::string s) {
    while (!s.empty() && (s.back() == ' ' || s.back() == '\r')) s.pop_back();
    size_t i = 0;
    while (i < s.size() && s[i] == ' ') ++i;
    return s.substr(i);
}

std::string upper(std::string s) {
    std::transform(s.begin(), s.end(), s.begin(),
                   [](unsigned char c) { return static_cast<char>(std::toupper(c)); });
    return s;
}

bool allDigits(const std::string& s) {
    return !s.empty() &&
           std::all_of(s.begin(), s.end(), [](unsigned char c) { return std::isdigit(c) != 0; });
}

const std::array<uint32_t, 256>& crcTable() {
    static const std::array<uint32_t, 256> t = [] {
        std::array<uint32_t, 256> v{};
        for (uint32_t i = 0; i < 256; ++i) {
            uint32_t c = i << 24;
            for (int k = 0; k < 8; ++k) c = (c & 0x80000000u) ? (c << 1) ^ 0x04C11DB7u : c << 1;
            v[i] = c;
        }
        return v;
    }();
    return t;
}

const uint8_t* bytesOf(const std::string& s) { return reinterpret_cast<const uint8_t*>(s.data()); }

bool readFile(const fs::path& path, std::string& out) {
    std::ifstream in(path, std::ios::binary);
    if (!in) return false;
    std::ostringstream ss;
    ss << in.rdbuf();
    out = ss.str();
    return true;
}

// "W02_01" -> (2, 1) for prefix "W"; "STAT02" -> (2, 0) for prefix "STAT".
bool numbered(const std::string& name, const std::string& prefix, bool with_part, int& session,
              int& part) {
    if (name.compare(0, prefix.size(), prefix) != 0) return false;
    const std::string rest = name.substr(prefix.size());
    if (!with_part) {
        if (!allDigits(rest)) return false;
        session = std::atoi(rest.c_str());
        part = 0;
        return true;
    }
    const auto bar = rest.find('_');
    if (bar == std::string::npos || !allDigits(rest.substr(0, bar)) ||
        !allDigits(rest.substr(bar + 1)))
        return false;
    session = std::atoi(rest.substr(0, bar).c_str());
    part = std::atoi(rest.substr(bar + 1).c_str());
    return true;
}

// Files by session number, parts in name order (the caller hands names sorted).
void fileInto(std::map<int, ResventSessionFiles>& sessions, const std::string& name,
              std::string bytes) {
    int n = 0, part = 0;
    const auto at = [&](int number) -> ResventSessionFiles& {
        ResventSessionFiles& s = sessions[number];
        s.number = number;
        return s;
    };
    if (numbered(name, "STAT", false, n, part)) at(n).stat = std::move(bytes);
    else if (numbered(name, "W", true, n, part)) at(n).waveforms.push_back(std::move(bytes));
    else if (numbered(name, "P", true, n, part)) at(n).trends.push_back(std::move(bytes));
    else if (numbered(name, "EV", false, n, part)) at(n).events = std::move(bytes);
    else if (numbered(name, "ALM", false, n, part)) at(n).alarms = std::move(bytes);
}

std::optional<ResventKeyValues> keyValuesOf(const std::string& bytes) {
    if (bytes.empty()) return std::nullopt;
    return parseResventKeyValues(bytesOf(bytes), bytes.size());
}

// Civil date of a count of days since 1970-01-01 (proleptic Gregorian).
void civilFromDays(long long z, int& y, int& m, int& d) {
    z += 719468;
    const long long era = (z >= 0 ? z : z - 146096) / 146097;
    const auto doe = static_cast<unsigned>(z - era * 146097);
    const unsigned yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
    const unsigned doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
    const unsigned mp = (5 * doy + 2) / 153;
    d = static_cast<int>(doy - (153 * mp + 2) / 5 + 1);
    m = static_cast<int>(mp < 10 ? mp + 3 : mp - 9);
    y = static_cast<int>(static_cast<long long>(yoe) + era * 400 + (m <= 2 ? 1 : 0));
}

struct Accum {
    double sum = 0, lo = 0, hi = 0;
    int n = 0;
    void add(double v) {
        lo = n ? std::min(lo, v) : v;
        hi = n ? std::max(hi, v) : v;
        sum += v;
        ++n;
    }
    std::optional<double> mean() const { return n ? std::optional<double>(sum / n) : std::nullopt; }
};

struct MinuteTrends {
    Accum press, leak, vt, mv, rr, ti, ie;
};

}  // namespace

// ── The check ───────────────────────────────────────────────────────────────

uint32_t resventCheck(const uint8_t* body, size_t size) {
    // 32-bit little-endian words, most significant bit first, over the body
    // and zeros up to a multiple of 256 bytes counted with the check's four.
    const size_t total = ((size + 4 + 255) / 256) * 256;
    const auto& t = crcTable();
    uint32_t c = 0xFFFFFFFFu;
    for (size_t at = 0; at < total; at += 4) {
        uint32_t word = 0;
        for (size_t k = 0; k < 4; ++k)
            if (at + k < size) word |= static_cast<uint32_t>(body[at + k]) << (8 * k);
        c ^= word;
        for (int k = 0; k < 4; ++k) c = (c << 8) ^ t[c >> 24];
    }
    return c;
}

bool resventVerify(const uint8_t* file, size_t size) {
    return file != nullptr && size >= 4 && le32(file) == resventCheck(file + 4, size - 4);
}

// ── W and P files ───────────────────────────────────────────────────────────

const ResventChannel* ResventSignalFile::channel(const std::string& name) const {
    for (const auto& c : channels)
        if (c.name == name) return &c;
    return nullptr;
}

std::optional<ResventSignalFile> parseResventSignals(const uint8_t* file, size_t size,
                                                     std::string* why) {
    constexpr size_t kChannelsAt = 0x20, kChannelSize = 32;
    if (!resventVerify(file, size)) return say(why, "check failed"), std::nullopt;
    const uint8_t* b = file + 4;
    const size_t n = size - 4;
    if (n < kChannelsAt) return say(why, "shorter than its header"), std::nullopt;

    ResventSignalFile out;
    out.start.year = 2000 + b[2];
    out.start.month = b[3];
    out.start.day = b[4];
    out.start.hour = b[5];
    out.start.minute = b[6];
    out.start.second = b[7];
    const uint16_t header_len = le16(b + 8);
    out.records = le16(b + 10);
    out.seconds_per_record = le16(b + 12);
    const uint16_t channels = le16(b + 14);

    if (header_len != kChannelsAt + kChannelSize * channels || header_len > n)
        return say(why, "header length does not match its channel count"), std::nullopt;
    if (out.seconds_per_record == 0) return say(why, "zero seconds per record"), std::nullopt;
    if (out.start.month < 1 || out.start.month > 12 || out.start.day < 1 || out.start.day > 31 ||
        out.start.hour > 23 || out.start.minute > 59 || out.start.second > 59)
        return say(why, "start is not a date and time"), std::nullopt;

    size_t samples_per_record = 0;
    for (uint16_t i = 0; i < channels; ++i) {
        const uint8_t* d = b + kChannelsAt + kChannelSize * i;
        ResventChannel c;
        c.name = field(d, 9);
        c.unit = field(d + 9, 9);
        c.physical_min = lef32(d + 18);
        c.physical_max = lef32(d + 22);
        c.digital_min = static_cast<int16_t>(le16(d + 26));
        c.digital_max = static_cast<int16_t>(le16(d + 28));
        c.samples_per_record = le16(d + 30);
        c.rate_hz = static_cast<double>(c.samples_per_record) / out.seconds_per_record;
        if (c.digital_max == c.digital_min)
            return say(why, "channel " + c.name + " has no digital range"), std::nullopt;
        samples_per_record += c.samples_per_record;
        out.channels.push_back(std::move(c));
    }
    const size_t record_size = samples_per_record * 2;
    if (n - header_len != record_size * out.records)
        return say(why, "data is not its declared records"), std::nullopt;

    for (auto& c : out.channels)
        c.values.reserve(static_cast<size_t>(c.samples_per_record) * out.records);
    const uint8_t* at = b + header_len;
    for (uint16_t r = 0; r < out.records; ++r) {
        for (auto& c : out.channels) {
            const double scale = (static_cast<double>(c.physical_max) - c.physical_min) /
                                 (static_cast<double>(c.digital_max) - c.digital_min);
            for (uint16_t s = 0; s < c.samples_per_record; ++s, at += 2) {
                const auto raw = static_cast<int16_t>(le16(at));
                c.values.push_back(c.physical_min + (raw - c.digital_min) * scale);
            }
        }
    }
    return out;
}

// ── STAT and CONFIG files ───────────────────────────────────────────────────

bool ResventKeyValues::has(const std::string& key) const {
    return std::any_of(items.begin(), items.end(), [&](const auto& kv) { return kv.first == key; });
}
std::string ResventKeyValues::text(const std::string& key, const std::string& fallback) const {
    for (const auto& kv : items)
        if (kv.first == key) return kv.second;
    return fallback;
}
long long ResventKeyValues::integer(const std::string& key, long long fallback) const {
    const std::string v = text(key);
    if (v.empty()) return fallback;
    char* end = nullptr;
    const long long n = std::strtoll(v.c_str(), &end, 10);
    return end == v.c_str() ? fallback : n;
}
double ResventKeyValues::number(const std::string& key, double fallback) const {
    const std::string v = text(key);
    if (v.empty()) return fallback;
    char* end = nullptr;
    const double n = std::strtod(v.c_str(), &end);
    return end == v.c_str() ? fallback : n;
}

std::optional<ResventKeyValues> parseResventKeyValues(const uint8_t* file, size_t size,
                                                      std::string* why) {
    if (!resventVerify(file, size)) return say(why, "check failed"), std::nullopt;
    ResventKeyValues out;
    std::istringstream in(std::string(reinterpret_cast<const char*>(file) + 4, size - 4));
    std::string line;
    while (std::getline(in, line)) {
        const auto eq = line.find('=');
        if (eq == std::string::npos) continue;
        out.items.emplace_back(trimmed(line.substr(0, eq)), trimmed(line.substr(eq + 1)));
    }
    return out;
}

// ── EV files ────────────────────────────────────────────────────────────────

std::optional<std::vector<ResventEvent>> parseResventEvents(const uint8_t* file, size_t size,
                                                            std::string* why) {
    if (!resventVerify(file, size)) return say(why, "check failed"), std::nullopt;
    std::vector<ResventEvent> out;
    std::istringstream in(std::string(reinterpret_cast<const char*>(file) + 4, size - 4));
    std::string line;
    while (std::getline(in, line)) {
        if (trimmed(line).empty()) continue;
        ResventEvent e;
        bool has_id = false, has_start = false;
        std::istringstream parts(line);
        std::string part;
        while (std::getline(parts, part, ',')) {
            const auto eq = part.find('=');
            if (eq == std::string::npos) continue;
            const std::string key = trimmed(part.substr(0, eq));
            const long long n = std::atoll(part.substr(eq + 1).c_str());
            if (key == "ID") { e.id = static_cast<int>(n); has_id = true; }
            else if (key == "DT") { e.start = n; has_start = true; }
            else if (key == "DR") e.duration_s = static_cast<int>(n);
            else if (key == "GD") e.gd = static_cast<int>(n);
        }
        if (!has_id || !has_start)
            return say(why, "an event line without ID or DT"), std::nullopt;
        out.push_back(e);
    }
    return out;
}

std::chrono::system_clock::time_point resventStampLabel(long long machine_stamp) {
    const long long local = machine_stamp + kResventStampOffsetSeconds;
    const long long days = local >= 0 ? local / 86400 : -((-local + 86399) / 86400);
    const long long tod = local - days * 86400;
    WallClock w;
    civilFromDays(days, w.year, w.month, w.day);
    w.hour = static_cast<int>(tod / 3600);
    w.minute = static_cast<int>((tod % 3600) / 60);
    w.second = static_cast<int>(tod % 60);
    return wallClockLabel(w);
}

// ── Settings ────────────────────────────────────────────────────────────────

std::optional<DeviceSettings> ResventParser::settingsFrom(const ResventConfigFiles& config,
                                                          std::optional<int> vent_mode) {
    const auto tctrl = keyValuesOf(config.tctrl);
    const auto comfort = keyValuesOf(config.comfort);
    const auto cpap = keyValuesOf(config.cpap);
    const auto apap = keyValuesOf(config.apap);
    if (!vent_mode && tctrl && tctrl->has("VentMode"))
        vent_mode = static_cast<int>(tctrl->integer("VentMode"));
    if (!vent_mode && !comfort && !cpap && !apap) return std::nullopt;

    DeviceSettings s;
    // The model's own codes: 0 CPAP, 1 APAP. A mode not measured yet is left unsaid.
    if (vent_mode == resvent_mode::kCpap) s.therapy_mode = 0;
    else if (vent_mode == resvent_mode::kApap) s.therapy_mode = 1;
    // Pressures are hundredths of cmH2O, each mode's in its own file.
    if (vent_mode == resvent_mode::kCpap && cpap && cpap->has("Press"))
        s.set_pressure = cpap->number("Press") / 100.0;
    if (vent_mode == resvent_mode::kApap && apap) {
        if (apap->has("PMin")) s.min_pressure = apap->number("PMin") / 100.0;
        if (apap->has("PMax")) s.max_pressure = apap->number("PMax") / 100.0;
    }
    if (comfort) {
        if (comfort->has("RampTime")) s.ramp_time = static_cast<int>(comfort->integer("RampTime"));
        if (comfort->has("RampPress")) s.ramp_pressure = comfort->number("RampPress") / 100.0;
        if (comfort->has("Humidity"))
            s.humidifier_level = static_cast<int>(comfort->integer("Humidity"));
        if (comfort->has("HeatTube")) s.tube_temp = static_cast<int>(comfort->integer("HeatTube"));
        // iPR is the machine's exhalation relief; its level is the one thing known.
        if (comfort->has("iPR")) s.flex_level = static_cast<int>(comfort->integer("iPR"));
    }
    return s;
}

// ── One session ─────────────────────────────────────────────────────────────

std::unique_ptr<ParsedSession> ResventParser::sessionFromFiles(
    const ResventSessionFiles& files, const ResventConfigFiles& config,
    const std::string& device_id, const std::string& device_name,
    std::vector<std::string>* problems) {
    char tag[16];
    const auto name = [&](const char* prefix, size_t part) {
        if (part) std::snprintf(tag, sizeof tag, "%s%02d_%02zu", prefix, files.number, part);
        else std::snprintf(tag, sizeof tag, "%s%02d", prefix, files.number);
        return std::string(tag);
    };

    // The waveform: every part that verifies, joined in order.
    std::vector<double> flow, pressure;
    std::optional<WallClock> first_start;
    int records = 0;
    for (size_t i = 0; i < files.waveforms.size(); ++i) {
        std::string why;
        const auto w = parseResventSignals(bytesOf(files.waveforms[i]), files.waveforms[i].size(), &why);
        if (!w) {
            note(problems, name("W", i + 1) + ": " + why);
            continue;
        }
        const ResventChannel* f = w->channel("Flow");
        const ResventChannel* p = w->channel("Pressure");
        if (!f || f->samples_per_record != kResventWaveHz * w->seconds_per_record) {
            note(problems, name("W", i + 1) + ": no 25 Hz Flow channel");
            continue;
        }
        if (!first_start) first_start = w->start;
        flow.insert(flow.end(), f->values.begin(), f->values.end());
        if (p && p->values.size() == f->values.size())
            pressure.insert(pressure.end(), p->values.begin(), p->values.end());
        records += w->records;
    }
    if (!first_start || flow.empty()) return nullptr;
    if (pressure.size() != flow.size()) pressure.clear();

    auto session = std::make_unique<ParsedSession>();
    session->device_id = device_id;
    session->device_name = device_name;
    session->manufacturer = DeviceManufacturer::RESVENT;
    const auto start = wallClockLabel(*first_start);
    const int wave_seconds = static_cast<int>(flow.size() / kResventWaveHz);

    std::optional<ResventKeyValues> stat;
    if (!files.stat.empty()) {
        std::string why;
        stat = parseResventKeyValues(bytesOf(files.stat), files.stat.size(), &why);
        if (!stat) note(problems, name("STAT", 0) + ": " + why);
    }
    const long long used = stat ? stat->integer("secUsed") : 0;
    session->session_start = start;
    session->duration_seconds = used > 0 ? static_cast<int>(used) : wave_seconds;
    session->session_end = start + std::chrono::seconds(*session->duration_seconds);
    session->data_records = records;
    session->file_complete = true;
    session->status = ParsedSession::Status::COMPLETED;

    if (const auto sys = keyValuesOf(config.syscfg)) {
        session->product_name = sys->text("models");
        session->serial_number = sys->text("sn");
    }

    // The trends, by the minute their sample falls in.
    std::map<long long, MinuteTrends> trend_minutes;
    for (size_t i = 0; i < files.trends.size(); ++i) {
        std::string why;
        const auto p = parseResventSignals(bytesOf(files.trends[i]), files.trends[i].size(), &why);
        if (!p) {
            note(problems, name("P", i + 1) + ": " + why);
            continue;
        }
        const double offset =
            std::chrono::duration<double>(wallClockLabel(p->start) - start).count();
        const auto each = [&](const char* channel, Accum MinuteTrends::*into, bool skip_zero,
                              std::vector<double>* native) {
            const ResventChannel* c = p->channel(channel);
            if (!c || c->rate_hz <= 0) return;
            for (size_t k = 0; k < c->values.size(); ++k) {
                const double v = c->values[k];
                if (native) native->push_back(v);
                if (skip_zero && v == 0) continue;
                const double at = offset + static_cast<double>(k) / c->rate_hz;
                if (at < 0) continue;
                (trend_minutes[static_cast<long long>(at / 60.0)].*into).add(v);
            }
        };
        each("Press", &MinuteTrends::press, false, &session->native_samples.therapy);
        each("Leak", &MinuteTrends::leak, false, &session->native_samples.leak);
        // A zero in these is "no breath measured", not a reading.
        each("Vt", &MinuteTrends::vt, true, nullptr);
        each("MV", &MinuteTrends::mv, true, nullptr);
        each("RR", &MinuteTrends::rr, true, nullptr);
        each("Ti", &MinuteTrends::ti, true, nullptr);
        each("I:E", &MinuteTrends::ie, true, nullptr);

        // SpO2 and pulse, only where an oximeter was attached.
        const ResventChannel* spo2 = p->channel("SpO2");
        const ResventChannel* pr = p->channel("PR");
        const size_t count = std::max(spo2 ? spo2->values.size() : 0, pr ? pr->values.size() : 0);
        for (size_t k = 0; k < count; ++k) {
            const double o = spo2 && k < spo2->values.size() ? spo2->values[k] : 0;
            const double h = pr && k < pr->values.size() ? pr->values[k] : 0;
            if (o <= 0 && h <= 0) continue;
            const double rate = spo2 ? spo2->rate_hz : pr->rate_hz;
            VitalSample v(wallClockLabel(p->start) +
                          std::chrono::milliseconds(static_cast<long long>(1000.0 * k / rate)));
            if (o > 0) v.spo2 = o;
            if (h > 0) v.heart_rate = static_cast<int>(std::lround(h));
            session->vitals.push_back(v);
        }
    }

    // One row a minute: the waveform's own figures, then the machine's trends.
    const int per_minute = 60 * kResventWaveHz;
    const auto breaths = EDFParser::detectBreaths(flow, kResventWaveHz);
    std::map<long long, std::vector<EDFParser::BreathCycle>> breaths_by_minute;
    for (const auto& b : breaths) breaths_by_minute[b.start_idx / per_minute].push_back(b);

    const long long minutes = static_cast<long long>((flow.size() + per_minute - 1) / per_minute);
    for (long long index = 0; index < minutes; ++index) {
        BreathingSummary row(start + std::chrono::minutes(index));
        const size_t lo = static_cast<size_t>(index) * per_minute;
        const size_t hi = std::min(flow.size(), lo + per_minute);

        Accum f, p;
        for (size_t i = lo; i < hi; ++i) f.add(flow[i]);
        row.avg_flow_rate = f.sum / f.n;
        row.max_flow_rate = f.hi;
        row.min_flow_rate = f.lo;
        row.pressure_measured = !pressure.empty();
        if (row.pressure_measured) {
            for (size_t i = lo; i < hi; ++i) p.add(pressure[i]);
            row.avg_pressure = p.sum / p.n;
            row.max_pressure = p.hi;
            row.min_pressure = p.lo;
        }

        const auto mine = breaths_by_minute.find(index);
        EDFParser::calculateRespiratoryMetrics(
            flow, pressure,
            mine == breaths_by_minute.end() ? std::vector<EDFParser::BreathCycle>{} : mine->second,
            kResventWaveHz, static_cast<int>(index), row);

        // The machine's own figures replace the ones worked out from the flow.
        const auto t = trend_minutes.find(index);
        if (t != trend_minutes.end()) {
            const MinuteTrends& m = t->second;
            if (m.press.n) row.therapy_pressure = m.press.mean();
            if (m.leak.n) {
                row.leak_rate = m.leak.mean();
                row.leak_min = m.leak.lo;
                row.leak_max = m.leak.hi;
            }
            if (m.rr.n) row.respiratory_rate = m.rr.mean();
            if (m.vt.n) row.tidal_volume = m.vt.mean();
            if (m.mv.n) row.minute_ventilation = m.mv.mean();
            if (m.ti.n) row.inspiratory_time = m.ti.mean();
            if (m.ie.n) {
                row.ie_ratio = m.ie.mean();   // Ti over Te, as the machine writes it
                if (m.ti.n && *row.ie_ratio > 0)
                    row.expiratory_time = *row.inspiratory_time / *row.ie_ratio;
            }
        }
        session->breathing_summary.push_back(row);
    }
    session->has_summary = !session->breathing_summary.empty();

    session->breaths.reserve(breaths.size());
    for (const auto& b : breaths) {
        Breath out;
        out.onset = start + std::chrono::microseconds(
                                static_cast<long long>(b.start_idx * (1e6 / kResventWaveHz)));
        out.tidal_volume = b.tidal_volume;
        out.inspiratory_time = b.inspiratory_time;
        out.expiratory_time = b.expiratory_time;
        out.flow_limitation = b.flow_limitation;
        session->breaths.push_back(out);
    }

    // Events: the machine's. An id not measured yet is kept, in no index (SDD-004).
    if (!files.events.empty()) {
        std::string why;
        const auto events = parseResventEvents(bytesOf(files.events), files.events.size(), &why);
        if (!events) note(problems, name("EV", 0) + ": " + why);
        else
            for (const auto& e : *events) {
                const bool obstructive = e.id == resvent_event::kObstructiveApnea;
                SleepEvent out(obstructive ? EventType::OBSTRUCTIVE : EventType::OTHER,
                               resventStampLabel(e.start), static_cast<double>(e.duration_s));
                if (!obstructive) {
                    out.details = "resvent id " + std::to_string(e.id);
                    ++session->parse_warnings;
                }
                session->events.push_back(out);
            }
    }
    std::sort(session->events.begin(), session->events.end(),
              [](const SleepEvent& a, const SleepEvent& b) { return a.timestamp < b.timestamp; });
    session->has_events = !session->events.empty();

    // Alarms have only been seen empty; one with content is said, not read.
    if (files.alarms.size() > 4) {
        note(problems, name("ALM", 0) + ": alarms present, not read");
        ++session->parse_warnings;
    }

    std::optional<int> mode;
    if (stat) {
        MachineReportedCounts counts;
        counts.obstructive_apneas = static_cast<int>(stat->integer("cntOAI"));
        counts.clear_airway_apneas = static_cast<int>(stat->integer("cntCAI"));
        counts.hypopneas = static_cast<int>(stat->integer("cntHI"));
        counts.reras = static_cast<int>(stat->integer("cntRERA"));
        session->machine_reported = counts;
        if (stat->has("VentMode")) mode = static_cast<int>(stat->integer("VentMode"));
    }
    session->settings = settingsFrom(config, mode);

    session->calculateMetrics();
    return session;
}

// ── A day folder ────────────────────────────────────────────────────────────

std::vector<std::unique_ptr<ParsedSession>> ResventParser::parseDay(
    const std::string& day_dir, const std::string& device_id, const std::string& device_name,
    std::vector<std::string>* problems) {
    std::vector<std::unique_ptr<ParsedSession>> out;
    std::error_code ec;
    std::vector<std::string> names;
    for (const auto& e : fs::directory_iterator(day_dir, ec))
        if (e.is_regular_file(ec)) names.push_back(e.path().filename().string());
    if (ec) {
        note(problems, "folder could not be read");
        return out;
    }
    std::sort(names.begin(), names.end());

    std::map<int, ResventSessionFiles> sessions;
    for (const auto& name : names) {
        std::string bytes;
        if (!readFile(fs::path(day_dir) / name, bytes)) {
            note(problems, name + ": could not be read");
            continue;
        }
        fileInto(sessions, upper(name), std::move(bytes));
    }

    // THERAPY/CONFIG, three folders up from THERAPY/RECORD/<yyyymm>/<dd>.
    ResventConfigFiles config;
    const fs::path cfg = fs::path(day_dir) / ".." / ".." / ".." / "CONFIG";
    readFile(cfg / "TCTRL", config.tctrl);
    readFile(cfg / "COMFORT", config.comfort);
    readFile(cfg / "N_CPAP", config.cpap);
    readFile(cfg / "N_APAP", config.apap);
    readFile(cfg / "SYSCFG", config.syscfg);

    for (const auto& [number, files] : sessions) {
        if (files.waveforms.empty()) {
            note(problems, "session " + std::to_string(number) + ": no waveform file");
            continue;
        }
        if (auto s = sessionFromFiles(files, config, device_id, device_name, problems))
            out.push_back(std::move(s));
    }
    return out;
}

std::vector<std::string> ResventParser::listDays(const std::string& card_root) {
    std::vector<std::string> out;
    std::error_code ec;
    const fs::path record = fs::path(card_root) / "THERAPY" / "RECORD";
    for (const auto& month : fs::directory_iterator(record, ec)) {
        if (!month.is_directory(ec)) continue;
        std::error_code ec2;
        for (const auto& day : fs::directory_iterator(month.path(), ec2))
            if (day.is_directory(ec2)) out.push_back(day.path().string());
    }
    std::sort(out.begin(), out.end());
    return out;
}

std::unique_ptr<ParsedSession> ResventParser::parseSession(
    const std::string& session_dir, const std::string& device_id, const std::string& device_name,
    std::optional<std::chrono::system_clock::time_point> session_start) {
    auto day = parseDay(session_dir, device_id, device_name);
    if (day.empty()) return nullptr;
    if (session_start)
        for (auto& s : day)
            if (s->session_start == session_start) return std::move(s);
    return std::move(day.front());
}

std::unique_ptr<ParsedSession> ResventParser::parseSessionFromBuffers(
    const std::map<std::string, std::pair<const uint8_t*, size_t>>& buffers,
    const std::string& device_id, const std::string& device_name, const std::string&) {
    std::map<int, ResventSessionFiles> sessions;
    ResventConfigFiles config;
    // std::map hands the keys sorted, so a session's parts arrive in order.
    for (const auto& [key, buf] : buffers) {
        if (!buf.first) continue;
        const auto slash = key.find_last_of("/\\");
        const std::string name = upper(slash == std::string::npos ? key : key.substr(slash + 1));
        std::string bytes(reinterpret_cast<const char*>(buf.first), buf.second);
        if (name == "TCTRL") config.tctrl = std::move(bytes);
        else if (name == "COMFORT") config.comfort = std::move(bytes);
        else if (name == "N_CPAP") config.cpap = std::move(bytes);
        else if (name == "N_APAP") config.apap = std::move(bytes);
        else if (name == "SYSCFG") config.syscfg = std::move(bytes);
        else fileInto(sessions, name, std::move(bytes));
    }
    for (const auto& [number, files] : sessions)
        if (!files.waveforms.empty())
            return sessionFromFiles(files, config, device_id, device_name);
    return nullptr;
}

// ── Detection ───────────────────────────────────────────────────────────────

bool isResventRecordPath(const std::string& path) {
    std::vector<std::string> parts;
    std::string part;
    for (const char c : path) {
        if (c == '/' || c == '\\') {
            if (!part.empty()) parts.push_back(upper(part));
            part.clear();
        } else {
            part.push_back(c);
        }
    }
    if (!part.empty()) parts.push_back(upper(part));
    for (size_t i = 0; i + 4 < parts.size(); ++i) {
        if (parts[i] != "THERAPY" || parts[i + 1] != "RECORD") continue;
        if (parts[i + 2].size() != 6 || !allDigits(parts[i + 2])) continue;
        if (parts[i + 3].size() != 2 || !allDigits(parts[i + 3])) continue;
        int session = 0, piece = 0;
        const std::string& name = parts[i + 4];
        if (name == "STAT" || numbered(name, "W", true, session, piece)) return true;
    }
    return false;
}

std::unique_ptr<ISessionParser> createResventParser() {
    return std::make_unique<ResventParser>();
}

}  // namespace cpapdash::parser
