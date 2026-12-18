#ifdef CPAPDASH_WITH_SEFAM

// End to end over the fixtures in tests/fixtures/sefam.
//
// They are synthetic, but they are written to the format a real 242-session
// donor card actually uses, and they exist to exercise what one card cannot: a
// corrupt checksum, channels that disagree on the recording length, an identity
// that does not match the INI. The card is the accuracy check; these are the
// refusal checks.

#include <gtest/gtest.h>

#include "cpapdash/parser/ISessionParser.h"
#include "cpapdash/parser/SefamParser.h"

#include <cmath>
#include <filesystem>
#include <string>
#include <vector>

using namespace cpapdash::parser;
namespace fs = std::filesystem;

namespace {

#ifndef CPAPDASH_PARSER_SOURCE_DIR
#define CPAPDASH_PARSER_SOURCE_DIR "."
#endif

std::string fixturePath(const std::string& name) {
    const std::string rel = "tests/fixtures/sefam/" + name;
    for (const std::string& base : {std::string(CPAPDASH_PARSER_SOURCE_DIR) + "/",
                                    std::string(""),
                                    std::string("../"),
                                    std::string("../../")}) {
        std::error_code ec;
        if (fs::exists(base + rel, ec)) return base + rel;
    }
    return {};
}

const char* kCardSession = "card/1263R/24337476/DATA_0";
const char* kCardRoot = "card";

double avgOf(const std::vector<BreathingSummary>& rows,
             std::optional<double> BreathingSummary::*field) {
    double sum = 0;
    int n = 0;
    for (const auto& r : rows) if ((r.*field).has_value()) { sum += *(r.*field); ++n; }
    return n ? sum / n : 0;
}

double avgOf(const std::vector<BreathingSummary>& rows,
             double BreathingSummary::*field) {
    double sum = 0;
    for (const auto& r : rows) sum += r.*field;
    return rows.empty() ? 0 : sum / static_cast<double>(rows.size());
}

} // namespace

// ── Detection ───────────────────────────────────────────────────────────────

TEST(SefamDetect, SessionManifestNamesTheBrand) {
    EXPECT_EQ(detectManufacturer(std::vector<std::string>{"DATA_0.INI"}),
              DeviceManufacturer::SEFAM);
    EXPECT_EQ(detectManufacturer(std::vector<std::string>{
                  "1263R/24337476/DATA_0/DATA_0.INI"}),
              DeviceManufacturer::SEFAM);
    EXPECT_EQ(detectManufacturer(std::vector<std::string>{"data_12/data_12.ini"}),
              DeviceManufacturer::SEFAM);
}

TEST(SefamDetect, AnOrdinaryIniIsNotASefamCard) {
    EXPECT_NE(detectManufacturer(std::vector<std::string>{"settings.ini"}),
              DeviceManufacturer::SEFAM);
    EXPECT_NE(detectManufacturer(std::vector<std::string>{"Report/Report.ini"}),
              DeviceManufacturer::SEFAM);
    EXPECT_NE(detectManufacturer(std::vector<std::string>{"DATA_X.INI"}),
              DeviceManufacturer::SEFAM);
    EXPECT_NE(detectManufacturer(std::vector<std::string>{"Report/DATA_0.INI"}),
              DeviceManufacturer::SEFAM);
}

TEST(SefamDetect, FoundFromTheCardRootAndFromTheSessionFolder) {
    const auto root = fixturePath(kCardRoot);
    const auto session = fixturePath(kCardSession);
    ASSERT_FALSE(root.empty());
    ASSERT_FALSE(session.empty());

    // The session sits two levels down, under <model>/<serial>/.
    EXPECT_EQ(detectManufacturer(root), DeviceManufacturer::SEFAM);
    EXPECT_EQ(detectManufacturer(session), DeviceManufacturer::SEFAM);
}

TEST(SefamDetect, FactoryBuildsTheParser) {
    auto parser = createParser(DeviceManufacturer::SEFAM);
    ASSERT_NE(parser, nullptr);
    EXPECT_EQ(parser->manufacturer(), DeviceManufacturer::SEFAM);
}

// ── A session ───────────────────────────────────────────────────────────────

TEST(SefamParse, ReadsTheIdentityFromBothTheIniAndTheData) {
    const auto dir = fixturePath(kCardSession);
    ASSERT_FALSE(dir.empty()) << "run tests/fixtures/sefam/gen/make_fixtures.py";

    SefamParser parser;
    auto s = parser.parseSession(dir, "dev-1", "");
    ASSERT_NE(s, nullptr);

    EXPECT_EQ(s->manufacturer, DeviceManufacturer::SEFAM);
    EXPECT_EQ(s->serial_number, "1263R24337476");
    // SDD-008: the model and firmware out of the INI ride with the session.
    EXPECT_EQ(s->product_name, "S.Box_AUTO");
    EXPECT_EQ(s->firmware, "VER :A020400");
    // The caller passed no name, so the model string out of the INI stands in.
    EXPECT_EQ(s->device_name, "S.Box_AUTO");

    const auto& h = parser.lastNotes().header;
    ASSERT_TRUE(h.valid);
    EXPECT_EQ(h.record_type, "#02");
    EXPECT_EQ(h.identity, "1263R24337476");
}

TEST(SefamParse, EveryBlockChecksumVerifies) {
    const auto dir = fixturePath(kCardSession);
    ASSERT_FALSE(dir.empty());

    SefamParser parser;
    auto s = parser.parseSession(dir, "dev-1", "");
    ASSERT_NE(s, nullptr);

    const auto& framing = parser.lastNotes().framing;
    ASSERT_FALSE(framing.empty());
    for (const auto& [name, f] : framing) {
        EXPECT_GT(f.blocks, 0u) << name;
        EXPECT_EQ(f.checksum_failures, 0u) << name;
        EXPECT_EQ(f.index_breaks, 0u) << name;
    }
}

TEST(SefamParse, DurationComesFromTheSamplesNotTheIni) {
    const auto dir = fixturePath(kCardSession);
    ASSERT_FALSE(dir.empty());

    SefamParser parser;
    auto s = parser.parseSession(dir, "dev-1", "");
    ASSERT_NE(s, nullptr);

    // The INI declares an eight-hour recording, as every session on the donor
    // card does. The channels hold two minutes, and two minutes is the therapy.
    ASSERT_TRUE(s->duration_seconds.has_value());
    EXPECT_EQ(*s->duration_seconds, 120);
    ASSERT_TRUE(s->session_end.has_value());
    EXPECT_EQ(*s->session_end, *s->session_start + std::chrono::seconds(120));
}

TEST(SefamParse, StartTimeComesFromTheIni) {
    const auto dir = fixturePath(kCardSession);
    ASSERT_FALSE(dir.empty());

    SefamParser parser;
    auto s = parser.parseSession(dir, "dev-1", "");
    ASSERT_NE(s, nullptr);
    ASSERT_TRUE(s->session_start.has_value());

    const std::time_t t = std::chrono::system_clock::to_time_t(*s->session_start);
    std::tm local{};
#ifdef _WIN32
    localtime_s(&local, &t);
#else
    localtime_r(&t, &local);
#endif
    EXPECT_EQ(local.tm_year + 1900, 2025);
    EXPECT_EQ(local.tm_mon + 1, 11);
    EXPECT_EQ(local.tm_mday, 10);
    EXPECT_EQ(local.tm_hour, 22);
    EXPECT_EQ(local.tm_min, 25);
}

TEST(SefamParse, PressureAndLeakLandInTheirUnits) {
    const auto dir = fixturePath(kCardSession);
    ASSERT_FALSE(dir.empty());

    SefamParser parser;
    auto s = parser.parseSession(dir, "dev-1", "");
    ASSERT_NE(s, nullptr);

    ASSERT_EQ(s->breathing_summary.size(), 2u);  // 120 s, one row a minute
    EXPECT_TRUE(s->has_summary);

    // Codes near 110 and 122, read as tenths.
    EXPECT_NEAR(avgOf(s->breathing_summary, &BreathingSummary::avg_pressure), 11.0, 0.1);
    EXPECT_NEAR(avgOf(s->breathing_summary, &BreathingSummary::therapy_pressure), 11.0, 0.1);
    EXPECT_NEAR(avgOf(s->breathing_summary, &BreathingSummary::leak_rate), 12.2, 0.1);

    // Flow is centred on nothing, as breathing is.
    EXPECT_NEAR(avgOf(s->breathing_summary, &BreathingSummary::avg_flow_rate), 0.0, 1.0);
}

TEST(SefamParse, LeakIsAlsoKeptAtTheRateTheMachineWroteIt) {
    const auto dir = fixturePath(kCardSession);
    ASSERT_FALSE(dir.empty());

    SefamParser parser;
    auto s = parser.parseSession(dir, "dev-1", "");
    ASSERT_NE(s, nullptr);
    EXPECT_EQ(s->native_samples.leak.size(), 120u);
}

// DET bit 2 marks an apnea's onset (SefamParser_Events.cpp: compared with OSCAR
// 2.2.0's reading of the donor card, hms-cpap#247). Every run is one, however
// short: the old ten-second floor kept 94 of the card's runs, 10 of them near
// one of the machine's 876 apneas.
TEST(SefamParse, ApneasComeFromDetBitTwo) {
    const auto dir = fixturePath(kCardSession);
    ASSERT_FALSE(dir.empty());

    SefamParser parser;
    auto s = parser.parseSession(dir, "dev-1", "");
    ASSERT_NE(s, nullptr);

    // The fixture's three bit-2 runs: 14 s, 11 s and a 2 s burst.
    ASSERT_EQ(s->events.size(), 3u);
    EXPECT_TRUE(s->has_events);

    // APNEA, never OBSTRUCTIVE or CENTRAL: no DET bit tells them apart.
    for (const auto& e : s->events) {
        EXPECT_EQ(e.event_type, EventType::APNEA);
        ASSERT_TRUE(e.details.has_value());
        EXPECT_EQ(*e.details, "Sefam apnea (DET bit 2)");
    }
}

// Apneas and the machine's hypopneas: an AHI, graded like any machine's.
TEST(SefamParse, TheIndexIsAnAhi) {
    const auto dir = fixturePath(kCardSession);
    ASSERT_FALSE(dir.empty());

    SefamParser parser;
    auto s = parser.parseSession(dir, "dev-1", "");
    ASSERT_NE(s, nullptr);
    ASSERT_TRUE(s->metrics.has_value());

    EXPECT_EQ(s->metrics->index_kind, SessionMetrics::IndexKind::AHI);
    EXPECT_EQ(s->metrics->total_events, 3);
    EXPECT_EQ(s->metrics->unclassified_apneas, 3);
    EXPECT_EQ(s->metrics->hypopneas, 0) << "the fixture has no bit-4 run";
    EXPECT_EQ(s->metrics->obstructive_apneas, 0);
    EXPECT_EQ(s->metrics->central_apneas, 0);

    // Three apneas in two minutes of recording.
    EXPECT_NEAR(s->metrics->ahi, 90.0, 1.5);
}

// ── The DET rules on their own (made-up codes, 25 Hz) ──────────────────────

namespace {

std::vector<double> quiet(double seconds) { return std::vector<double>(static_cast<size_t>(seconds * 25), 0.0); }
std::vector<double> flags(double seconds, unsigned bits) {
    return std::vector<double>(static_cast<size_t>(seconds * 25), static_cast<double>(bits));
}
std::vector<double> join(std::initializer_list<std::vector<double>> parts) {
    std::vector<double> out;
    for (const auto& p : parts) out.insert(out.end(), p.begin(), p.end());
    return out;
}
const auto kT0 = std::chrono::system_clock::time_point{} + std::chrono::hours(1);

}  // namespace

// Defined in SefamParser_Events.cpp (not in a header: the parser's own seam).
namespace cpapdash::parser {
std::vector<SleepEvent> sefamEventsFromDet(const std::vector<double>& codes, int freq,
                                           std::chrono::system_clock::time_point start);
}

TEST(SefamDetRules, AHypopneaPerBitFourRunObstructiveWhenBitSevenIsInIt) {
    const auto codes = join({quiet(5), flags(12, 1u << 4), quiet(20),
                             flags(4, 1u << 4), flags(10, (1u << 4) | (1u << 7)), quiet(5)});
    const auto ev = sefamEventsFromDet(codes, 25, kT0);
    ASSERT_EQ(ev.size(), 2u);
    EXPECT_EQ(ev[0].event_type, EventType::HYPOPNEA);
    EXPECT_EQ(*ev[0].details, "Sefam hypopnea, central (DET bit 4)");
    EXPECT_NEAR(ev[0].duration_seconds, 12.0, 0.05);
    EXPECT_EQ(ev[0].timestamp, kT0 + std::chrono::seconds(5));
    EXPECT_EQ(ev[1].event_type, EventType::HYPOPNEA);
    EXPECT_EQ(*ev[1].details, "Sefam hypopnea, obstructive (DET bits 4 and 7)");
    EXPECT_NEAR(ev[1].duration_seconds, 14.0, 0.05);
}

TEST(SefamDetRules, BitSevenUnderFivePercentOfTheRunIsCentral) {
    // 20 s run, bit 7 on for 0.8 s (4%): central. 1.2 s (6%): obstructive.
    const auto c = join({flags(19.2, 1u << 4), flags(0.8, (1u << 4) | (1u << 7))});
    const auto o = join({flags(18.8, 1u << 4), flags(1.2, (1u << 4) | (1u << 7))});
    EXPECT_EQ(*sefamEventsFromDet(c, 25, kT0).at(0).details, "Sefam hypopnea, central (DET bit 4)");
    EXPECT_EQ(*sefamEventsFromDet(o, 25, kT0).at(0).details, "Sefam hypopnea, obstructive (DET bits 4 and 7)");
}

TEST(SefamDetRules, BitTwoMarksCloserThanTwoSecondsAreOneApnea) {
    // 0.4 s mark, 1 s gap, 0.4 s mark: one apnea. Then 3 s gap, 0.2 s mark: another.
    const auto codes = join({quiet(2), flags(0.4, 1u << 2), quiet(1), flags(0.4, 1u << 2),
                             quiet(3), flags(0.2, 1u << 2), quiet(2)});
    const auto ev = sefamEventsFromDet(codes, 25, kT0);
    ASSERT_EQ(ev.size(), 2u);
    for (const auto& e : ev) EXPECT_EQ(e.event_type, EventType::APNEA);
    EXPECT_EQ(ev[0].timestamp, kT0 + std::chrono::seconds(2));
    EXPECT_NEAR(ev[0].duration_seconds, 1.8, 0.05);
    EXPECT_NEAR(ev[1].duration_seconds, 0.2, 0.05);
}

TEST(SefamDetRules, EventsComeOutInTimeOrderAndOtherBitsAreNotEvents) {
    const auto codes = join({flags(3, (1u << 0) | (1u << 1) | (1u << 5) | (1u << 6)),
                             flags(6, 1u << 4), quiet(2), flags(0.5, 1u << 2), quiet(1)});
    const auto ev = sefamEventsFromDet(codes, 25, kT0);
    ASSERT_EQ(ev.size(), 2u);
    EXPECT_EQ(ev[0].event_type, EventType::HYPOPNEA);
    EXPECT_EQ(ev[1].event_type, EventType::APNEA);
    EXPECT_LT(ev[0].timestamp, ev[1].timestamp);
    EXPECT_TRUE(sefamEventsFromDet({}, 25, kT0).empty());
    EXPECT_TRUE(sefamEventsFromDet(codes, 0, kT0).empty());
}

TEST(SefamParse, EveryDetBitIsStillReported) {
    const auto dir = fixturePath(kCardSession);
    ASSERT_FALSE(dir.empty());

    SefamParser parser;
    auto s = parser.parseSession(dir, "dev-1", "");
    ASSERT_NE(s, nullptr);

    // The seven bits we have not identified are reported rather than dropped, so
    // the next round of identification has somewhere to start.
    const auto& share = parser.lastNotes().det_bit_share;
    ASSERT_TRUE(share.count(1));
    ASSERT_TRUE(share.count(2));
    ASSERT_TRUE(share.count(3));
    EXPECT_NEAR(share.at(1), 2.0 / 3.0, 0.02);
    EXPECT_LT(share.at(3), 0.01);
    EXPECT_GT(share.at(3), 0.0);
}

TEST(SefamParse, StubChannelsAreNamedAndProduceNoVitals) {
    const auto dir = fixturePath(kCardSession);
    ASSERT_FALSE(dir.empty());

    SefamParser parser;
    auto s = parser.parseSession(dir, "dev-1", "");
    ASSERT_NE(s, nullptr);

    EXPECT_TRUE(s->vitals.empty());
    const auto& stubs = parser.lastNotes().stub_channels;
    EXPECT_EQ(stubs.size(), 3u);  // SPO, HRT, POS
}

// ── Oximetry, unmapped and undeclared channels ──────────────────────────────

TEST(SefamParse, OximetryBecomesVitals) {
    const auto dir = fixturePath("oximetry/DATA_1");
    ASSERT_FALSE(dir.empty());

    SefamParser parser;
    auto s = parser.parseSession(dir, "dev-2", "Bedroom");
    ASSERT_NE(s, nullptr);
    EXPECT_EQ(s->device_name, "Bedroom");

    ASSERT_EQ(s->vitals.size(), 120u);  // 1 Hz over two minutes
    ASSERT_TRUE(s->vitals[0].spo2.has_value());
    ASSERT_TRUE(s->vitals[0].heart_rate.has_value());
    EXPECT_NEAR(*s->vitals[0].spo2, 96.0, 2.5);
    EXPECT_NEAR(*s->vitals[0].heart_rate, 60.0, 6.0);
}

TEST(SefamParse, UnmappedAndUndeclaredChannelsAreReported) {
    const auto dir = fixturePath("oximetry/DATA_1");
    ASSERT_FALSE(dir.empty());

    SefamParser parser;
    auto s = parser.parseSession(dir, "dev-2", "Bedroom");
    ASSERT_NE(s, nullptr);

    const auto& notes = parser.lastNotes();
    ASSERT_EQ(notes.unmapped_channels.size(), 1u);
    EXPECT_EQ(notes.unmapped_channels[0], "THO");
    ASSERT_EQ(notes.undeclared_files.size(), 1u);
    EXPECT_EQ(notes.undeclared_files[0], "Y17");
}

// Two sessions on the donor card number their blocks from 2, with every checksum
// correct. This fixture does the same.
TEST(SefamParse, ASessionNumberingBlocksFromTwoIsStillRead) {
    const auto dir = fixturePath("oximetry/DATA_1");
    ASSERT_FALSE(dir.empty());

    SefamParser parser;
    auto s = parser.parseSession(dir, "dev-2", "");
    ASSERT_NE(s, nullptr);
    for (const auto& [name, f] : parser.lastNotes().framing)
        EXPECT_EQ(f.index_breaks, 0u) << name;
}

// ── Refusals ────────────────────────────────────────────────────────────────

TEST(SefamParse, ACardWithNothingRecordedIsRefused) {
    const auto dir = fixturePath("stubs/DATA_2");
    ASSERT_FALSE(dir.empty());

    SefamParser parser;
    EXPECT_EQ(parser.parseSession(dir, "dev-3", ""), nullptr);
}

// The block checksums are the whole reason to trust a reading of this format. A
// failure means the framing was misread, and everything after it in that channel
// is suspect.
TEST(SefamParse, ABadBlockChecksumIsRefused) {
    const auto dir = fixturePath("badsum/DATA_3");
    ASSERT_FALSE(dir.empty());

    SefamParser parser;
    EXPECT_EQ(parser.parseSession(dir, "dev-4", ""), nullptr);
}

TEST(SefamParse, ChannelsThatDisagreeOnTheRecordingLengthAreRefused) {
    const auto dir = fixturePath("spans/DATA_4");
    ASSERT_FALSE(dir.empty());

    SefamParser parser;
    EXPECT_EQ(parser.parseSession(dir, "dev-5", ""), nullptr);
}

// The file header names the device, and so does the INI. When they disagree the
// INI and the data do not belong together, and neither can be trusted about the
// other.
TEST(SefamParse, DataAndIniNamingDifferentDevicesIsRefused) {
    const auto dir = fixturePath("mismatch/DATA_5");
    ASSERT_FALSE(dir.empty());

    SefamParser parser;
    EXPECT_EQ(parser.parseSession(dir, "dev-6", ""), nullptr);
}

TEST(SefamParse, AFolderWithNoManifestIsNotASession) {
    SefamParser parser;
    EXPECT_EQ(parser.parseSession(fixturePath("card"), "dev-7", ""), nullptr);
    EXPECT_EQ(parser.parseSession("/no/such/place", "dev-7", ""), nullptr);
}

#endif // CPAPDASH_WITH_SEFAM
