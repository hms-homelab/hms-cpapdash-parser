#ifdef CPAPDASH_WITH_LOWENSTEIN

// SDD-015: prisma files written as the machine writes them. See the header.

#include "cpapdash/parser/PrismaCardWriter.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <set>

namespace cpapdash::parser {

namespace fs = std::filesystem;

namespace {

// ── civil time on an epoch that IS the machine's wall clock ────────────────
//
// The machine writes local time as if it were UTC (its JSON epochs, the event
// file's comment), so every instant here is broken down as UTC arithmetic. No
// time zone is consulted, ever.

struct Civil { int y, mo, d, h, mi, s; };

Civil civilFromMs(int64_t ms) {
    int64_t secs = ms >= 0 ? ms / 1000 : -((-ms + 999) / 1000);
    int64_t days = secs >= 0 ? secs / 86400 : -((-secs + 86399) / 86400);
    int64_t rem = secs - days * 86400;
    // Howard Hinnant's civil_from_days.
    days += 719468;
    const int64_t era = (days >= 0 ? days : days - 146096) / 146097;
    const unsigned doe = static_cast<unsigned>(days - era * 146097);
    const unsigned yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
    const int64_t y = static_cast<int64_t>(yoe) + era * 400;
    const unsigned doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
    const unsigned mp = (5 * doy + 2) / 153;
    const unsigned d = doy - (153 * mp + 2) / 5 + 1;
    const unsigned m = mp < 10 ? mp + 3 : mp - 9;
    Civil c;
    c.y = static_cast<int>(y + (m <= 2));
    c.mo = static_cast<int>(m);
    c.d = static_cast<int>(d);
    c.h = static_cast<int>(rem / 3600);
    c.mi = static_cast<int>((rem % 3600) / 60);
    c.s = static_cast<int>(rem % 60);
    return c;
}

int64_t daysFromCivil(int y, unsigned m, unsigned d) {
    y -= m <= 2;
    const int64_t era = (y >= 0 ? y : y - 399) / 400;
    const unsigned yoe = static_cast<unsigned>(y - era * 400);
    const unsigned doy = (153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + d - 1;
    const unsigned doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    return era * 146097 + static_cast<int64_t>(doe) - 719468;
}

std::string two(int v) { char b[8]; std::snprintf(b, sizeof b, "%02d", v); return b; }

void field(std::vector<uint8_t>& out, const std::string& value, size_t width) {
    std::string s = value.substr(0, width);
    s.append(width - s.size(), ' ');
    out.insert(out.end(), s.begin(), s.end());
}

// Right-aligned, as the machine writes the "#s" and "#1"/"#2" markers.
void fieldRight(std::vector<uint8_t>& out, const std::string& value, size_t width) {
    std::string s = value.substr(0, width);
    s.insert(0, width - s.size(), ' ');
    out.insert(out.end(), s.begin(), s.end());
}

bool allDigits(const std::string& s) {
    return !s.empty() && std::all_of(s.begin(), s.end(), [](unsigned char c) { return std::isdigit(c); });
}

std::string lower(std::string s) {
    for (auto& c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return s;
}

std::string baseName(const std::string& p) {
    const auto slash = p.find_last_of("/\\");
    return slash == std::string::npos ? p : p.substr(slash + 1);
}

std::vector<uint8_t> bytesOf(const std::string& s) { return {s.begin(), s.end()}; }

std::string pad(int v, int width) {
    std::string s = std::to_string(v);
    if (static_cast<int>(s.size()) < width) s.insert(0, width - s.size(), '0');
    return s;
}

}  // namespace

// ── CRC-32 (the zlib one, as every ZIP reader checks it) ────────────────────

uint32_t PrismaCardWriter::crc32(const uint8_t* data, size_t len) {
    static uint32_t table[256];
    static bool ready = false;
    if (!ready) {
        for (uint32_t i = 0; i < 256; ++i) {
            uint32_t c = i;
            for (int k = 0; k < 8; ++k) c = (c & 1) ? 0xEDB88320u ^ (c >> 1) : c >> 1;
            table[i] = c;
        }
        ready = true;
    }
    uint32_t c = 0xFFFFFFFFu;
    for (size_t i = 0; i < len; ++i) c = table[(c ^ data[i]) & 0xFF] ^ (c >> 8);
    return c ^ 0xFFFFFFFFu;
}

// ── clocks and names ────────────────────────────────────────────────────────

std::optional<int64_t> PrismaCardWriter::machineClockShiftMs(const std::string& base_datetime,
                                                             int64_t reader_utc_ms) {
    // "YYYYMMDDhhmmss,<offset s>": the machine's UTC, and its zone offset. Its
    // wall clock is the two added (machines doc §5).
    const auto comma = base_datetime.find(',');
    const std::string t = base_datetime.substr(0, comma);
    if (t.size() != 14 || !allDigits(t)) return std::nullopt;
    long long offset = 0;
    if (comma != std::string::npos) {
        const std::string o = base_datetime.substr(comma + 1);
        const bool neg = !o.empty() && o[0] == '-';
        const std::string digits = neg ? o.substr(1) : o;
        if (!allDigits(digits)) return std::nullopt;
        offset = std::stoll(digits) * (neg ? -1 : 1);
    }
    const int y = std::stoi(t.substr(0, 4));
    const unsigned mo = std::stoul(t.substr(4, 2)), d = std::stoul(t.substr(6, 2));
    const int h = std::stoi(t.substr(8, 2)), mi = std::stoi(t.substr(10, 2)),
              s = std::stoi(t.substr(12, 2));
    if (mo < 1 || mo > 12 || d < 1 || d > 31 || h > 23 || mi > 59 || s > 60) return std::nullopt;
    const int64_t machine_utc_ms =
        (daysFromCivil(y, mo, d) * 86400 + h * 3600 + mi * 60 + s) * 1000;
    return machine_utc_ms + offset * 1000 - reader_utc_ms;
}

std::string PrismaCardWriter::sleepDay(int64_t machine_ms) {
    const Civil c = civilFromMs(machine_ms - 12LL * 3600 * 1000);
    return pad(c.y, 4) + two(c.mo) + two(c.d);
}

std::string PrismaCardWriter::serialFolder(const std::string& serial) {
    std::string digits;
    for (char ch : serial) if (std::isdigit(static_cast<unsigned char>(ch))) digits += ch;
    if (digits.size() < 10) digits.insert(0, 10 - digits.size(), '0');
    return digits;
}

std::string PrismaCardWriter::shortSerial(const std::string& serial) {
    std::string digits;
    for (char ch : serial) if (std::isdigit(static_cast<unsigned char>(ch))) digits += ch;
    const auto nz = digits.find_first_not_of('0');
    return nz == std::string::npos ? "0" : digits.substr(nz);
}

// ── WMEDF ───────────────────────────────────────────────────────────────────

std::optional<WmedfChannel> PrismaCardWriter::channelLayout(const std::string& label) {
    // The SMART max's 12 channels exactly as its card carries them (SDD-015
    // §3.2), plus the prisma Line's BreathFrequency (W3).
    struct Row { const char *label, *transducer, *unit, *pmin, *pmax; int dmin, dmax, spr, width; };
    static const Row rows[] = {
        {"RespFlow", "Transducer RespFlow", "l/min", "-32768.0", "32767.0", -32768, 32767, 5, 2},
        {"LeakFlowBreath", "Transducer LeakFlowBreathMean", "l/min", "0.0", "255.0", 0, 255, 1, 1},
        {"ObstructLevel", "Transducer ObstructLevel", "%", "0.0", "255.0", 0, 255, 1, 1},
        {"Pressure", "Transducer Pressure", "hPa", "0.0", "25.5", 0, 255, 2, 1},
        {"CPAPPressure", "Transducer CPAPPressure", "hPa", "0.0", "25.5", 0, 255, 1, 1},
        {"PressureMeasured", "Transducer Pressure", "hPa", "0.0", "25.5", 0, 255, 2, 1},
        {"FlowFull", "Transducer FlowFull", "l/min", "-32768.0", "32767.0", -32768, 32767, 5, 2},
        {"rRMV", "Transducer rRMV", "%", "0.0", "255.0", 0, 255, 1, 1},
        {"SPRStatus", "Transducer SPRStatus", "-", "0.0", "255.0", 0, 255, 1, 1},
        {"IPAP", "Transducer IPAPPressure", "hPa", "0.0", "25.5", 0, 255, 1, 1},
        {"EPAP", "Transducer EPAPPressure", "hPa", "0.0", "25.5", 0, 255, 1, 1},
        {"rMVFluctuation", "Transducer rMVFluctuation", "", "0.0", "16.0", 0, 160, 1, 1},
        {"BreathFrequency", "Transducer BreathFrequency", "bpm", "-128.000", "127.0000", -128, 127, 1, 1},
    };
    for (const auto& r : rows) {
        if (label != r.label) continue;
        WmedfChannel c;
        c.label = r.label; c.transducer = r.transducer; c.unit = r.unit;
        c.phys_min = r.pmin; c.phys_max = r.pmax;
        c.dig_min = r.dmin; c.dig_max = r.dmax;
        c.samples_per_record = r.spr; c.width = r.width;
        return c;
    }
    return std::nullopt;
}

std::vector<uint8_t> PrismaCardWriter::wmedf(const std::vector<WmedfChannel>& channels,
                                             int64_t start_machine_ms, std::string* error) {
    auto fail = [&](const std::string& why) {
        if (error) *error = why;
        return std::vector<uint8_t>{};
    };
    if (channels.empty() || channels.size() > 99) return fail("wmedf: 1 to 99 channels");
    long long records = -1;
    for (const auto& c : channels) {
        if (c.samples_per_record <= 0 || (c.width != 1 && c.width != 2))
            return fail("wmedf: bad layout for " + c.label);
        if (c.samples.size() % c.samples_per_record != 0)
            return fail("wmedf: partial record in " + c.label);
        const long long n = static_cast<long long>(c.samples.size()) / c.samples_per_record;
        if (records >= 0 && n != records) return fail("wmedf: channels disagree on the record count");
        records = n;
    }
    if (records <= 0) return fail("wmedf: no record");

    const Civil t = civilFromMs(start_machine_ms);
    const int ns = static_cast<int>(channels.size());
    std::vector<uint8_t> out;
    out.reserve(256 + 256 * ns);
    field(out, "1", 8);
    field(out, "Patient Name", 80);
    // The SMART max leaves a blank weekday: six spaces after "at" (§3.2).
    field(out, "Recording start at      " + two(t.d) + "." + two(t.mo) + "." + pad(t.y, 4) + " " +
                   two(t.h) + ":" + two(t.mi) + ":" + two(t.s),
          80);
    field(out, two(t.d) + "." + two(t.mo) + "." + two(t.y % 100), 8);
    field(out, two(t.h) + "." + two(t.mi) + "." + two(t.s), 8);
    field(out, std::to_string(256 + 256 * ns), 8);
    fieldRight(out, "#s", 44);
    field(out, std::to_string(records), 8);
    field(out, "1", 8);
    field(out, std::to_string(ns), 4);
    for (const auto& c : channels) field(out, c.label, 16);
    for (const auto& c : channels) field(out, c.transducer, 80);
    for (const auto& c : channels) field(out, c.unit, 8);
    for (const auto& c : channels) field(out, c.phys_min, 8);
    for (const auto& c : channels) field(out, c.phys_max, 8);
    for (const auto& c : channels) field(out, std::to_string(c.dig_min), 8);
    for (const auto& c : channels) field(out, std::to_string(c.dig_max), 8);
    for (size_t i = 0; i < channels.size(); ++i) field(out, "None", 80);
    for (const auto& c : channels) field(out, std::to_string(c.samples_per_record), 8);
    for (const auto& c : channels) fieldRight(out, "#" + std::to_string(c.width), 32);

    for (long long r = 0; r < records; ++r) {
        for (const auto& c : channels) {
            for (int k = 0; k < c.samples_per_record; ++k) {
                int v = c.samples[static_cast<size_t>(r * c.samples_per_record + k)];
                v = std::clamp(v, c.dig_min, c.dig_max);
                if (c.width == 1) {
                    out.push_back(static_cast<uint8_t>(v & 0xFF));
                } else {
                    const uint16_t u = static_cast<uint16_t>(static_cast<int16_t>(v));
                    out.push_back(static_cast<uint8_t>(u & 0xFF));
                    out.push_back(static_cast<uint8_t>(u >> 8));
                }
            }
        }
    }
    return out;
}

// ── configuration JSON: the cfg map only ────────────────────────────────────

std::map<int, long long> PrismaCardWriter::configurationCfg(const std::string& json) {
    // The object after the top-level "cfg" key: {"<id>":<integer>,...}. A
    // configuration nested as a string (the statistics day's snapshot) is not
    // read here; the caller passes the configuration itself.
    std::map<int, long long> out;
    size_t pos = 0;
    while ((pos = json.find("\"cfg\"", pos)) != std::string::npos) {
        size_t k = pos + 5;
        while (k < json.size() && std::isspace(static_cast<unsigned char>(json[k]))) ++k;
        if (k < json.size() && json[k] == ':') {
            ++k;
            while (k < json.size() && std::isspace(static_cast<unsigned char>(json[k]))) ++k;
            if (k < json.size() && json[k] == '{') break;
        }
        pos = k;
    }
    if (pos == std::string::npos) return out;
    size_t k = json.find('{', pos);
    const size_t end = json.find('}', k);
    if (k == std::string::npos || end == std::string::npos) return out;
    const std::string body = json.substr(k + 1, end - k - 1);
    size_t i = 0;
    while (i < body.size()) {
        const size_t q1 = body.find('"', i);
        if (q1 == std::string::npos) break;
        const size_t q2 = body.find('"', q1 + 1);
        if (q2 == std::string::npos) break;
        const std::string key = body.substr(q1 + 1, q2 - q1 - 1);
        size_t c = body.find(':', q2);
        if (c == std::string::npos) break;
        ++c;
        while (c < body.size() && std::isspace(static_cast<unsigned char>(body[c]))) ++c;
        size_t e = c;
        if (e < body.size() && (body[e] == '-' || body[e] == '+')) ++e;
        while (e < body.size() && std::isdigit(static_cast<unsigned char>(body[e]))) ++e;
        if (allDigits(key) && e > c && std::isdigit(static_cast<unsigned char>(body[e - 1])))
            out[std::stoi(key)] = std::stoll(body.substr(c, e - c));
        i = e;
    }
    return out;
}

// ── event XML ───────────────────────────────────────────────────────────────

std::string PrismaCardWriter::eventXml(int64_t start_machine_ms, int end_tenths,
                                       const std::string& configuration, bool mark_reduced) {
    // The cfg ids a SMART max lists at a run's start, in its order (13 twice,
    // as it writes them), §3.3. An id the configuration lacks is left out.
    static const int kStartIds[] = {6, 9, 10, 11, 12, 13, 16, 17, 18, 19, 13, 14, 15, 21, 38};
    const auto cfg = configurationCfg(configuration);
    std::string x = "<?xml version=\"1.0\" encoding=\"utf-8\"?>\n";
    // The machine's comment: the run start on its wall clock, minus 12 h.
    x += "<!-- started " + std::to_string((start_machine_ms / 1000) - 12LL * 3600) + " -->\n";
    if (mark_reduced) x += "<!-- written from Bluetooth: no flow, no timed events -->\n";
    x += "<desc>\n";
    for (int id : kStartIds) {
        auto it = cfg.find(id);
        if (it == cfg.end()) continue;
        x += "<DeviceEvent  DeviceEventID=\"0\" Time=\"0\" ParameterID=\"" + std::to_string(id) +
             "\" NewValue=\"" + std::to_string(it->second) + "\"/>\n";
    }
    x += "<RespEvent RespEventID = \"1230\" EndTime = \"1\" Duration = \"10\" Pressure = \"0\" Strength = \"0\"/>\n";
    x += "<RespEvent RespEventID = \"1231\" EndTime = \"" + std::to_string(std::max(1, end_tenths)) +
         "\" Duration = \"10\" Pressure = \"0\" Strength = \"1\"/>\n";
    x += "</desc>";
    return x;
}

// ── ZIP (STORE) ─────────────────────────────────────────────────────────────

std::vector<uint8_t> PrismaCardWriter::zip(const std::map<std::string, std::vector<uint8_t>>& files,
                                           int64_t stamp_machine_ms) {
    auto u16 = [](std::vector<uint8_t>& v, uint16_t x) {
        v.push_back(static_cast<uint8_t>(x & 0xFF));
        v.push_back(static_cast<uint8_t>(x >> 8));
    };
    auto u32 = [&](std::vector<uint8_t>& v, uint32_t x) {
        u16(v, static_cast<uint16_t>(x & 0xFFFF));
        u16(v, static_cast<uint16_t>(x >> 16));
    };
    uint16_t dos_time = 0, dos_date = (0 << 9) | (1 << 5) | 1;   // 1980-01-01 00:00
    if (stamp_machine_ms > 0) {
        const Civil c = civilFromMs(stamp_machine_ms);
        if (c.y >= 1980 && c.y <= 2107) {
            dos_time = static_cast<uint16_t>((c.h << 11) | (c.mi << 5) | (c.s / 2));
            dos_date = static_cast<uint16_t>(((c.y - 1980) << 9) | (c.mo << 5) | c.d);
        }
    }
    std::vector<uint8_t> out, central;
    uint16_t count = 0;
    for (const auto& [name, data] : files) {
        const uint32_t offset = static_cast<uint32_t>(out.size());
        const uint32_t crc = crc32(data.data(), data.size());
        const uint32_t size = static_cast<uint32_t>(data.size());
        // Local file header.
        u32(out, 0x04034b50); u16(out, 20); u16(out, 0x0800); u16(out, 0);
        u16(out, dos_time); u16(out, dos_date); u32(out, crc); u32(out, size); u32(out, size);
        u16(out, static_cast<uint16_t>(name.size())); u16(out, 0);
        out.insert(out.end(), name.begin(), name.end());
        out.insert(out.end(), data.begin(), data.end());
        // Central directory entry.
        u32(central, 0x02014b50); u16(central, 20); u16(central, 20); u16(central, 0x0800);
        u16(central, 0); u16(central, dos_time); u16(central, dos_date); u32(central, crc);
        u32(central, size); u32(central, size); u16(central, static_cast<uint16_t>(name.size()));
        u16(central, 0); u16(central, 0); u16(central, 0); u16(central, 0); u32(central, 0);
        u32(central, offset);
        central.insert(central.end(), name.begin(), name.end());
        ++count;
    }
    const uint32_t cd_offset = static_cast<uint32_t>(out.size());
    out.insert(out.end(), central.begin(), central.end());
    u32(out, 0x06054b50); u16(out, 0); u16(out, 0); u16(out, count); u16(out, count);
    u32(out, static_cast<uint32_t>(central.size())); u32(out, cd_offset); u16(out, 0);
    return out;
}

// ── the Bluetooth-only night ────────────────────────────────────────────────

PrismaTree PrismaCardWriter::smartFromBle(const PrismaBleNight& night,
                                          const PrismaWriteOptions& options) {
    PrismaTree tree;
    const std::string folder = serialFolder(night.serial);
    if (folder == "0000000000") { tree.error = "no serial"; return tree; }
    if (night.configuration.empty()) { tree.error = "no configuration"; return tree; }

    // Root files: the machine's own bytes, as received (§5.3).
    tree.files["config.pscfg"] = bytesOf(night.configuration);
    if (!night.statistics.empty()) tree.files["statistic.psstat"] = bytesOf(night.statistics);
    else tree.warnings.push_back("no statistics: statistic.psstat not written");
    if (!night.bundle.empty() && night.bundle_matches_card)
        tree.files["Upload_" + shortSerial(night.serial) + ".pscloud"] = bytesOf(night.bundle);
    else if (!night.bundle.empty())
        tree.warnings.push_back("bundle not shown equal to the card's: .pscloud not written (W5)");

    // Split each run at gaps longer than max_gap_seconds (W9); a shorter gap,
    // and the cloud's odd seconds (W11), hold the last value.
    struct Piece { int64_t start_s; std::vector<const PrismaBleSecond*> slots; int64_t edge_end_ms; };
    std::vector<Piece> pieces;
    for (const auto& run : night.runs) {
        std::vector<const PrismaBleSecond*> secs;
        for (const auto& s : run.seconds) secs.push_back(&s);
        std::sort(secs.begin(), secs.end(),
                  [](auto* a, auto* b) { return a->machine_ms < b->machine_ms; });
        Piece cur{0, {}, 0};
        int64_t last_s = 0;
        for (const auto* s : secs) {
            const int64_t sec = s->machine_ms / 1000;
            if (!cur.slots.empty() && sec == last_s) { cur.slots.back() = s; continue; }  // same second: newest
            if (!cur.slots.empty() && sec - last_s > options.max_gap_seconds) {
                cur.edge_end_ms = (last_s + 1) * 1000;
                pieces.push_back(std::move(cur));
                cur = Piece{0, {}, 0};
            }
            if (cur.slots.empty()) cur.start_s = sec;
            else for (int64_t g = last_s + 1; g < sec; ++g) cur.slots.push_back(cur.slots.back());
            cur.slots.push_back(s);
            last_s = sec;
        }
        if (cur.slots.empty()) {
            tree.warnings.push_back("a run with no live second: no signal file");
            continue;
        }
        cur.edge_end_ms = run.end_machine_ms;
        pieces.push_back(std::move(cur));
    }
    if (pieces.empty()) {
        tree.warnings.push_back("no run with live seconds: root files only");
        return tree;
    }

    const std::string day = !night.sleep_day.empty() ? night.sleep_day
                                                     : sleepDay(pieces.front().start_s * 1000);
    const std::string dir = folder + "/" + day + "/" + pad(options.first_folder, 4) + "/";
    int run_no = options.first_run;
    for (const auto& p : pieces) {
        const int records = static_cast<int>(p.slots.size());
        auto pressure = *channelLayout("Pressure");
        auto leak = *channelLayout("LeakFlowBreath");
        auto rate = *channelLayout("BreathFrequency");
        // Hold the last value a field had; a field never sent in the piece is 0.
        int hp = 0, hl = 0, hb = 0;
        for (const auto* s : p.slots) {
            if (s->p) hp = static_cast<int>(std::lround(*s->p / 10.0));   // hPa x 100 -> 0.1 hPa
            if (s->lfm) hl = *s->lfm;
            if (s->bf) hb = *s->bf;
            pressure.samples.push_back(hp);
            pressure.samples.push_back(hp);
            leak.samples.push_back(hl);
            rate.samples.push_back(hb);
        }
        std::string why;
        auto sig = wmedf({pressure, leak, rate}, p.start_s * 1000, &why);
        if (sig.empty()) { tree.error = why; tree.files.clear(); return tree; }
        // 1231 at the run's end in tenths: the heard stop when it falls inside the
        // recording's last second, else the record count (§3.3).
        int end_tenths = records * 10;
        if (p.edge_end_ms > 0) {
            const int64_t t = (p.edge_end_ms - p.start_s * 1000) / 100;
            if (t >= records * 10 && t <= records * 10 + 9) end_tenths = static_cast<int>(t);
        }
        const std::string nnn = pad(run_no++, 3);
        tree.files[dir + "signal_" + nnn + ".wmedf"] = std::move(sig);
        tree.files[dir + "event_" + nnn + ".xml"] =
            bytesOf(eventXml(p.start_s * 1000, end_tenths, night.configuration, options.mark_reduced));
    }
    return tree;
}

// ── a night from the machine's own files ────────────────────────────────────

PrismaTree PrismaCardWriter::fromHeld(const std::vector<PrismaHeldFile>& held,
                                      const PrismaBleNight* ble) {
    PrismaTree tree;
    for (const auto& f : held) {
        std::string p = f.card_path;
        std::replace(p.begin(), p.end(), '\\', '/');
        while (!p.empty() && p.front() == '/') p.erase(0, 1);
        if (p.empty() || p.find("..") != std::string::npos) {
            tree.warnings.push_back("held file with no usable card path: " + f.card_path);
            continue;
        }
        if (tree.files.count(p)) {
            tree.warnings.push_back("two held copies of " + p + ": the first kept");
            continue;
        }
        tree.files[p] = f.bytes;
    }
    if (tree.files.empty()) { tree.error = "no held file"; return tree; }
    // Only what is missing: the SMART max root files, when the night came over
    // Bluetooth too. The held copy always wins.
    if (ble) {
        auto add = [&](const std::string& name, const std::string& text, bool allowed) {
            if (!allowed || text.empty() || tree.files.count(name)) return;
            tree.files[name] = bytesOf(text);
            tree.warnings.push_back(name + " taken from Bluetooth (not held)");
        };
        add("config.pscfg", ble->configuration, true);
        add("statistic.psstat", ble->statistics, true);
        add("Upload_" + shortSerial(ble->serial) + ".pscloud", ble->bundle, ble->bundle_matches_card);
    }
    return tree;
}

// ── a prisma Line's containers ──────────────────────────────────────────────

std::string PrismaCardWriter::linePath(const std::string& filename, const std::string& date) {
    const std::string name = baseName(filename);
    const std::string l = lower(name);
    if (l.empty()) return "";
    if (l == "device.xml" || l == "configuration.xml" || l == "config_notifications.ini" ||
        l == "config_operatingtime.ini")
        return "mnt/flash/conf/" + l;
    if (l == "statistics_year.bin") return "mnt/flash/data/statistics/statistics_year.bin";
    if (l == "therapy_hash.txt") return "mnt/flash/data/therapy/therapy_hash.txt";
    if (date.size() != 8 || !allDigits(date)) return "";
    if (l.size() > 6 && l.rfind("signal_", 0) == 0 && l.substr(l.size() - 6) == ".wmedf")
        return "mnt/flash/data/therapy/signals/" + date + "/" + name;
    if (l.rfind("event_", 0) == 0 && l.size() > 4 && l.substr(l.size() - 4) == ".xml")
        return "mnt/flash/data/therapy/events/" + date + "/" + name;
    if (l == "trendcurves.tc") return "mnt/flash/data/therapy/trendcurves/" + date + "/trendCurves.tc";
    return "";
}

PrismaTree PrismaCardWriter::lineContainers(const std::vector<PrismaHeldFile>& held,
                                            const std::string& date,
                                            const std::optional<std::vector<uint8_t>>& held_pcfg) {
    PrismaTree tree;
    std::map<std::string, std::vector<uint8_t>> data, conf;
    for (const auto& f : held) {
        std::string inner = f.card_path;
        std::replace(inner.begin(), inner.end(), '\\', '/');
        if (inner.rfind("mnt/flash/", 0) != 0) inner = linePath(f.card_path, date);
        if (inner.empty()) {
            tree.warnings.push_back("not placed in a container: " + f.card_path);
            continue;
        }
        auto& bucket = inner.rfind("mnt/flash/conf/", 0) == 0 ? conf : data;
        if (!bucket.count(inner)) bucket[inner] = f.bytes;
    }
    // therapy.pdat carries the conf tree too, as the machine's does.
    std::map<std::string, std::vector<uint8_t>> pdat = data;
    for (const auto& [k, v] : conf) pdat[k] = v;
    bool any_night = false;
    for (const auto& [k, v] : data)
        if (k.rfind("mnt/flash/data/therapy/signals/", 0) == 0) any_night = true;
    if (!any_night) { tree.error = "no night in the therapy tree"; return tree; }
    if (!data.count("mnt/flash/data/therapy/therapy_hash.txt"))
        tree.warnings.push_back("therapy_hash.txt not held: left out (W14)");
    tree.files["therapy.pdat"] = zip(pdat);
    if (held_pcfg) {
        tree.files["config.pcfg"] = *held_pcfg;
    } else if (!conf.empty()) {
        tree.files["config.pcfg"] = zip(conf);
        tree.warnings.push_back("config.pcfg built from the conf tree (no real one held, W14)");
    } else {
        tree.warnings.push_back("no conf tree: config.pcfg not written");
    }
    return tree;
}

// ── writing a tree ──────────────────────────────────────────────────────────

bool PrismaCardWriter::write(const PrismaTree& tree, const std::string& card_root,
                             std::string* error) {
    if (!tree.ok()) { if (error) *error = tree.error; return false; }
    std::error_code ec;
    for (const auto& [rel, bytes] : tree.files) {
        const fs::path p = fs::path(card_root) / rel;
        fs::create_directories(p.parent_path(), ec);
        if (ec) { if (error) *error = "mkdir " + p.parent_path().string(); return false; }
        std::ofstream out(p, std::ios::binary | std::ios::trunc);
        out.write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
        if (!out) { if (error) *error = "write " + p.string(); return false; }
    }
    return true;
}

}  // namespace cpapdash::parser

#endif  // CPAPDASH_WITH_LOWENSTEIN
