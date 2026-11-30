#include "cpapdash/parser/TherapyProfile.h"

#include <cmath>
#include <optional>

namespace cpapdash::parser {

namespace {

bool hasLabelPrefix(const std::map<std::string, double>& settings, const char* prefix) {
    const std::string p = prefix;
    const auto it = settings.lower_bound(p);
    return it != settings.end() && it->first.compare(0, p.size(), p) == 0;
}

}  // namespace

ResMedTherapy therapyOfStrMode(STRDailyRecord::Family family, int mode,
                               const std::map<std::string, double>& settings) {
    using F = STRDailyRecord::Family;
    if (mode == 1 && (family == F::AutoSet || family == F::Cpap)) return ResMedTherapy::AutoSet;
    if (family != F::BiLevel) return ResMedTherapy::Unknown;
    // The series, from the S profile's labels: S.S.* on an AirCurve 11, S.BL.*
    // on an AirCurve 10. Each series' codes are its own.
    if (hasLabelPrefix(settings, "S.S.")) {
        if (mode == 4) return ResMedTherapy::Spont;   // an AirCurve 11's card, S
        if (mode == 8) return ResMedTherapy::VAuto;   // an AirCurve 11's card, VAuto
    } else if (hasLabelPrefix(settings, "S.BL.")) {
        if (mode == 6) return ResMedTherapy::VAuto;   // an AirCurve 10's card (hms-cpap #33)
    }
    return ResMedTherapy::Unknown;
}

ResMedTherapy therapyOfSpoolMode(int spool_mode) {
    switch (spool_mode) {
    case 1:  return ResMedTherapy::Cpap;
    case 2:  return ResMedTherapy::AutoSet;
    case 4:  return ResMedTherapy::Spont;
    case 5:  return ResMedTherapy::ST;
    case 6:  return ResMedTherapy::Timed;
    case 7:  return ResMedTherapy::VAuto;
    case 8:  return ResMedTherapy::Asv;
    case 9:  return ResMedTherapy::AsvAuto;
    case 12: return ResMedTherapy::AutoSetForHer;
    default: return ResMedTherapy::Unknown;
    }
}

int strModeOfTherapy(ResMedTherapy therapy) {
    switch (therapy) {
    case ResMedTherapy::AutoSet: return 1;
    case ResMedTherapy::Spont:   return 4;   // seen on an AirCurve 11's card
    case ResMedTherapy::VAuto:   return 8;   // seen on an AirCurve 11's card
    default:                     return -1;
    }
}

void applyTherapySettings(STRDailyRecord& r, STRDailyRecord::Family family, ResMedTherapy active,
                          const std::map<std::string, double>& settings) {
    using F = STRDailyRecord::Family;
    const bool no_bilevel = family == F::Cpap || family == F::AutoSet ||
                            active == ResMedTherapy::Cpap || active == ResMedTherapy::AutoSet ||
                            active == ResMedTherapy::AutoSetForHer;
    if (!no_bilevel && active == ResMedTherapy::Unknown) return;

    r.bl_max_ipap.reset(); r.bl_min_epap.reset(); r.bl_ps.reset();
    r.bl_ipap.reset(); r.bl_epap.reset();
    r.asv_start_press.reset(); r.asv_epap.reset(); r.asv_max_ps.reset(); r.asv_min_ps.reset();
    r.asvauto_min_epap.reset(); r.asvauto_max_epap.reset();
    if (no_bilevel) return;

    // As the card is read: a pressure above 0 is set, 0 or -1 is not.
    auto set = [&](const char* label) -> std::optional<double> {
        const auto it = settings.find(label);
        if (it == settings.end() || !std::isfinite(it->second) || it->second <= 0) return std::nullopt;
        return it->second;
    };
    switch (active) {
    case ResMedTherapy::Spont:
        r.bl_ipap = set("S.S.IPAP");
        r.bl_epap = set("S.S.EPAP");
        break;
    case ResMedTherapy::ST:
        r.bl_ipap = set("S.ST.IPAP");
        r.bl_epap = set("S.ST.EPAP");
        break;
    case ResMedTherapy::Timed:
        r.bl_ipap = set("S.T.IPAP");
        r.bl_epap = set("S.T.EPAP");
        break;
    case ResMedTherapy::VAuto:
        r.bl_max_ipap = set("S.VA.MaxIPAP");
        r.bl_min_epap = set("S.VA.MinEPAP");
        r.bl_ps       = set("S.VA.PS");
        break;
    case ResMedTherapy::Asv:
        r.bl_epap         = set("S.AV.EPAP");
        r.asv_epap        = r.bl_epap;
        r.asv_min_ps      = set("S.AV.MinPS");
        r.asv_max_ps      = set("S.AV.MaxPS");
        r.asv_start_press = set("S.AV.StartPress");
        break;
    case ResMedTherapy::AsvAuto:
        r.bl_min_epap      = set("S.AA.MinEPAP");
        r.asvauto_min_epap = r.bl_min_epap;
        r.asvauto_max_epap = set("S.AA.MaxEPAP");
        r.asv_min_ps       = set("S.AA.MinPS");
        r.asv_max_ps       = set("S.AA.MaxPS");
        r.asv_start_press  = set("S.AA.StartPress");
        break;
    default:
        break;
    }
}

} // namespace cpapdash::parser
