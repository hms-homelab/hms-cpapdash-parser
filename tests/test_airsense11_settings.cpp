#include <gtest/gtest.h>
#include "cpapdash/parser/AirSense11Settings.h"
#include "cpapdash/parser/TherapyProfile.h"

#include <chrono>
#include <cstdint>
#include <map>
#include <optional>
#include <string>
#include <utility>
#include <vector>

using namespace cpapdash::parser;

// A tiny protobuf writer, so the fixtures are built from the documented field
// numbers and not from the reader under test. No real machine: every number
// here is made up.
namespace {

using Bytes = std::vector<uint8_t>;
using Clock = std::chrono::system_clock;

Bytes varint(uint64_t n) {
    Bytes out;
    do {
        uint8_t b = n & 0x7F;
        n >>= 7;
        out.push_back(n ? (b | 0x80) : b);
    } while (n);
    return out;
}

void append(Bytes& to, const Bytes& b) { to.insert(to.end(), b.begin(), b.end()); }

Bytes fieldVarint(uint32_t num, uint64_t v) {
    Bytes out = varint(static_cast<uint64_t>(num) << 3);
    append(out, varint(v));
    return out;
}

Bytes fieldBytes(uint32_t num, const Bytes& v) {
    Bytes out = varint((static_cast<uint64_t>(num) << 3) | 2);
    append(out, varint(v.size()));
    append(out, v);
    return out;
}

Bytes message(const std::map<uint32_t, uint64_t>& members) {
    Bytes out;
    for (const auto& [k, v] : members) append(out, fieldVarint(k, v));
    return out;
}

constexpr uint64_t kT0 = 1'780'000'000'000ULL;   // an applied time, ms

struct Profile {
    uint32_t slot;
    std::map<uint32_t, uint64_t> fields;   // field 1 is the mode
};

/// One settings record: applied at `applied_ms`, `active` the active slot.
Bytes record(uint64_t applied_ms, uint32_t active, const std::vector<Profile>& profiles,
             const std::vector<std::pair<uint32_t, std::map<uint32_t, uint64_t>>>& features = {}) {
    Bytes rec;
    Bytes attrs = fieldVarint(1, applied_ms);
    append(attrs, fieldVarint(4, 0));
    append(rec, fieldBytes(1, attrs));
    Bytes act = fieldVarint(1, active);
    append(act, fieldVarint(2, 3));
    append(act, fieldVarint(2, 5));
    append(rec, fieldBytes(2, act));
    Bytes ther;
    for (const auto& p : profiles) append(ther, fieldBytes(p.slot, message(p.fields)));
    append(rec, fieldBytes(3, ther));
    Bytes feat;
    for (const auto& [n, f] : features) append(feat, fieldBytes(n, message(f)));
    if (!feat.empty()) append(rec, fieldBytes(4, feat));
    return fieldBytes(3, rec);
}

std::optional<double> valueOf(const AirSense11SettingsRecord& r, const std::string& label) {
    for (const auto& [k, v] : r.values.values)
        if (k == label) return v;
    return std::nullopt;
}

Clock::time_point at(uint64_t ms) {
    return Clock::time_point(std::chrono::duration_cast<Clock::duration>(std::chrono::milliseconds(ms)));
}

const Profile kAutoSet{1, {{1, 2}, {2, 500}, {3, 700}, {4, 1500}}};
const Profile kVAuto{9, {{1, 7}, {2, 450}, {3, 1800}, {4, 600}, {5, 250}, {6, 1900}, {7, 400}, {8, 3}, {9, 4}}};
const Profile kAsv{7, {{1, 8}, {2, 400}, {3, 900}, {4, 700}, {5, 250}}};

}  // namespace

TEST(AirSense11Settings, LooksLikeASettingsSpoolOnly) {
    const Bytes spool = record(kT0, 1, {kAutoSet});
    EXPECT_TRUE(AirSense11SettingsParser::looksLike(spool.data(), spool.size()));

    // A Summary spool's records are field 2 at the top: not this.
    Bytes summary = fieldBytes(2, message({{1, 1}, {2, kT0}, {3, kT0 + 86'400'000ULL}, {5, 400}}));
    EXPECT_FALSE(AirSense11SettingsParser::looksLike(summary.data(), summary.size()));

    const Bytes junk = {0xFF, 0xFF, 0xFF};
    EXPECT_FALSE(AirSense11SettingsParser::looksLike(junk.data(), junk.size()));
    EXPECT_FALSE(AirSense11SettingsParser::looksLike(nullptr, 0));
}

TEST(AirSense11Settings, AutoSetRecordAsTheStrColumns) {
    const Bytes spool = record(kT0, 1, {kAutoSet, kAsv},
                               {{2, {{1, 2}, {2, 1}, {3, 2}, {4, 200}}},
                                {3, {{1, 2}, {2, 4500}}},
                                {5, {{1, 3}, {2, 3}, {3, 1}}},
                                {6, {{1, 1}, {2, 2}, {3, 5}, {4, 3}, {5, 2840}}}});
    const auto recs = AirSense11SettingsParser::parse(spool.data(), spool.size());
    ASSERT_EQ(recs.size(), 1u);
    const auto& r = recs[0];
    EXPECT_EQ(r.applied, at(kT0));
    EXPECT_EQ(r.active_profile, 1);
    EXPECT_EQ(r.active_mode, 2);

    EXPECT_EQ(valueOf(r, "Mode"), 1.0);   // AutoSet is the STR's Mode 1
    EXPECT_DOUBLE_EQ(*valueOf(r, "S.A.StartPress"), 5.0);
    EXPECT_DOUBLE_EQ(*valueOf(r, "S.A.MinPress"), 7.0);
    EXPECT_DOUBLE_EQ(*valueOf(r, "S.A.MaxPress"), 15.0);
    // Every profile the record carries is written, active or not, as the card does.
    EXPECT_DOUBLE_EQ(*valueOf(r, "S.AV.EPAP"), 9.0);
    EXPECT_DOUBLE_EQ(*valueOf(r, "S.AV.MinPS"), 2.5);

    EXPECT_EQ(valueOf(r, "S.EPR.ClinEnable"), 2.0);
    EXPECT_EQ(valueOf(r, "S.EPR.EPREnable"), 1.0);
    EXPECT_EQ(valueOf(r, "S.EPR.EPRType"), 2.0);
    EXPECT_DOUBLE_EQ(*valueOf(r, "S.EPR.Level"), 2.0);
    EXPECT_EQ(valueOf(r, "S.RampEnable"), 2.0);
    EXPECT_DOUBLE_EQ(*valueOf(r, "S.RampTime"), 45.0);
    EXPECT_EQ(valueOf(r, "S.Mask"), 3.0);
    EXPECT_EQ(valueOf(r, "S.Tube"), 3.0);
    EXPECT_EQ(valueOf(r, "S.ABFilter"), 1.0);
    EXPECT_EQ(valueOf(r, "S.ClimateControl"), 1.0);
    EXPECT_EQ(valueOf(r, "S.HumEnable"), 2.0);
    EXPECT_EQ(valueOf(r, "S.HumLevel"), 5.0);
    EXPECT_EQ(valueOf(r, "S.TempEnable"), 3.0);
    EXPECT_DOUBLE_EQ(*valueOf(r, "S.Temp"), 28.4);
}

TEST(AirSense11Settings, VAutoActiveIsMode8WithTimesInSeconds) {
    const Bytes spool = record(kT0, 9, {kAutoSet, kVAuto});
    const auto recs = AirSense11SettingsParser::parse(spool.data(), spool.size());
    ASSERT_EQ(recs.size(), 1u);
    const auto& r = recs[0];
    EXPECT_EQ(r.active_mode, 7);
    EXPECT_EQ(valueOf(r, "Mode"), 8.0);
    EXPECT_DOUBLE_EQ(*valueOf(r, "S.VA.StartPress"), 4.5);
    EXPECT_DOUBLE_EQ(*valueOf(r, "S.VA.MaxIPAP"), 18.0);
    EXPECT_DOUBLE_EQ(*valueOf(r, "S.VA.MinEPAP"), 6.0);
    EXPECT_DOUBLE_EQ(*valueOf(r, "S.VA.PS"), 2.5);
    EXPECT_DOUBLE_EQ(*valueOf(r, "S.VA.TiMax"), 1.9);
    EXPECT_DOUBLE_EQ(*valueOf(r, "S.VA.TiMin"), 0.4);
    EXPECT_EQ(valueOf(r, "S.VA.Trigger"), 3.0);
    EXPECT_EQ(valueOf(r, "S.VA.Cycle"), 4.0);
}

// The layout an AirCurve 11 sends: CPAP in slot 3, Spont in slot
// 4, VAuto in slot 9, and the active field naming the STR's Mode code (8 for
// VAuto, 4 for Spont), not a slot. Its card said Mode 8 and Mode 4 on those
// days; read as a slot, VAuto active (8) named no profile and the STR went out
// with Mode -1 ("PAP Mode: Unknown" in OSCAR).
TEST(AirSense11Settings, TheActiveFieldIsTheStrModeCodeOnAnAirCurve) {
    const Profile cpap{3, {{1, 1}, {2, 1000}, {3, 400}}};
    const Profile spont{4, {{1, 4}, {2, 400}, {3, 1200}, {4, 800}}};
    const Profile vauto{9, {{1, 7}, {2, 400}, {3, 1400}, {4, 1000}, {5, 300}}};
    Bytes spool = record(kT0, 8, {cpap, spont, vauto});
    append(spool, record(kT0 + 1000, 4, {cpap, spont, vauto}));
    const auto recs = AirSense11SettingsParser::parse(spool.data(), spool.size());
    ASSERT_EQ(recs.size(), 2u);
    EXPECT_EQ(recs[0].active_profile, 8);
    EXPECT_EQ(recs[0].active_mode, 7);
    EXPECT_EQ(valueOf(recs[0], "Mode"), 8.0);
    EXPECT_DOUBLE_EQ(*valueOf(recs[0], "S.VA.MaxIPAP"), 14.0);
    EXPECT_DOUBLE_EQ(*valueOf(recs[0], "S.VA.MinEPAP"), 10.0);
    EXPECT_DOUBLE_EQ(*valueOf(recs[0], "S.VA.PS"), 3.0);
    EXPECT_EQ(recs[1].active_mode, 4);
    EXPECT_EQ(valueOf(recs[1], "Mode"), 4.0);
}

TEST(AirSense11Settings, ModeLeftOutWhenItsStrCodeIsUnknown) {
    // ASV active: its STR Mode code was never seen on a card.
    const Bytes spool = record(kT0, 7, {kAutoSet, kAsv});
    const auto recs = AirSense11SettingsParser::parse(spool.data(), spool.size());
    ASSERT_EQ(recs.size(), 1u);
    EXPECT_EQ(recs[0].active_mode, 8);
    EXPECT_FALSE(valueOf(recs[0], "Mode").has_value());
    EXPECT_TRUE(valueOf(recs[0], "S.A.MinPress").has_value());   // the rest is still written
}

TEST(AirSense11Settings, RecordsInOrderAndACutStreamKeepsTheWholeOnes) {
    Bytes spool = record(kT0, 1, {kAutoSet});
    Profile changed = kAutoSet;
    changed.fields[3] = 400;
    append(spool, record(kT0 + 60'000, 1, {changed}));
    const auto recs = AirSense11SettingsParser::parse(spool.data(), spool.size());
    ASSERT_EQ(recs.size(), 2u);
    EXPECT_DOUBLE_EQ(*valueOf(recs[0], "S.A.MinPress"), 7.0);
    EXPECT_DOUBLE_EQ(*valueOf(recs[1], "S.A.MinPress"), 4.0);

    const Bytes cut(spool.begin(), spool.end() - 5);
    const auto partial = AirSense11SettingsParser::parse(cut.data(), cut.size());
    ASSERT_EQ(partial.size(), 1u);
    EXPECT_EQ(partial[0].applied, at(kT0));
}

TEST(AirSense11Settings, ADayTakesTheLastChangeBeforeItEnds) {
    // Day D runs noon to noon. A change in D's evening is already in D's
    // record; a change after D's end belongs to the next day.
    const uint64_t day_end = kT0 + 10ULL * 3'600'000ULL;
    Bytes spool = record(kT0, 1, {kAutoSet});                              // before D
    Profile evening = kAutoSet;
    evening.fields[3] = 400;
    append(spool, record(kT0 + 6ULL * 3'600'000ULL, 1, {evening}));        // D's evening
    Profile later = kAutoSet;
    later.fields[3] = 900;
    append(spool, record(day_end + 1, 1, {later}));                         // after D
    const auto recs = AirSense11SettingsParser::parse(spool.data(), spool.size());
    ASSERT_EQ(recs.size(), 3u);

    const auto* d = AirSense11SettingsParser::inForce(recs, at(day_end));
    ASSERT_NE(d, nullptr);
    EXPECT_DOUBLE_EQ(*valueOf(*d, "S.A.MinPress"), 4.0);

    // A day that ended before the first record: the history does not reach it.
    EXPECT_EQ(AirSense11SettingsParser::inForce(recs, at(kT0)), nullptr);
    EXPECT_EQ(AirSense11SettingsParser::inForce({}, at(day_end)), nullptr);
}

// ===== AirCurve parity: every therapy's pressures from the active profile =====
//
// A record carries every profile; the day's bi-level / ASV pressures are the
// active one's. Over Bluetooth the active profile is known by its own mode code
// for every therapy, so S/T, Timed, ASV and ASVAuto get their pressures too,
// while Mode stays unwritten for the ones no card has shown.
namespace {

std::map<std::string, double> labels(const AirSense11SettingsRecord& r) {
    return {r.values.values.begin(), r.values.values.end()};
}

STRDailyRecord dayFrom(const AirSense11SettingsRecord& rec) {
    STRDailyRecord r;
    // What a reader that took every profile's labels would have filled.
    r.bl_max_ipap = 20; r.bl_min_epap = 4; r.bl_ps = 4; r.bl_ipap = 12; r.bl_epap = 6;
    applyTherapySettings(r, STRDailyRecord::Family::Unknown,
                         AirSense11SettingsParser::therapyOf(rec), labels(rec));
    return r;
}

// Every bi-level and ASV profile in one record, as an AirCurve 11 ST or ASV keeps them.
const Profile kSpont{4, {{1, 4}, {2, 400}, {3, 1100}, {4, 600}}};
const Profile kSt{5, {{1, 5}, {2, 400}, {3, 1300}, {4, 700}, {6, 1200}}};
const Profile kTimed{6, {{1, 6}, {2, 400}, {3, 1500}, {4, 800}, {6, 1400}, {7, 1200}}};
const Profile kAsvAuto{10, {{1, 9}, {2, 450}, {3, 1300}, {4, 550}, {5, 1200}, {6, 300}}};

AirSense11SettingsRecord only(const std::vector<AirSense11SettingsRecord>& recs) {
    EXPECT_EQ(recs.size(), 1u);
    return recs.at(0);
}

}  // namespace

TEST(AirSense11Settings, TheActiveProfileNamesTheTherapy) {
    EXPECT_EQ(therapyOfSpoolMode(1), ResMedTherapy::Cpap);
    EXPECT_EQ(therapyOfSpoolMode(2), ResMedTherapy::AutoSet);
    EXPECT_EQ(therapyOfSpoolMode(4), ResMedTherapy::Spont);
    EXPECT_EQ(therapyOfSpoolMode(5), ResMedTherapy::ST);
    EXPECT_EQ(therapyOfSpoolMode(6), ResMedTherapy::Timed);
    EXPECT_EQ(therapyOfSpoolMode(7), ResMedTherapy::VAuto);
    EXPECT_EQ(therapyOfSpoolMode(8), ResMedTherapy::Asv);
    EXPECT_EQ(therapyOfSpoolMode(9), ResMedTherapy::AsvAuto);
    EXPECT_EQ(therapyOfSpoolMode(12), ResMedTherapy::AutoSetForHer);
    EXPECT_EQ(therapyOfSpoolMode(10), ResMedTherapy::Unknown);   // iVAPS: no labels known
    // The STR codes a card has shown, and only those.
    EXPECT_EQ(strModeOfTherapy(ResMedTherapy::AutoSet), 1);
    EXPECT_EQ(strModeOfTherapy(ResMedTherapy::Spont), 4);
    EXPECT_EQ(strModeOfTherapy(ResMedTherapy::VAuto), 8);
    for (auto t : {ResMedTherapy::ST, ResMedTherapy::Timed, ResMedTherapy::Asv,
                   ResMedTherapy::AsvAuto, ResMedTherapy::Cpap, ResMedTherapy::AutoSetForHer})
        EXPECT_EQ(strModeOfTherapy(t), -1);
}

TEST(AirSense11Settings, AnStDayCarriesItsStPressures) {
    const Bytes spool = record(kT0, 5, {kSpont, kSt, kTimed});
    const auto& rec = only(AirSense11SettingsParser::parse(spool.data(), spool.size()));
    EXPECT_EQ(rec.active_mode, 5);
    EXPECT_FALSE(valueOf(rec, "Mode").has_value()) << "no card has shown S/T's code";
    const auto r = dayFrom(rec);
    ASSERT_TRUE(r.bl_ipap.has_value()); EXPECT_DOUBLE_EQ(*r.bl_ipap, 13.0);
    ASSERT_TRUE(r.bl_epap.has_value()); EXPECT_DOUBLE_EQ(*r.bl_epap, 7.0);
    EXPECT_FALSE(r.bl_max_ipap.has_value());
    EXPECT_FALSE(r.bl_ps.has_value());
    EXPECT_DOUBLE_EQ(*valueOf(rec, "S.ST.RespRate"), 12.0);
}

TEST(AirSense11Settings, ATimedDayCarriesItsTimedPressures) {
    const Bytes spool = record(kT0, 6, {kSpont, kSt, kTimed});
    const auto& rec = only(AirSense11SettingsParser::parse(spool.data(), spool.size()));
    EXPECT_EQ(rec.active_mode, 6);
    const auto r = dayFrom(rec);
    ASSERT_TRUE(r.bl_ipap.has_value()); EXPECT_DOUBLE_EQ(*r.bl_ipap, 15.0);
    ASSERT_TRUE(r.bl_epap.has_value()); EXPECT_DOUBLE_EQ(*r.bl_epap, 8.0);
    EXPECT_DOUBLE_EQ(*valueOf(rec, "S.T.Ti"), 1.2);
}

TEST(AirSense11Settings, AnAsvDayCarriesItsEpapAndPressureSupport) {
    const Bytes spool = record(kT0, 7, {kAsv, kAsvAuto});
    const auto& rec = only(AirSense11SettingsParser::parse(spool.data(), spool.size()));
    EXPECT_EQ(rec.active_mode, 8);
    const auto r = dayFrom(rec);
    ASSERT_TRUE(r.bl_epap.has_value()); EXPECT_DOUBLE_EQ(*r.bl_epap, 9.0);
    ASSERT_TRUE(r.asv_epap.has_value()); EXPECT_DOUBLE_EQ(*r.asv_epap, 9.0);
    ASSERT_TRUE(r.asv_max_ps.has_value()); EXPECT_DOUBLE_EQ(*r.asv_max_ps, 7.0);
    ASSERT_TRUE(r.asv_min_ps.has_value()); EXPECT_DOUBLE_EQ(*r.asv_min_ps, 2.5);
    ASSERT_TRUE(r.asv_start_press.has_value()); EXPECT_DOUBLE_EQ(*r.asv_start_press, 4.0);
    EXPECT_FALSE(r.bl_ipap.has_value());
    EXPECT_FALSE(r.bl_max_ipap.has_value());
    EXPECT_FALSE(r.asvauto_min_epap.has_value());
}

TEST(AirSense11Settings, AnAsvAutoDayCarriesItsEpapRangeAndPressureSupport) {
    const Bytes spool = record(kT0, 10, {kAsv, kAsvAuto});
    const auto& rec = only(AirSense11SettingsParser::parse(spool.data(), spool.size()));
    EXPECT_EQ(rec.active_mode, 9);
    EXPECT_FALSE(valueOf(rec, "Mode").has_value());
    const auto r = dayFrom(rec);
    ASSERT_TRUE(r.bl_min_epap.has_value()); EXPECT_DOUBLE_EQ(*r.bl_min_epap, 5.5);
    ASSERT_TRUE(r.asvauto_min_epap.has_value()); EXPECT_DOUBLE_EQ(*r.asvauto_min_epap, 5.5);
    ASSERT_TRUE(r.asvauto_max_epap.has_value()); EXPECT_DOUBLE_EQ(*r.asvauto_max_epap, 13.0);
    ASSERT_TRUE(r.asv_max_ps.has_value()); EXPECT_DOUBLE_EQ(*r.asv_max_ps, 12.0);
    ASSERT_TRUE(r.asv_min_ps.has_value()); EXPECT_DOUBLE_EQ(*r.asv_min_ps, 3.0);
    ASSERT_TRUE(r.asv_start_press.has_value()); EXPECT_DOUBLE_EQ(*r.asv_start_press, 4.5);
    EXPECT_FALSE(r.bl_epap.has_value());
    EXPECT_FALSE(r.asv_epap.has_value());
}

// An AirSense keeps every bi-level profile's labels too; an AutoSet day has none.
TEST(AirSense11Settings, AnAutoSetDayCarriesNoBiLevelPressures) {
    const Bytes spool = record(kT0, 1, {kAutoSet, kVAuto, kAsv});
    const auto& rec = only(AirSense11SettingsParser::parse(spool.data(), spool.size()));
    const auto r = dayFrom(rec);
    EXPECT_FALSE(r.bl_max_ipap.has_value());
    EXPECT_FALSE(r.bl_min_epap.has_value());
    EXPECT_FALSE(r.bl_ps.has_value());
    EXPECT_FALSE(r.bl_ipap.has_value());
    EXPECT_FALSE(r.bl_epap.has_value());
    EXPECT_FALSE(r.asv_epap.has_value());
}

// The family the machine's identity names wins over an active profile: a
// CPAP/AutoSet machine has no bi-level pressures, and a therapy no profile names
// leaves the record as the labels filled it.
TEST(AirSense11Settings, TheFamilyAndAnUnknownTherapyAreRespected) {
    STRDailyRecord r;
    r.bl_ipap = 8;
    applyTherapySettings(r, STRDailyRecord::Family::AutoSet, ResMedTherapy::Unknown, {});
    EXPECT_FALSE(r.bl_ipap.has_value());

    STRDailyRecord b;
    b.bl_ipap = 8; b.bl_max_ipap = 14;
    applyTherapySettings(b, STRDailyRecord::Family::BiLevel, ResMedTherapy::Unknown,
                         {{"S.S.IPAP", 9}});
    EXPECT_DOUBLE_EQ(*b.bl_ipap, 8.0);
    EXPECT_DOUBLE_EQ(*b.bl_max_ipap, 14.0);
}
