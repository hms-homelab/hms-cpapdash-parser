#include "cpapdash/parser/EDFParser.h"
#include <algorithm>
#include <optional>

namespace cpapdash::parser {

// A ResMed CSL holds the machine's Cheyne-Stokes stretches. Unlike an EVE,
// where an apnea is one annotation with a duration, a stretch is two
// annotations of no duration:
//
//     +9687   CSR Start
//     +10497  CSR End
//
// Seen on AirSense 10 and AirSense 11 cards: one pair per stretch, in onset
// order, the first record "Recording starts" as in every EVE. A night without
// Cheyne-Stokes has only that first record.
//
// Each Start is paired with the next End into one CSR event. A Start with no
// End (the file ends inside a stretch) is kept as a CSR event of no duration,
// because the start is known and the end is not; it is never closed by a
// guess. An End with no Start before it has no known start and is skipped.
// A second Start while one is open is the same stretch: the first one stands.
bool EDFParser::parseCSLFile(EDFFile& edf, ParsedSession& session) {
    if (!edf.isEDFPlus()) {
        return true;
    }

    const auto start_time = edf.getStartTime();
    auto annotations = edf.readAnnotations();
    std::stable_sort(annotations.begin(), annotations.end(),
                     [](const EDFAnnotation& a, const EDFAnnotation& b) {
                         return a.onset_sec < b.onset_sec;
                     });

    auto at = [&](double onset_sec) {
        return start_time + std::chrono::milliseconds(static_cast<long long>(onset_sec * 1000));
    };

    std::optional<double> open_onset;
    for (const auto& annot : annotations) {
        std::string d = annot.description;
        std::transform(d.begin(), d.end(), d.begin(), ::tolower);
        if (d.find("csr") == std::string::npos) continue;   // "Recording starts"

        if (d.find("start") != std::string::npos) {
            if (!open_onset) open_onset = annot.onset_sec;
        } else if (d.find("end") != std::string::npos) {
            if (!open_onset) continue;
            SleepEvent event(EventType::CSR, at(*open_onset), annot.onset_sec - *open_onset);
            event.details = "CSR";
            session.events.push_back(event);
            open_onset.reset();
        }
    }

    if (open_onset) {
        SleepEvent event(EventType::CSR, at(*open_onset), 0.0);
        event.details = "CSR Start";
        session.events.push_back(event);
    }
    return true;
}

} // namespace cpapdash::parser
