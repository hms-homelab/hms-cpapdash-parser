#ifdef CPAPDASH_WITH_SEFAM

#include "cpapdash/parser/SefamParser.h"

#include <algorithm>
#include <cmath>
#include <map>
#include <string>
#include <utility>
#include <vector>

namespace cpapdash::parser {

// Sefam records detections as a sampled bitfield rather than an annotation list:
// one byte per sample at the DET channel's rate, several flags set at once.
//
// WHICH BIT IS WHICH was established from the card itself, without the vendor's
// software, using two tests that need no external truth because the clinical
// definitions constrain what each flag can look like.
//
// 1. RUN-LENGTH SHAPE, over 40 nights and 131 hours. An apnea is by definition
//    at least ten seconds, so its flag's runs cluster there; a breath phase
//    lasts one breath.
// 2. FLOW COLLAPSE, over 12 nights. During a real apnea the airflow stops, so
//    the peak-to-peak flow inside a run, over the peak-to-peak in the two
//    minutes before it, must be near zero. A flag that rides normal breathing
//    shows no drop at all.
//
//   bit  rate     median run   flow ratio   reading
//   ---  -------  -----------  -----------  --------------------------------
//    0    76/h        4.5 s       0.74      borderline; possible hypopnea
//    1   127/h        8.7 s       0.83      not an event
//    2     5/h       10.4 s       0.06      APNEA -- a 94% collapse
//    3     9/h        0.4 s        --       too rare and short to judge
//    4     5/h       13.6 s       0.89      event-SHAPED but no airflow drop
//    5   841/h        1.6 s        --       breath phase
//    6   839/h        0.6 s        --       breath phase
//    7    25/h       16.4 s       0.86      flow limitation or snoring
//
// Bits 5 and 6 fire about 841 times an hour, 14 a minute: the respiratory rate
// our own breath detector finds, so they are the breath phase.
//
// THE MACHINE'S OWN EVENTS (2026-12-18, hms-cpap#247). The table above read bit 4
// as "event-shaped, no airflow drop", and required a 10 s run of bit 2. Both were
// wrong, and the reference that showed it is the machine's own scoring as OSCAR
// 2.2.0 reports it: the unmodified OSCAR program was RUN on the donor card (241
// sessions; its source was not read) and its events were compared with the DET
// runs, night by night. OSCAR: 686 obstructive and 190 clear-airway apneas, 1610
// obstructive and 1098 central hypopneas. The rule above gave 94 apneas, of
// which only 10 were near one of OSCAR's.
//
//   bit 4  HYPOPNEA. One per run: 2,707 runs for OSCAR's 2,708 hypopneas, the
//          night counts in step (r 1.000), OSCAR's mark at the run's end
//          (median -0.1 s). A hypopnea is a PARTIAL drop, which is why the
//          full-collapse test above missed it.
//   bit 7  set inside a bit-4 run: the hypopnea is OBSTRUCTIVE (57% of the run on
//          average for OSCAR's obstructive ones, 4% for its central ones; 88%
//          agree at a 5% share). The parser has one HYPOPNEA type, so the class
//          goes in the event's details.
//   bit 2  APNEA, but as an ONSET MARK, not a span: runs are mostly under a
//          second, and OSCAR's mark comes about 12 s after the run (median).
//          Runs less than 2 s apart are one apnea: 984 for OSCAR's 876, night
//          counts r 0.955. No DET bit tells obstructive from central (every one
//          tested sits at the 77% that calling them all obstructive gets), so an
//          apnea stays APNEA, unclassified.
//
// OSCAR reports no events at all for a card whose .RAM and .BKP are missing
// (tested on the donor card), so the machine's event list itself, and with it
// the apnea's class and exact timing, is most likely in the .RAM, not yet read.

/** The apnea onset mark. */
constexpr int kSefamApneaBit = 2;
/** The hypopnea flag, one hypopnea per run. */
constexpr int kSefamHypopneaBit = 4;
/** Set inside a hypopnea's run: the hypopnea is obstructive. */
constexpr int kSefamObstructiveBit = 7;
/** Bit-2 runs closer than this are one apnea (1 s to 10 s all gave the same). */
constexpr double kSefamApneaMergeSeconds = 2.0;
/** The share of a hypopnea's run with bit 7 set that makes it obstructive. */
constexpr double kSefamObstructiveShare = 0.05;

namespace {

unsigned codeAt(const std::vector<double>& codes, size_t i) {
    return static_cast<unsigned>(codes[i]) & 0xFFu;
}

/** [start, end) runs of `bit`, runs closer than `merge` samples joined. */
std::vector<std::pair<size_t, size_t>> bitRuns(const std::vector<double>& codes, int bit, size_t merge) {
    std::vector<std::pair<size_t, size_t>> runs;
    const unsigned mask = 1u << bit;
    for (size_t i = 0; i < codes.size();) {
        if (!(codeAt(codes, i) & mask)) {
            ++i;
            continue;
        }
        size_t j = i;
        while (j < codes.size() && (codeAt(codes, j) & mask)) ++j;
        if (!runs.empty() && i - runs.back().second < merge)
            runs.back().second = j;
        else
            runs.emplace_back(i, j);
        i = j;
    }
    return runs;
}

}  // namespace

std::map<int, double> sefamDetBitShare(const std::vector<double>& codes) {
    std::map<int, double> share;
    if (codes.empty()) return share;

    std::vector<size_t> counts(8, 0);
    for (double d : codes) {
        const unsigned v = static_cast<unsigned>(d) & 0xFFu;
        for (int b = 0; b < 8; ++b)
            if (v & (1u << b)) ++counts[static_cast<size_t>(b)];
    }

    for (int b = 0; b < 8; ++b)
        if (counts[static_cast<size_t>(b)])
            share[b] = static_cast<double>(counts[static_cast<size_t>(b)]) /
                       static_cast<double>(codes.size());

    return share;
}

std::vector<SleepEvent> sefamEventsFromDet(
    const std::vector<double>& codes,
    int freq,
    std::chrono::system_clock::time_point start)
{
    std::vector<SleepEvent> events;
    if (freq <= 0 || codes.empty()) return events;

    auto at = [&](size_t i) {
        return start + std::chrono::milliseconds(static_cast<long long>(std::llround(1000.0 * i / freq)));
    };

    // Apneas: each bit-2 onset mark, runs closer than 2 s joined. APNEA, never
    // OBSTRUCTIVE or CENTRAL: nothing on DET says which (above). The duration
    // is the mark's own length; the apnea itself runs on past it.
    const auto merge = static_cast<size_t>(std::llround(kSefamApneaMergeSeconds * freq));
    for (const auto& [a, b] : bitRuns(codes, kSefamApneaBit, merge)) {
        SleepEvent ev;
        ev.event_type       = EventType::APNEA;
        ev.timestamp        = at(a);
        ev.duration_seconds = static_cast<double>(b - a) / freq;
        ev.details          = "Sefam apnea (DET bit 2)";
        events.push_back(std::move(ev));
    }

    // Hypopneas: one per bit-4 run, obstructive when bit 7 covers at least 5%
    // of it, central otherwise.
    const unsigned obstructive = 1u << kSefamObstructiveBit;
    for (const auto& [a, b] : bitRuns(codes, kSefamHypopneaBit, 0)) {
        size_t on = 0;
        for (size_t i = a; i < b; ++i)
            if (codeAt(codes, i) & obstructive) ++on;
        const bool is_obstructive = static_cast<double>(on) >= kSefamObstructiveShare * static_cast<double>(b - a);
        SleepEvent ev;
        ev.event_type       = EventType::HYPOPNEA;
        ev.timestamp        = at(a);
        ev.duration_seconds = static_cast<double>(b - a) / freq;
        ev.details          = is_obstructive ? "Sefam hypopnea, obstructive (DET bits 4 and 7)"
                                             : "Sefam hypopnea, central (DET bit 4)";
        events.push_back(std::move(ev));
    }

    std::stable_sort(events.begin(), events.end(),
                     [](const SleepEvent& x, const SleepEvent& y) { return x.timestamp < y.timestamp; });
    return events;
}

// Apneas and hypopneas, both the machine's own: the index is an AHI (SDD-081's
// IndexKind::AHI), graded like any machine's.

} // namespace cpapdash::parser

#endif // CPAPDASH_WITH_SEFAM
