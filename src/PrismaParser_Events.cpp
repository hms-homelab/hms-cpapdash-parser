#ifdef CPAPDASH_WITH_LOWENSTEIN

#include "cpapdash/parser/PrismaParser.h"
#include <fstream>
#include <iostream>
#include <regex>
#include <cstdlib>
#include <cctype>

namespace cpapdash::parser {

// ── RespEventID -> EventType ────────────────────────────────────────────────

std::optional<EventType> PrismaParser::mapRespEventId(int id) {
    switch (id) {
        case 101: return EventType::OBSTRUCTIVE;
        case 102: return EventType::CENTRAL;
        case 103: case 105: case 106:
                  return EventType::APNEA;
        case 111: case 112: case 113:
                  return EventType::HYPOPNEA;
        case 121: return EventType::RERA;
        case 131: return EventType::VIBRATORY_SNORE;
        case 151: return EventType::FLOW_LIMITATION;
        case 161: return EventType::LARGE_LEAK;
        case 181: return EventType::CSR;
        // Named, still in no index: therapy start and end (respEventName).
        case 1230: case 1231:
                  return EventType::OTHER;
        default:  break;
    }
    // Seen, meaning open (ingest SDD-064 D4): kept, in no index.
    if (isKnownUnnamedRespEventId(id)) return EventType::OTHER;
    return std::nullopt;
}

// ingest SDD-064 §1: a SMART max (fw 3.19) wrote these on the bench, 2026-11-30.
// 330 twice inside a short run; 1230, 1240 and 1241 together at the run's
// start (EndTime 1); 231 once across most of the run, 1008 once, and 1231 with
// 1240 and 1241 again at its end. What each one means is not established, so none is named
// and none may count toward an index: an apnea or hypopnea guessed from a
// number is worse than a missing one. Named later from a real night beside the
// maker's own view of it.
//
// hms-cpap SDD-085 amendment A (2026-12-01): 1230 and 1231 are NAMED now.
// All nine runs of night 20261130 open with 1230+1240+1241 and close with
// 1231+1240+1241, and the first 1230 sat ~19 s from the machine's own
// Bluetooth "therapy" (start), the card clock being that far ahead. So 1230
// is therapy start and 1231 therapy end; 1240 and 1241 come at both ends and
// stay unnamed. All stay EventType::OTHER, outside every index.
bool PrismaParser::isKnownUnnamedRespEventId(int id) {
    switch (id) {
        case 231: case 330: case 1008: case 1240: case 1241:
            return true;
        // SDD-015 W16: seen on night 20261130 of a SMART max (fw 3.19), meaning
        // open. Dropped until then; kept now, in no index, like the rest.
        case 1: case 2: case 3: case 1007: case 1101: case 1111: case 1118:
        case 1126: case 1129:
            return true;
        default:
            return false;
    }
}

const char* PrismaParser::respEventName(int id) {
    switch (id) {
        case 1230: return "therapy start";
        case 1231: return "therapy end";
        default:   return nullptr;
    }
}

// ── XML attribute extractor ─────────────────────────────────────────────────

namespace {

// RespEvent EndTime/Duration unit: 0.1 s (see parseEventXml).
constexpr double kPrismaEventTicksPerSecond = 10.0;

// Extract attr="value", tolerating optional whitespace around '=' and after the
// opening quote. Löwenstein SMART max writes RespEvent attributes spaced out
// (RespEventID = "1230") while DeviceEvent uses the tight form, so we accept
// both. A left-boundary check avoids matching an attr name embedded in a longer
// one (e.g. "Time" inside "EndTime").
std::string extractAttr(const std::string& line, const std::string& attr) {
    size_t pos = 0;
    while ((pos = line.find(attr, pos)) != std::string::npos) {
        bool left_ok = (pos == 0) || !std::isalnum(static_cast<unsigned char>(line[pos - 1]));
        size_t k = pos + attr.size();
        while (k < line.size() && std::isspace(static_cast<unsigned char>(line[k]))) k++;
        if (left_ok && k < line.size() && line[k] == '=') {
            k++;
            while (k < line.size() && std::isspace(static_cast<unsigned char>(line[k]))) k++;
            if (k < line.size() && line[k] == '"') {
                k++;
                auto end = line.find('"', k);
                if (end != std::string::npos) return line.substr(k, end - k);
            }
            return "";
        }
        pos += 1;
    }
    return "";
}

// What one element was, for the tail read's bookkeeping.
enum class ElementKind { Other, RespKept, RespUnknown, Device };

// One element (or one line holding it) of an event XML: a RespEvent becomes a
// SleepEvent, a DeviceEvent a setting. Shared by the whole-file read and the
// tail read so the two cannot disagree on any element.
ElementKind handleElement(const std::string& line, ParsedSession& session,
                          std::chrono::system_clock::time_point session_start,
                          int* resp_id_out);

} // anonymous namespace

// ── parseEventXml ───────────────────────────────────────────────────────────

bool PrismaParser::parseEventXml(
    const std::string& filepath,
    ParsedSession& session,
    std::chrono::system_clock::time_point session_start)
{
    std::ifstream f(filepath);
    if (!f.is_open()) {
        std::cerr << "PrismaParser: cannot open event XML: " << filepath << std::endl;
        return false;
    }

    std::string line;
    while (std::getline(f, line)) handleElement(line, session, session_start, nullptr);
    return true;
}

// ── parseEventTail (ingest SDD-064 §3.2) ────────────────────────────────────

PrismaEventTail PrismaParser::parseEventTail(
    const std::string& xml, std::size_t from_offset,
    std::chrono::system_clock::time_point session_start)
{
    PrismaEventTail out;
    std::size_t cur = from_offset;
    if (cur > xml.size()) {
        out.restarted = true;
        cur = 0;
    }
    ParsedSession scratch;
    while (cur < xml.size()) {
        const auto open = xml.find('<', cur);
        if (open == std::string::npos) break;
        // A closing tag (</desc>) is never consumed: the machine may write its
        // next element where it stands.
        if (open + 1 < xml.size() && xml[open + 1] == '/') break;
        const auto close = xml.find('>', open);
        if (close == std::string::npos) break;   // still being written
        const std::string element = xml.substr(open, close - open + 1);
        const bool is_event = element.rfind("<RespEvent", 0) == 0 ||
                              element.rfind("<DeviceEvent", 0) == 0;
        // An event element is whole only once its "/>" is there.
        if (is_event && (element.size() < 2 || element[element.size() - 2] != '/')) break;
        int resp_id = 0;
        const std::size_t before = scratch.events.size();
        switch (handleElement(element, scratch, session_start, &resp_id)) {
            case ElementKind::RespKept:
                if (scratch.events.size() > before) out.resp_event_ids.push_back(resp_id);
                break;
            case ElementKind::RespUnknown:
                out.unknown_resp_event_ids.push_back(resp_id);
                break;
            default:
                break;
        }
        cur = close + 1;
        // The line break after it is the element's: the cursor rests on the
        // next element (or on where it will be written).
        while (cur < xml.size() && std::isspace(static_cast<unsigned char>(xml[cur]))) ++cur;
    }
    out.consumed = cur;
    out.events = std::move(scratch.events);
    out.settings = std::move(scratch.settings);
    return out;
}

namespace {

ElementKind handleElement(const std::string& line, ParsedSession& session,
                          std::chrono::system_clock::time_point session_start,
                          int* resp_id_out)
{
        if (line.find("<RespEvent") != std::string::npos) {
            std::string id_str = extractAttr(line, "RespEventID");
            std::string end_str = extractAttr(line, "EndTime");
            std::string dur_str = extractAttr(line, "Duration");

            if (id_str.empty() || end_str.empty()) return ElementKind::Other;

            int resp_id = std::atoi(id_str.c_str());
            if (resp_id_out) *resp_id_out = resp_id;
            auto event_type = PrismaParser::mapRespEventId(resp_id);
            if (!event_type) return ElementKind::RespUnknown;

            // EndTime and Duration are tenths of a second from the recording
            // start, not seconds. Measured on real cards from both families
            // (prisma SMART and prisma Line): the last event's EndTime equals
            // the paired signal's length in tenths on every night, and a
            // typical apnea's Duration reads ~100, i.e. 10 s. Read as seconds,
            // every duration came out 10x and every event drifted to ten
            // times its offset into the night (hms-cpap issue #54).
            double end_time_sec = std::atof(end_str.c_str()) / kPrismaEventTicksPerSecond;
            double duration_sec = dur_str.empty()
                ? 0.0 : std::atof(dur_str.c_str()) / kPrismaEventTicksPerSecond;
            double start_time_sec = end_time_sec - duration_sec;
            if (start_time_sec < 0) start_time_sec = 0;

            auto event_ts = session_start +
                std::chrono::milliseconds(static_cast<long long>(start_time_sec * 1000));

            SleepEvent evt(*event_type, event_ts, duration_sec);
            // A known-but-unnamed id keeps its number: it is all we know of it.
            if (*event_type == EventType::OTHER) {
                const char* name = PrismaParser::respEventName(resp_id);
                evt.details = "prisma RespEventID " + std::to_string(resp_id) +
                              (name ? std::string(" (") + name + ")" : std::string(" (meaning open)"));
            }
            session.events.push_back(std::move(evt));
            return ElementKind::RespKept;

        } else if (line.find("<DeviceEvent") != std::string::npos) {
            std::string dev_id = extractAttr(line, "DeviceEventID");
            if (dev_id != "0") return ElementKind::Other;

            std::string param_str = extractAttr(line, "ParameterID");
            std::string value_str = extractAttr(line, "NewValue");
            if (param_str.empty() || value_str.empty()) return ElementKind::Other;

            int param_id = std::atoi(param_str.c_str());
            int value = std::atoi(value_str.c_str());

            if (!session.settings) session.settings = DeviceSettings{};
            auto& s = *session.settings;

            switch (param_id) {
                case 1003: s.therapy_mode = PrismaParser::mapTherapyMode(value); break;
                case 1083: s.humidifier_level = value; break;
                case 1084: // auto-start (bool, not in DeviceSettings)
                    break;
                case 1085: s.ramp_pressure = value / 100.0 * 1.0197; break;
                case 1091: s.hose_diameter = value; break;
                case 1123: s.flex_level = value; break;
                case 1125: s.ramp_pressure = value / 100.0 * 1.0197; break;
                case 1127: s.ramp_time = value; break;
                case 1199: s.max_pressure = value / 100.0 * 1.0197; break;
                case 1200: s.ipap = value / 100.0 * 1.0197; break;
                case 1201: s.epap = value / 100.0 * 1.0197; break;
                default: break;
            }
            return ElementKind::Device;
        }
    return ElementKind::Other;
}

} // anonymous namespace

} // namespace cpapdash::parser

#endif // CPAPDASH_WITH_LOWENSTEIN
