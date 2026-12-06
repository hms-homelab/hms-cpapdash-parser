// resvent_probe <card root>: what the parser makes of a Resvent iBreeze card.
// A tool and not a test: tests never run on a real person's therapy data.
#include <cstdio>
#include <string>
#include <vector>

#include "cpapdash/parser/ISessionParser.h"
#include "cpapdash/parser/ResventParser.h"

using namespace cpapdash::parser;

namespace {

std::string at(std::chrono::system_clock::time_point t) {
    const WallClock w = wallClockOf(t);
    char buf[32];
    std::snprintf(buf, sizeof buf, "%04d-%02d-%02d %02d:%02d:%02d", w.year, w.month, w.day, w.hour,
                  w.minute, w.second);
    return buf;
}

}  // namespace

int main(int argc, char** argv) {
    if (argc != 2) {
        std::fprintf(stderr, "usage: resvent_probe <card root (the folder that holds THERAPY)>\n");
        return 2;
    }
    if (detectManufacturer(argv[1]) != DeviceManufacturer::RESVENT) {
        std::fprintf(stderr, "%s is not detected as a Resvent card\n", argv[1]);
        return 1;
    }
    int problems_total = 0;
    for (const auto& folder : ResventParser::listDays(argv[1])) {
        std::vector<std::string> problems;
        const auto night = ResventParser::parseDay(folder, "probe", "probe", &problems);
        std::printf("%s: %zu session(s)\n", folder.c_str(), night.size());
        for (const auto& s : night) {
            std::printf("  %s, %d s, %s\n", at(*s->session_start).c_str(), *s->duration_seconds,
                        s->product_name.c_str());
            if (s->settings) {
                const auto& st = *s->settings;
                std::printf("    mode %s", st.therapy_mode ? (*st.therapy_mode == 0 ? "CPAP" : "APAP")
                                                            : "not known");
                if (st.set_pressure) std::printf(", %.1f cmH2O", *st.set_pressure);
                if (st.min_pressure && st.max_pressure)
                    std::printf(", %.1f to %.1f cmH2O", *st.min_pressure, *st.max_pressure);
                if (st.ramp_time) std::printf(", ramp %d min", *st.ramp_time);
                if (st.humidifier_level) std::printf(", humidity %d", *st.humidifier_level);
                std::printf("\n");
            }
            if (s->metrics) {
                const auto& m = *s->metrics;
                std::printf("    events %d (obstructive %d, other %d), AHI %.1f\n", m.total_events,
                            m.obstructive_apneas, m.other_events, m.ahi);
                if (m.pressure_p95 && m.avg_leak_rate && m.avg_respiratory_rate)
                    std::printf("    pressure p95 %.2f, leak avg %.2f, RR %.1f, Vt %.0f, MV %.1f\n",
                                *m.pressure_p95, *m.avg_leak_rate, *m.avg_respiratory_rate,
                                m.avg_tidal_volume.value_or(0), m.avg_minute_ventilation.value_or(0));
            }
            if (s->machine_reported)
                std::printf("    the machine's own counts: obstructive %d, central %d, hypopnea %d\n",
                            s->machine_reported->obstructive_apneas,
                            s->machine_reported->clear_airway_apneas,
                            s->machine_reported->hypopneas);
            std::printf("    %zu minute rows, %zu breaths, %zu vitals, %d warning(s)\n",
                        s->breathing_summary.size(), s->breaths.size(), s->vitals.size(),
                        s->parse_warnings);
            for (const auto& e : s->events)
                std::printf("    %-12s at %s for %.0f s%s%s\n",
                            eventTypeToString(e.event_type).c_str(), at(e.timestamp).c_str(),
                            e.duration_seconds, e.details ? "  " : "",
                            e.details ? e.details->c_str() : "");
        }
        for (const auto& p : problems) std::printf("  PROBLEM %s\n", p.c_str());
        problems_total += static_cast<int>(problems.size());
    }
    return problems_total ? 1 : 0;
}
