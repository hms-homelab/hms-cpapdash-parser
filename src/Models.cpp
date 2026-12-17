#include "cpapdash/parser/Models.h"
#include "cpapdash/parser/DesatDetector.h"
#include "cpapdash/parser/WallClock.h"
#include <numeric>
#include <algorithm>
#include <sstream>
#include <iomanip>
#include <cmath>

namespace cpapdash::parser {

std::string eventTypeToString(EventType type) {
    switch (type) {
        case EventType::APNEA: return "Apnea";
        case EventType::HYPOPNEA: return "Hypopnea";
        case EventType::RERA: return "RERA";
        case EventType::CSR: return "CSR";
        case EventType::OBSTRUCTIVE: return "Obstructive";
        case EventType::CENTRAL: return "Central";
        case EventType::CLEAR_AIRWAY: return "Clear Airway";
        case EventType::FLOW_LIMITATION: return "Flow Limitation";
        case EventType::PERIODIC_BREATHING: return "Periodic Breathing";
        case EventType::LARGE_LEAK: return "Large Leak";
        case EventType::VIBRATORY_SNORE: return "Vibratory Snore";
        case EventType::DESATURATION: return "Desaturation";
        case EventType::OTHER: return "Other";
        default: return "Unknown";
    }
}

// Helper: Calculate percentile from sorted vector
template<typename T>
T calculatePercentileHelper(std::vector<T> values, double percentile) {
    if (values.empty()) return T();

    std::sort(values.begin(), values.end());

    double index = (percentile / 100.0) * (values.size() - 1);
    size_t lower = static_cast<size_t>(std::floor(index));
    size_t upper = static_cast<size_t>(std::ceil(index));

    if (lower == upper) {
        return values[lower];
    }

    double weight = index - lower;
    return values[lower] * (1.0 - weight) + values[upper] * weight;
}

void ParsedSession::calculateMetrics() {
    metrics = SessionMetrics();

    // ===== USAGE METRICS =====
    if (duration_seconds.has_value() && duration_seconds.value() > 0) {
        metrics->usage_hours = duration_seconds.value() / 3600.0;
        metrics->usage_percent = (metrics->usage_hours.value() / 8.0) * 100.0;
    }

    // ===== EVENT METRICS =====
    metrics->total_events = static_cast<int>(events.size());

    // Event breakdown by type
    for (const auto& event : events) {
        switch (event.event_type) {
            case EventType::OBSTRUCTIVE:
                metrics->obstructive_apneas++;
                break;
            case EventType::CENTRAL:
                metrics->central_apneas++;
                break;
            case EventType::HYPOPNEA:
                metrics->hypopneas++;
                break;
            case EventType::RERA:
                metrics->reras++;
                break;
            case EventType::CLEAR_AIRWAY:
                metrics->clear_airway_apneas++;
                break;
            case EventType::APNEA:
                // ResMed's bare 'Apnea', an apnea it did not classify. Counts toward AHI.
                metrics->unclassified_apneas++;
                break;
            case EventType::OTHER:
                metrics->other_events++;
                break;
            default:
                break;
        }
    }

    // AHI = (apneas + hypopneas) per hour. RERA, CSR, OTHER, flow limitation,
    // vibratory snore, and large leak are recorded for display but are NOT part of
    // AHI — using total_events here over-counted it (badly, on devices that flag many
    // flow-limitation events such as the Löwenstein Prisma SMART max). Definitions
    // live in docs/RESMED_CALCULATION_RULES.md; they are not restated here.
    if (duration_seconds.has_value() && duration_seconds.value() > 0) {
        double hours = duration_seconds.value() / 3600.0;
        int apnea_hypopnea = metrics->obstructive_apneas + metrics->central_apneas
                           + metrics->clear_airway_apneas + metrics->unclassified_apneas
                           + metrics->hypopneas;
        metrics->ahi = apnea_hypopnea / hours;
    }

    // Event duration statistics. A Cheyne-Stokes stretch is a period of many
    // minutes, not an event of seconds: counted here it would make one stretch
    // the night's longest "event" and add its whole length to time in apnea.
    std::vector<double> durations;
    double total_duration = 0.0;
    for (const auto& event : events) {
        if (event.event_type == EventType::CSR) continue;
        durations.push_back(event.duration_seconds);
        total_duration += event.duration_seconds;
    }
    if (!durations.empty()) {
        metrics->avg_event_duration = total_duration / durations.size();
        metrics->max_event_duration = *std::max_element(durations.begin(), durations.end());

        // Time in apnea (% of session)
        if (duration_seconds.has_value() && duration_seconds.value() > 0) {
            metrics->time_in_apnea_percent = (total_duration / duration_seconds.value()) * 100.0;
        }
    }

    // ===== BREATHING METRICS (from BreathingSummary) =====
    if (!breathing_summary.empty()) {
        std::vector<double> pressure_vals, leak_vals, flow_vals;
        std::vector<double> rr_vals, tv_vals, mv_vals, ti_vals, te_vals, ie_vals, fl_vals;
        std::vector<double> mask_press_vals, epr_press_vals, snore_vals, tgt_vent_vals;
        std::vector<double> therapy_press_vals;

        for (const auto& breath : breathing_summary) {
            // Pressure: only a minute that has one. A flow-only minute's 0 is a
            // placeholder, and averaged in it would read as 0 cmH2O delivered.
            if (breath.pressure_measured) pressure_vals.push_back(breath.avg_pressure);

            // Leak
            if (breath.leak_rate.has_value()) {
                leak_vals.push_back(breath.leak_rate.value());
            }

            // Flow: likewise only a minute that has one.
            if (breath.flow_measured) flow_vals.push_back(breath.avg_flow_rate);

            // Respiratory metrics
            if (breath.respiratory_rate.has_value()) {
                rr_vals.push_back(breath.respiratory_rate.value());
            }
            if (breath.tidal_volume.has_value()) {
                tv_vals.push_back(breath.tidal_volume.value());
            }
            if (breath.minute_ventilation.has_value()) {
                mv_vals.push_back(breath.minute_ventilation.value());
            }
            if (breath.inspiratory_time.has_value()) {
                ti_vals.push_back(breath.inspiratory_time.value());
            }
            if (breath.expiratory_time.has_value()) {
                te_vals.push_back(breath.expiratory_time.value());
            }
            if (breath.ie_ratio.has_value()) {
                ie_vals.push_back(breath.ie_ratio.value());
            }
            if (breath.flow_limitation.has_value()) {
                fl_vals.push_back(breath.flow_limitation.value());
            }
            if (breath.therapy_pressure.has_value()) {
                therapy_press_vals.push_back(breath.therapy_pressure.value());
            }
            if (breath.mask_pressure.has_value()) {
                mask_press_vals.push_back(breath.mask_pressure.value());
            }
            if (breath.epr_pressure.has_value()) {
                epr_press_vals.push_back(breath.epr_pressure.value());
            }
            if (breath.snore_index.has_value()) {
                snore_vals.push_back(breath.snore_index.value());
            }
            if (breath.target_ventilation.has_value()) {
                tgt_vent_vals.push_back(breath.target_ventilation.value());
            }
        }

        // Pressure statistics
        if (!pressure_vals.empty()) {
            double sum = std::accumulate(pressure_vals.begin(), pressure_vals.end(), 0.0);
            metrics->avg_pressure = sum / pressure_vals.size();
            metrics->min_pressure = *std::min_element(pressure_vals.begin(), pressure_vals.end());
            metrics->max_pressure = *std::max_element(pressure_vals.begin(), pressure_vals.end());
            metrics->pressure_p95 = calculatePercentileHelper(pressure_vals, 95.0);
            metrics->pressure_p50 = calculatePercentileHelper(pressure_vals, 50.0);
        }

        // Therapy pressure statistics (PLD Press.2s). This is what OSCAR and SleepHQ
        // plot as "Pressure"; the pressure_* fields above are the measured mask
        // waveform and read about 0.8 cmH2O lower on a ResMed with EPR on.
        if (!therapy_press_vals.empty()) {
            double sum = std::accumulate(therapy_press_vals.begin(), therapy_press_vals.end(), 0.0);
            metrics->avg_therapy_pressure = sum / therapy_press_vals.size();
            metrics->min_therapy_pressure =
                *std::min_element(therapy_press_vals.begin(), therapy_press_vals.end());
            metrics->max_therapy_pressure =
                *std::max_element(therapy_press_vals.begin(), therapy_press_vals.end());
            metrics->therapy_pressure_p95 = calculatePercentileHelper(therapy_press_vals, 95.0);
            metrics->therapy_pressure_p50 = calculatePercentileHelper(therapy_press_vals, 50.0);
        }

        // Leak statistics
        if (!leak_vals.empty()) {
            double sum = std::accumulate(leak_vals.begin(), leak_vals.end(), 0.0);
            metrics->avg_leak_rate = sum / leak_vals.size();
            metrics->max_leak_rate = *std::max_element(leak_vals.begin(), leak_vals.end());
            metrics->leak_p95 = calculatePercentileHelper(leak_vals, 95.0);
            metrics->leak_p50 = calculatePercentileHelper(leak_vals, 50.0);
        }

        // Flow statistics
        if (!flow_vals.empty()) {
            double sum = std::accumulate(flow_vals.begin(), flow_vals.end(), 0.0);
            metrics->avg_flow_rate = sum / flow_vals.size();
            metrics->max_flow_rate = *std::max_element(flow_vals.begin(), flow_vals.end());
            metrics->flow_p95 = calculatePercentileHelper(flow_vals, 95.0);
        }

        // Respiratory rate
        if (!rr_vals.empty()) {
            double sum = std::accumulate(rr_vals.begin(), rr_vals.end(), 0.0);
            metrics->avg_respiratory_rate = sum / rr_vals.size();
        }

        // Tidal volume
        if (!tv_vals.empty()) {
            double sum = std::accumulate(tv_vals.begin(), tv_vals.end(), 0.0);
            metrics->avg_tidal_volume = sum / tv_vals.size();
        }

        // Minute ventilation
        if (!mv_vals.empty()) {
            double sum = std::accumulate(mv_vals.begin(), mv_vals.end(), 0.0);
            metrics->avg_minute_ventilation = sum / mv_vals.size();
        }

        // Inspiratory time
        if (!ti_vals.empty()) {
            double sum = std::accumulate(ti_vals.begin(), ti_vals.end(), 0.0);
            metrics->avg_inspiratory_time = sum / ti_vals.size();
        }

        // Expiratory time
        if (!te_vals.empty()) {
            double sum = std::accumulate(te_vals.begin(), te_vals.end(), 0.0);
            metrics->avg_expiratory_time = sum / te_vals.size();
        }

        // I:E ratio
        if (!ie_vals.empty()) {
            double sum = std::accumulate(ie_vals.begin(), ie_vals.end(), 0.0);
            metrics->avg_ie_ratio = sum / ie_vals.size();
        }

        // Flow limitation
        if (!fl_vals.empty()) {
            double sum = std::accumulate(fl_vals.begin(), fl_vals.end(), 0.0);
            metrics->avg_flow_limitation = sum / fl_vals.size();
        }

        // Mask pressure (PLD)
        if (!mask_press_vals.empty()) {
            double sum = std::accumulate(mask_press_vals.begin(), mask_press_vals.end(), 0.0);
            metrics->avg_mask_pressure = sum / mask_press_vals.size();
        }

        // EPR pressure (PLD)
        if (!epr_press_vals.empty()) {
            double sum = std::accumulate(epr_press_vals.begin(), epr_press_vals.end(), 0.0);
            metrics->avg_epr_pressure = sum / epr_press_vals.size();
        }

        // Snore index (PLD)
        if (!snore_vals.empty()) {
            double sum = std::accumulate(snore_vals.begin(), snore_vals.end(), 0.0);
            metrics->avg_snore = sum / snore_vals.size();
        }

        // Target ventilation (PLD, ASV only)
        if (!tgt_vent_vals.empty()) {
            double sum = std::accumulate(tgt_vent_vals.begin(), tgt_vent_vals.end(), 0.0);
            metrics->avg_target_ventilation = sum / tgt_vent_vals.size();
        }
    }

    // ===== NATIVE-RESOLUTION OVERRIDES =====
    // Everything above is derived from breathing_summary, which is one row per minute,
    // so a percentile taken over it is a percentile of 30-sample means rather than of
    // the signal. For a spiky channel that is materially wrong: the 95th of the leak
    // samples is 8.4 L/min (matching the machine's own STR summary exactly) where the
    // 95th of the minute means comes out 8.68, and the night's real 87.6 L/min peak
    // averages down to 10.8 and vanishes. Recompute from the samples where the parser
    // kept them. Parsers that keep none (Prisma, Philips) fall straight through, so
    // their numbers are exactly as before.
    {
        auto mean_of = [](const std::vector<double>& v) {
            return std::accumulate(v.begin(), v.end(), 0.0) / static_cast<double>(v.size());
        };
        const auto& leak = native_samples.leak;
        if (!leak.empty()) {
            metrics->avg_leak_rate = mean_of(leak);
            metrics->max_leak_rate = *std::max_element(leak.begin(), leak.end());
            metrics->leak_p95 = calculatePercentileHelper(leak, 95.0);
            metrics->leak_p50 = calculatePercentileHelper(leak, 50.0);
        }
        const auto& tp = native_samples.therapy;
        if (!tp.empty()) {
            metrics->avg_therapy_pressure = mean_of(tp);
            metrics->min_therapy_pressure = *std::min_element(tp.begin(), tp.end());
            metrics->max_therapy_pressure = *std::max_element(tp.begin(), tp.end());
            metrics->therapy_pressure_p95 = calculatePercentileHelper(tp, 95.0);
            metrics->therapy_pressure_p50 = calculatePercentileHelper(tp, 50.0);
        }
        if (!native_samples.mask.empty())
            metrics->avg_mask_pressure = mean_of(native_samples.mask);
    }

    // ===== TOTAL LEAK, AND THE MACHINE'S OWN STATISTICS =====
    // Total leak from the per-minute rows where they carry it (a Philips card
    // with its waveform, a BMC); otherwise from the machine's statistics samples.
    // The therapy pressure from those samples only when nothing above gave one:
    // a Philips night read over Bluetooth has no waveform and no PLD, and its
    // two-minute statistics are the only pressure it has (nights SDD-006 D2).
    {
        std::vector<double> total_leak_vals, stat_press_vals;
        for (const auto& row : breathing_summary)
            if (row.total_leak.has_value()) total_leak_vals.push_back(*row.total_leak);
        const bool leak_from_rows = !total_leak_vals.empty();
        for (const auto& s : machine_stats) {
            if (!leak_from_rows && s.total_leak.has_value()) total_leak_vals.push_back(*s.total_leak);
            if (s.pressure.has_value()) stat_press_vals.push_back(*s.pressure);
        }
        if (!total_leak_vals.empty()) {
            metrics->avg_total_leak = std::accumulate(total_leak_vals.begin(), total_leak_vals.end(), 0.0) /
                                      static_cast<double>(total_leak_vals.size());
            metrics->max_total_leak = *std::max_element(total_leak_vals.begin(), total_leak_vals.end());
            metrics->total_leak_p95 = calculatePercentileHelper(total_leak_vals, 95.0);
            metrics->total_leak_p50 = calculatePercentileHelper(total_leak_vals, 50.0);
        }
        if (!metrics->avg_therapy_pressure.has_value() && !stat_press_vals.empty()) {
            metrics->avg_therapy_pressure = std::accumulate(stat_press_vals.begin(), stat_press_vals.end(), 0.0) /
                                            static_cast<double>(stat_press_vals.size());
            metrics->min_therapy_pressure = *std::min_element(stat_press_vals.begin(), stat_press_vals.end());
            metrics->max_therapy_pressure = *std::max_element(stat_press_vals.begin(), stat_press_vals.end());
            metrics->therapy_pressure_p95 = calculatePercentileHelper(stat_press_vals, 95.0);
            metrics->therapy_pressure_p50 = calculatePercentileHelper(stat_press_vals, 50.0);
        }
    }

    // A Philips night's breathing comes from its flow alone: take it over the
    // breaths, as OSCAR does, not over minute means.
    if (manufacturer == DeviceManufacturer::PHILIPS) applyBreathMetrics();

    // ===== SPO2 METRICS =====
    if (!vitals.empty()) {
        std::vector<double> spo2_values;
        std::vector<int> hr_values;

        for (const auto& vital : vitals) {
            if (vital.spo2.has_value()) {
                spo2_values.push_back(vital.spo2.value());
            }
            if (vital.heart_rate.has_value()) {
                hr_values.push_back(vital.heart_rate.value());
            }
        }

        // SpO2 statistics
        if (!spo2_values.empty()) {
            double spo2_sum = std::accumulate(spo2_values.begin(), spo2_values.end(), 0.0);
            metrics->avg_spo2 = spo2_sum / spo2_values.size();
            metrics->min_spo2 = *std::min_element(spo2_values.begin(), spo2_values.end());
            metrics->max_spo2 = *std::max_element(spo2_values.begin(), spo2_values.end());
            metrics->spo2_p95 = calculatePercentileHelper(spo2_values, 95.0);
            metrics->spo2_p50 = calculatePercentileHelper(spo2_values, 50.0);

            // Desaturation events via rolling-baseline detector (calculated),
            // replacing the old naive consecutive-sample diff. Kept out of
            // `events` so AHI/total_events are unaffected.
            desaturations = detectDesaturations(vitals);
            metrics->spo2_drops = static_cast<int>(desaturations.size());

            // ODI = desaturations per hour. Prefer therapy hours; fall back to
            // the SpO2 sample span (vitals are 1 Hz on the SAD path).
            double odi_hours = metrics->usage_hours.value_or(0.0);
            if (odi_hours <= 0.0) odi_hours = spo2_values.size() / 3600.0;
            if (odi_hours > 0.0)
                metrics->odi = desaturations.size() / odi_hours;
        }

        // Heart rate statistics
        if (!hr_values.empty()) {
            int hr_sum = std::accumulate(hr_values.begin(), hr_values.end(), 0);
            metrics->avg_heart_rate = hr_sum / static_cast<int>(hr_values.size());
            metrics->max_heart_rate = *std::max_element(hr_values.begin(), hr_values.end());
            metrics->min_heart_rate = *std::min_element(hr_values.begin(), hr_values.end());

            // Convert to double vector for percentile calculation
            std::vector<double> hr_double(hr_values.begin(), hr_values.end());
            metrics->hr_p95 = static_cast<int>(calculatePercentileHelper(hr_double, 95.0));
            metrics->hr_p50 = static_cast<int>(calculatePercentileHelper(hr_double, 50.0));
        }
    }
}

void ParsedSession::applyBreathMetrics() {
    if (!metrics) return;
    std::vector<double> tv, ti, te, ie, fl;
    double breath_s = 0, volume_ml = 0;
    for (const auto& b : breaths) {
        const double dur = b.inspiratory_time + b.expiratory_time;
        // 3 to 60 breaths a minute; anything else is a gap or noise, not a breath.
        if (!(dur >= 1.0 && dur <= 20.0) || !(b.tidal_volume > 0)) continue;
        breath_s += dur;
        volume_ml += b.tidal_volume;
        tv.push_back(b.tidal_volume);
        ti.push_back(b.inspiratory_time);
        te.push_back(b.expiratory_time);
        if (b.expiratory_time > 0) ie.push_back(b.inspiratory_time / b.expiratory_time);
        fl.push_back(b.flow_limitation);
    }
    if (tv.empty() || breath_s <= 0) return;
    // The rates are per minute of THERAPY: the breaths a minute and the litres a
    // minute the patient actually moved. A breath's own 60/(Ti+Te) runs high,
    // because the detector does not account every second to a breath (on a
    // 78-minute DreamStation session, 4,353 of 4,675 s): counted against the
    // time, the rate is the one OSCAR's weighted average reports.
    const double minutes =
        (duration_seconds && *duration_seconds > 0 ? *duration_seconds : breath_s) / 60.0;
    const auto median = [](std::vector<double> v) {
        std::sort(v.begin(), v.end());
        const size_t h = v.size() / 2;
        return v.size() % 2 ? v[h] : (v[h - 1] + v[h]) / 2.0;
    };
    metrics->avg_respiratory_rate   = static_cast<double>(tv.size()) / minutes;
    metrics->avg_minute_ventilation = volume_ml / 1000.0 / minutes;
    // The per-breath figures: the median breath, as OSCAR summarises them.
    metrics->avg_tidal_volume       = median(tv);
    metrics->avg_inspiratory_time   = median(ti);
    metrics->avg_expiratory_time    = median(te);
    if (!ie.empty()) metrics->avg_ie_ratio = median(ie);
    metrics->avg_flow_limitation    = median(fl);
}

std::string ParsedSession::toString() const {
    std::ostringstream oss;

    oss << "CPAP Session: " << device_name << " (SRN: " << serial_number << ")\n";

    if (session_start.has_value()) {
        std::time_t start_time = std::chrono::system_clock::to_time_t(session_start.value());
        // In this thread's frame: a label reads back as the machine's wall clock.
        const std::tm start_tm = wallClockFromTimeT(start_time);
        oss << "Start: " << std::put_time(&start_tm, "%Y-%m-%d %H:%M:%S") << "\n";
    }

    if (duration_seconds.has_value()) {
        int hours = duration_seconds.value() / 3600;
        int minutes = (duration_seconds.value() % 3600) / 60;
        oss << "Duration: " << hours << "h " << minutes << "m\n";
    }

    if (metrics.has_value()) {
        oss << "AHI: " << std::fixed << std::setprecision(1) << metrics->ahi << " events/hour\n";
        oss << "Events: " << metrics->total_events << " (OA=" << metrics->obstructive_apneas
            << ", CA=" << metrics->central_apneas << ", H=" << metrics->hypopneas << ")\n";

        if (metrics->avg_spo2.has_value()) {
            oss << "SpO2: avg=" << std::fixed << std::setprecision(1)
                << metrics->avg_spo2.value() << "%, min=" << metrics->min_spo2.value() << "%\n";
        }

        if (metrics->avg_heart_rate.has_value()) {
            oss << "HR: avg=" << metrics->avg_heart_rate.value()
                << " bpm, range=" << metrics->min_heart_rate.value()
                << "-" << metrics->max_heart_rate.value() << " bpm\n";
        }

        if (metrics->avg_pressure.has_value()) {
            oss << "Pressure: avg=" << std::fixed << std::setprecision(1)
                << metrics->avg_pressure.value() << " cmH2O\n";
        }

        if (metrics->avg_leak_rate.has_value()) {
            oss << "Leak: avg=" << std::fixed << std::setprecision(1)
                << metrics->avg_leak_rate.value() << " L/min\n";
        }
    }

    return oss.str();
}

} // namespace cpapdash::parser
