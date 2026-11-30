#include <gtest/gtest.h>
#include "cpapdash/parser/EDFParser.h"
#include <cstring>
#include <string>
#include <vector>

using namespace cpapdash::parser;

namespace {

// Build an STR.edf carrying exactly the signals named, one daily record.
//
// The point of this helper is the SIGNAL SET: SDD-064 establishes what kind of
// machine wrote a file from which settings signals it contains, so a test needs to
// be able to say "a file with these labels and no others".
std::vector<uint8_t> buildSTR(const std::vector<std::string>& labels,
                              const std::vector<double>& values) {
    const int ns = (int)labels.size();
    const int header_bytes = 256 + 256 * ns;
    const int total = header_bytes + ns * 2;   // 1 record, 1 sample per signal
    std::vector<uint8_t> buf(total, ' ');

    auto put = [&](int off, int len, const std::string& v) {
        for (int i = 0; i < len; i++)
            buf[off + i] = (i < (int)v.size()) ? v[i] : ' ';
    };

    put(0, 8, "0");
    put(8, 80, "TestPatient");
    put(88, 80, "Startdate 01-MAR-2026 SRN=12345 MID=46 VID=6");
    put(168, 8, "01.03.26");
    put(176, 8, "12.00.00");
    put(184, 8, std::to_string(header_bytes));
    put(192, 44, "");
    put(236, 8, "1");                       // one daily record
    put(244, 8, "86400");                   // STR is one record per day
    put(252, 4, std::to_string(ns));

    const int base = 256;
    for (int i = 0; i < ns; i++) put(base + i * 16, 16, labels[i]);
    int off = base + ns * 16;
    for (int i = 0; i < ns; i++) put(off + i * 80, 80, "");
    off += ns * 80;
    for (int i = 0; i < ns; i++) put(off + i * 8, 8, "cmH2O");
    off += ns * 8;
    for (int i = 0; i < ns; i++) put(off + i * 8, 8, "0");        // phys min
    off += ns * 8;
    for (int i = 0; i < ns; i++) put(off + i * 8, 8, "3276");     // phys max
    off += ns * 8;
    for (int i = 0; i < ns; i++) put(off + i * 8, 8, "0");        // dig min
    off += ns * 8;
    for (int i = 0; i < ns; i++) put(off + i * 8, 8, "32760");    // dig max
    off += ns * 8;
    for (int i = 0; i < ns; i++) put(off + i * 80, 80, "");
    off += ns * 80;
    for (int i = 0; i < ns; i++) put(off + i * 8, 8, "1");        // samples/record
    off += ns * 8;
    for (int i = 0; i < ns; i++) put(off + i * 32, 32, "");

    // phys 0..3276 over dig 0..32760 => digital = value * 10.
    // The range has to hold Duration in MINUTES (480 for an eight-hour night); an
    // earlier version used a x100 scale and 480 overflowed int16 into a negative,
    // so every record looked like it had no therapy and the parser returned none.
    for (int i = 0; i < ns; i++) {
        int16_t d = (int16_t)((i < (int)values.size() ? values[i] : 0.0) * 10.0);
        buf[header_bytes + i * 2]     = (uint8_t)(d & 0xFF);
        buf[header_bytes + i * 2 + 1] = (uint8_t)((d >> 8) & 0xFF);
    }
    return buf;
}

// Every STR needs these for a record to be considered therapy at all.
const std::vector<std::string> kBase = {"Duration", "MaskEvents", "Mode"};

} // namespace

// A bi-level is identified by S.VA.* / S.S.*, NOT by its mode number and NOT by
// its model code. Ken Narod's AirCurve and five AutoSet machines all report
// MID=46, so the model cannot separate them.
TEST(STRFamily, BiLevelIsRecognisedFromItsSignals) {
    auto data = buildSTR(
        {"Duration", "MaskEvents", "Mode", "S.VA.MaxIPAP", "S.VA.MinEPAP",
         "S.VA.PS", "S.S.IPAP", "S.S.EPAP"},
        {480, 1, 8, 14, 5, 3, 8, 5});

    auto recs = EDFParser::parseSTRFromBuffer(data.data(), data.size(), "dev");
    ASSERT_FALSE(recs.empty());
    const auto& r = recs[0];

    EXPECT_EQ(r.family, STRDailyRecord::Family::BiLevel);
    // The mode is left EXACTLY as the machine reported it. Rewriting it would
    // silently change what every already-stored row means.
    EXPECT_EQ(r.mode, 8);

    ASSERT_TRUE(r.bl_max_ipap.has_value()); EXPECT_NEAR(*r.bl_max_ipap, 14.0, 0.01);
    ASSERT_TRUE(r.bl_min_epap.has_value()); EXPECT_NEAR(*r.bl_min_epap, 5.0, 0.01);
    ASSERT_TRUE(r.bl_ps.has_value());       EXPECT_NEAR(*r.bl_ps, 3.0, 0.01);
    // AirCurve parity: Mode 8 on an AirCurve 11 (S.S.* labels) is VAuto, seen
    // on its card, so S's fixed IPAP/EPAP are not this day's pressures. They
    // stay under their labels in `settings`.
    EXPECT_FALSE(r.bl_ipap.has_value());
    EXPECT_FALSE(r.bl_epap.has_value());
    EXPECT_NEAR(r.settings.at("S.S.IPAP"), 8.0, 0.01);
}

// THE REGRESSION THAT MATTERS: 3679 of 4421 fleet nights are CPAP/APAP. A change
// to how therapy pressure is modelled goes wrong by disturbing the 24 users who
// are fine in order to fix the one who is not.
TEST(STRFamily, AnAutoSetIsUnaffectedAndCarriesNoBiLevelFields) {
    auto data = buildSTR(
        {"Duration", "MaskEvents", "Mode", "S.AS.MaxPress", "S.AS.MinPress", "S.C.Press"},
        {480, 1, 1, 14, 6, 10});

    auto recs = EDFParser::parseSTRFromBuffer(data.data(), data.size(), "dev");
    ASSERT_FALSE(recs.empty());
    const auto& r = recs[0];

    EXPECT_EQ(r.family, STRDailyRecord::Family::AutoSet);
    EXPECT_EQ(r.mode, 1);
    EXPECT_FALSE(r.bl_max_ipap.has_value());
    EXPECT_FALSE(r.bl_min_epap.has_value());
    EXPECT_FALSE(r.bl_ps.has_value());
    EXPECT_FALSE(r.bl_ipap.has_value());
    EXPECT_FALSE(r.bl_epap.has_value());
}

// Platform SDD-055 D13. An AirSense 11 writes S.AS.Comfort but its limits as
// S.A.MinPress/S.A.MaxPress; reading only S.AS.* left min/max empty on every
// AirSense 11, card and Bluetooth.
TEST(STRFamily, AnAirSense11ReadsItsLimitsFromSA) {
    auto data = buildSTR(
        {"Duration", "MaskEvents", "Mode", "S.AS.Comfort", "S.A.MinPress",
         "S.A.MaxPress", "S.C.Press"},
        {480, 1, 1, 0, 6, 12, 10});

    auto recs = EDFParser::parseSTRFromBuffer(data.data(), data.size(), "dev");
    ASSERT_FALSE(recs.empty());
    const auto& r = recs[0];
    EXPECT_EQ(r.family, STRDailyRecord::Family::AutoSet);
    EXPECT_NEAR(r.min_pressure, 6.0, 0.01);
    EXPECT_NEAR(r.max_pressure, 12.0, 0.01);
}

// An AirSense 10's S.AS.* wins when both are present.
TEST(STRFamily, AnAirSense10KeepsItsSASLimits) {
    auto data = buildSTR(
        {"Duration", "MaskEvents", "Mode", "S.AS.MaxPress", "S.AS.MinPress",
         "S.A.MinPress", "S.A.MaxPress"},
        {480, 1, 1, 14, 6, 4, 20});

    auto recs = EDFParser::parseSTRFromBuffer(data.data(), data.size(), "dev");
    ASSERT_FALSE(recs.empty());
    EXPECT_NEAR(recs[0].min_pressure, 6.0, 0.01);
    EXPECT_NEAR(recs[0].max_pressure, 14.0, 0.01);
}

// Platform SDD-055 D14: every setting the STR carries is kept under its own
// label, so comfort settings (EPR type, ramp, humidity, climate) reach ingest.
TEST(STRFamily, EverySettingIsKeptUnderItsOwnLabel) {
    auto data = buildSTR(
        {"Duration", "MaskEvents", "Mode", "S.AS.Comfort", "S.A.MinPress",
         "S.A.MaxPress", "S.EPR.EPRType", "S.EPR.Level", "S.RampEnable",
         "S.RampTime", "S.HumLevel", "S.ClimateControl", "S.Mask"},
        {480, 1, 1, 1, 6, 12, 1, 2, 2, 20, 4, 1, 3});

    auto recs = EDFParser::parseSTRFromBuffer(data.data(), data.size(), "dev");
    ASSERT_FALSE(recs.empty());
    const auto& s = recs[0].settings;
    auto at = [&](const char* k) {
        auto it = s.find(k);
        return it == s.end() ? -99.0 : it->second;
    };
    EXPECT_NEAR(at("Mode"), 1, 0.01);
    EXPECT_NEAR(at("S.AS.Comfort"), 1, 0.01);
    EXPECT_NEAR(at("S.A.MinPress"), 6, 0.01);
    EXPECT_NEAR(at("S.A.MaxPress"), 12, 0.01);
    EXPECT_NEAR(at("S.EPR.EPRType"), 1, 0.01);
    EXPECT_NEAR(at("S.EPR.Level"), 2, 0.01);
    EXPECT_NEAR(at("S.RampEnable"), 2, 0.01);
    EXPECT_NEAR(at("S.RampTime"), 20, 0.01);
    EXPECT_NEAR(at("S.HumLevel"), 4, 0.01);
    EXPECT_NEAR(at("S.ClimateControl"), 1, 0.01);
    EXPECT_NEAR(at("S.Mask"), 3, 0.01);
    EXPECT_EQ(s.count("Duration"), 0u) << "only settings, not the day's figures";
}

// The STR writes -1 for a setting the machine did not set (and the Bluetooth
// rebuilt days do the same); that is "not reported", never a value.
TEST(STRFamily, ASettingWrittenAsMinusOneIsLeftOut) {
    auto data = buildSTR(
        {"Duration", "MaskEvents", "Mode", "S.AS.Comfort", "S.RampTime"},
        {480, 1, 1, -1, 0});
    auto recs = EDFParser::parseSTRFromBuffer(data.data(), data.size(), "dev");
    ASSERT_FALSE(recs.empty());
    EXPECT_EQ(recs[0].settings.count("S.AS.Comfort"), 0u);
    ASSERT_EQ(recs[0].settings.count("S.RampTime"), 1u) << "0 is a real setting (ramp off)";
    EXPECT_NEAR(recs[0].settings.at("S.RampTime"), 0, 0.01);
}

// ASV must keep working. It is the family whose enum we had been applying to
// everyone, so it is the one most at risk of being broken by the fix.
TEST(STRFamily, AsvStillClassifiesAsAsv) {
    auto data = buildSTR(
        {"Duration", "MaskEvents", "Mode", "S.AV.EPAP", "S.AA.MinEPAP", "S.AA.MaxEPAP"},
        {480, 1, 8, 6, 5, 12});

    auto recs = EDFParser::parseSTRFromBuffer(data.data(), data.size(), "dev");
    ASSERT_FALSE(recs.empty());
    EXPECT_EQ(recs[0].family, STRDailyRecord::Family::Asv);
    EXPECT_FALSE(recs[0].bl_ps.has_value());
}

// Mode 8 means DIFFERENT THINGS on different machines. This is the whole defect:
// a bi-level reporting 8 was read through the ASV enum and shown to its owner as
// "ASVAuto", a treatment for central apnea he is not on.
TEST(STRFamily, TheSameModeNumberMeansDifferentThingsPerFamily) {
    auto bilevel = buildSTR(
        {"Duration", "MaskEvents", "Mode", "S.VA.PS"}, {480, 1, 8, 3});
    auto asv = buildSTR(
        {"Duration", "MaskEvents", "Mode", "S.AV.EPAP"}, {480, 1, 8, 6});

    auto rb = EDFParser::parseSTRFromBuffer(bilevel.data(), bilevel.size(), "dev");
    auto ra = EDFParser::parseSTRFromBuffer(asv.data(), asv.size(), "dev");
    ASSERT_FALSE(rb.empty()); ASSERT_FALSE(ra.empty());

    EXPECT_EQ(rb[0].mode, ra[0].mode);              // identical number
    EXPECT_NE(rb[0].family, ra[0].family);          // different therapy
    EXPECT_EQ(rb[0].family, STRDailyRecord::Family::BiLevel);
    EXPECT_EQ(ra[0].family, STRDailyRecord::Family::Asv);
}

// hms-cpap #33, a real AirCurve 10 VAuto card (2026-09-15): VAuto is Mode 6
// there (8 on an AirCurve 11), and its STR carries TgtIPAP/TgtEPAP. The targets
// used to be read only in the ASV modes 7/8, so this card's were dropped.
TEST(STRFamily, AnAirCurve10VautoKeepsItsTargetsUnderMode6) {
    auto data = buildSTR(
        {"Duration", "MaskEvents", "Mode", "S.VA.MaxIPAP", "S.VA.MinEPAP", "S.VA.PS",
         "TgtIPAP.95", "TgtEPAP.95"},
        {367, 1, 6, 15, 8, 3, 12.6, 9.6});

    auto recs = EDFParser::parseSTRFromBuffer(data.data(), data.size(), "dev");
    ASSERT_FALSE(recs.empty());
    const auto& r = recs[0];
    EXPECT_EQ(r.family, STRDailyRecord::Family::BiLevel);
    EXPECT_EQ(r.mode, 6);
    ASSERT_TRUE(r.tgt_ipap_95.has_value()); EXPECT_NEAR(*r.tgt_ipap_95, 12.6, 0.01);
    ASSERT_TRUE(r.tgt_epap_95.has_value()); EXPECT_NEAR(*r.tgt_epap_95, 9.6, 0.01);
    // Not an ASV: its ASV settings stay empty.
    EXPECT_FALSE(r.asv_epap.has_value());
}

// The targets move out of the ASV branch, but a machine that writes none still
// has none.
TEST(STRFamily, AnAutoSetWithoutTargetSignalsHasNoTargets) {
    auto data = buildSTR(
        {"Duration", "MaskEvents", "Mode", "S.AS.MaxPress", "S.AS.MinPress"},
        {480, 1, 1, 14, 6});
    auto recs = EDFParser::parseSTRFromBuffer(data.data(), data.size(), "dev");
    ASSERT_FALSE(recs.empty());
    EXPECT_FALSE(recs[0].tgt_ipap_95.has_value());
    EXPECT_FALSE(recs[0].tgt_epap_95.has_value());
    EXPECT_FALSE(recs[0].tgt_vent_95.has_value());
}

// A fixed-pressure CPAP has only S.C.*, and a file we cannot place must say so
// rather than be guessed into a family.
TEST(STRFamily, PlainCpapAndUnknownAreDistinguished) {
    auto cpap = buildSTR({"Duration", "MaskEvents", "Mode", "S.C.Press"}, {480, 1, 0, 10});
    auto bare = buildSTR({"Duration", "MaskEvents", "Mode"}, {480, 1, 0});

    auto rc = EDFParser::parseSTRFromBuffer(cpap.data(), cpap.size(), "dev");
    auto ru = EDFParser::parseSTRFromBuffer(bare.data(), bare.size(), "dev");
    ASSERT_FALSE(rc.empty()); ASSERT_FALSE(ru.empty());

    EXPECT_EQ(rc[0].family, STRDailyRecord::Family::Cpap);
    EXPECT_EQ(ru[0].family, STRDailyRecord::Family::Unknown);
}

// ===== AirCurve parity: the day's pressures are its ACTIVE therapy's =====
//
// An AirCurve 11 writes the S and VAuto profiles on every day, whichever is in
// force (the 94-signal layout of an AirCurve 11 VAuto). The day's Mode names the
// one in force: 4 S, 8 VAuto, both seen on a real AirCurve 11's card. Reading
// both profiles gave an S night VAuto's limits, and a VAuto night S's fixed
// IPAP/EPAP, as if the machine ran both.
namespace {
const std::vector<std::string> kAirCurve11 = {
    "Duration", "MaskEvents", "Mode", "S.VA.MaxIPAP", "S.VA.MinEPAP", "S.VA.PS",
    "S.S.IPAP", "S.S.EPAP"};
}

TEST(STRFamily, AnAirCurve11SDayCarriesOnlyItsSPressures) {
    auto data = buildSTR(kAirCurve11, {480, 1, 4, 14, 5, 3, 8, 5});
    auto recs = EDFParser::parseSTRFromBuffer(data.data(), data.size(), "dev");
    ASSERT_FALSE(recs.empty());
    const auto& r = recs[0];
    EXPECT_EQ(r.mode, 4);
    ASSERT_TRUE(r.bl_ipap.has_value()); EXPECT_NEAR(*r.bl_ipap, 8.0, 0.01);
    ASSERT_TRUE(r.bl_epap.has_value()); EXPECT_NEAR(*r.bl_epap, 5.0, 0.01);
    EXPECT_FALSE(r.bl_max_ipap.has_value()) << "VAuto's limits are not in force in S";
    EXPECT_FALSE(r.bl_min_epap.has_value());
    EXPECT_FALSE(r.bl_ps.has_value());
    // Every label is still kept as written.
    EXPECT_NEAR(r.settings.at("S.VA.MaxIPAP"), 14.0, 0.01);
}

TEST(STRFamily, AnAirCurve11VAutoDayCarriesOnlyItsVAutoPressures) {
    auto data = buildSTR(kAirCurve11, {480, 1, 8, 14, 5, 3, 8, 5});
    auto recs = EDFParser::parseSTRFromBuffer(data.data(), data.size(), "dev");
    ASSERT_FALSE(recs.empty());
    const auto& r = recs[0];
    EXPECT_EQ(r.mode, 8);
    ASSERT_TRUE(r.bl_max_ipap.has_value()); EXPECT_NEAR(*r.bl_max_ipap, 14.0, 0.01);
    ASSERT_TRUE(r.bl_min_epap.has_value()); EXPECT_NEAR(*r.bl_min_epap, 5.0, 0.01);
    ASSERT_TRUE(r.bl_ps.has_value());       EXPECT_NEAR(*r.bl_ps, 3.0, 0.01);
    EXPECT_FALSE(r.bl_ipap.has_value()) << "S's fixed IPAP is not in force in VAuto";
    EXPECT_FALSE(r.bl_epap.has_value());
}

// An AirCurve 10 keeps S as S.BL.*; its VAuto is Mode 6 (hms-cpap #33's card).
TEST(STRFamily, AnAirCurve10VAutoDayKeepsItsVAutoPressures) {
    auto data = buildSTR(
        {"Duration", "MaskEvents", "Mode", "S.VA.MaxIPAP", "S.VA.MinEPAP", "S.VA.PS",
         "S.BL.IPAP", "S.BL.EPAP"},
        {367, 1, 6, 15, 8, 3, 10, 4});
    auto recs = EDFParser::parseSTRFromBuffer(data.data(), data.size(), "dev");
    ASSERT_FALSE(recs.empty());
    const auto& r = recs[0];
    ASSERT_TRUE(r.bl_max_ipap.has_value()); EXPECT_NEAR(*r.bl_max_ipap, 15.0, 0.01);
    ASSERT_TRUE(r.bl_min_epap.has_value()); EXPECT_NEAR(*r.bl_min_epap, 8.0, 0.01);
    ASSERT_TRUE(r.bl_ps.has_value());       EXPECT_NEAR(*r.bl_ps, 3.0, 0.01);
    EXPECT_FALSE(r.bl_ipap.has_value());
}

// Mode 6 is VAuto on an AirCurve 10 ONLY. On an AirCurve 11 (S.S.* labels) no
// card has shown what 6 is, so the day keeps what its labels gave, as before.
TEST(STRFamily, AnUnseenModeKeepsWhatTheLabelsGave) {
    for (int mode : {5, 6, 7}) {
        auto data = buildSTR(kAirCurve11, {480, 1, static_cast<double>(mode), 14, 5, 3, 8, 5});
        auto recs = EDFParser::parseSTRFromBuffer(data.data(), data.size(), "dev");
        ASSERT_FALSE(recs.empty());
        const auto& r = recs[0];
        EXPECT_EQ(r.mode, mode);
        EXPECT_TRUE(r.bl_max_ipap.has_value()) << mode;
        EXPECT_TRUE(r.bl_ipap.has_value()) << mode;
    }
}
