#ifdef CPAPDASH_WITH_LOWENSTEIN

#include <gtest/gtest.h>
#include "cpapdash/parser/PrismaParser.h"
#include "cpapdash/parser/EDFFile.h"
#include "cpapdash/parser/ISessionParser.h"
#include <filesystem>
#include <fstream>
#include <unistd.h>

namespace cpapdash::parser {

namespace fs = std::filesystem;

static const std::string FIXTURES = "tests/fixtures/lowenstein";

#ifndef CPAPDASH_PARSER_SOURCE_DIR
#define CPAPDASH_PARSER_SOURCE_DIR "."
#endif

// The source dir first, so ctest (which runs from the build dir, however deep)
// and a run from the repository root both find the fixtures.
static std::string fixturePath(const std::string& name) {
    const std::string rel = FIXTURES + "/" + name;
    for (const std::string& base : {std::string(CPAPDASH_PARSER_SOURCE_DIR) + "/",
                                    std::string(""),
                                    std::string("../"),
                                    std::string("../../")}) {
        std::error_code ec;
        if (fs::exists(base + rel, ec)) return base + rel;
    }
    return "";
}

// ── device.xml ──────────────────────────────────────────────────────────────

TEST(PrismaParser, ParseDeviceXml) {
    auto path = fixturePath("device.xml");
    ASSERT_FALSE(path.empty()) << "device.xml fixture not found";

    auto info = PrismaParser::parseDeviceXml(path);
    EXPECT_EQ(info.serial_number, "TESTSN00");
    EXPECT_EQ(info.device_type, 27);
    EXPECT_EQ(info.fw_version, "5.05");
    EXPECT_EQ(info.hw_version, 11);
}

// A device.xml is attacker-controlled: it arrives verbatim inside a user's
// uploaded zip. Numeric fields must never be parsed with a throwing conversion —
// in cpapdash-api parseDeviceXml runs on a detached background thread, so an
// escaping exception calls std::terminate and takes the whole service down.
// Non-numeric and out-of-range values must degrade to the struct defaults.
TEST(PrismaParser, ParseDeviceXmlMalformedNumbersDoNotThrow) {
    auto tmp = fs::temp_directory_path() /
               ("prisma_bad_devxml_" + std::to_string(::getpid()));
    fs::create_directories(tmp);
    auto path = (tmp / "device.xml").string();
    {
        std::ofstream f(path);
        f << "<Device>\n"
             "  <DeviceSerialNumber value=\"TESTSN00\"/>\n"
             "  <DeviceType value=\"not-a-number\"/>\n"
             "  <FWVersion value=\"5.05\"/>\n"
             "  <MainboardHWVersion value=\"99999999999999999999\"/>\n"
             "</Device>\n";
    }

    PrismaDeviceInfo info;
    EXPECT_NO_THROW({ info = PrismaParser::parseDeviceXml(path); });

    // The good fields still parse; the malformed numerics fall back to defaults.
    EXPECT_EQ(info.serial_number, "TESTSN00");
    EXPECT_EQ(info.fw_version, "5.05");
    EXPECT_EQ(info.device_type, 0);   // "not-a-number"        -> invalid_argument
    EXPECT_EQ(info.hw_version, 0);    // 20-digit value        -> out_of_range

    fs::remove_all(tmp);
}

// ── RespEventID mapping ─────────────────────────────────────────────────────

TEST(PrismaParser, RespEventIdMapping) {
    EXPECT_EQ(PrismaParser::mapRespEventId(101), EventType::OBSTRUCTIVE);
    EXPECT_EQ(PrismaParser::mapRespEventId(102), EventType::CENTRAL);
    EXPECT_EQ(PrismaParser::mapRespEventId(103), EventType::APNEA);
    EXPECT_EQ(PrismaParser::mapRespEventId(105), EventType::APNEA);
    EXPECT_EQ(PrismaParser::mapRespEventId(106), EventType::APNEA);
    EXPECT_EQ(PrismaParser::mapRespEventId(111), EventType::HYPOPNEA);
    EXPECT_EQ(PrismaParser::mapRespEventId(112), EventType::HYPOPNEA);
    EXPECT_EQ(PrismaParser::mapRespEventId(113), EventType::HYPOPNEA);
    EXPECT_EQ(PrismaParser::mapRespEventId(121), EventType::RERA);
    EXPECT_EQ(PrismaParser::mapRespEventId(131), EventType::VIBRATORY_SNORE);
    EXPECT_EQ(PrismaParser::mapRespEventId(151), EventType::FLOW_LIMITATION);
    EXPECT_EQ(PrismaParser::mapRespEventId(161), EventType::LARGE_LEAK);
    EXPECT_EQ(PrismaParser::mapRespEventId(181), EventType::CSR);
    EXPECT_FALSE(PrismaParser::mapRespEventId(999).has_value());
    EXPECT_FALSE(PrismaParser::mapRespEventId(4242).has_value());
    // ingest SDD-064 D4 and SDD-015 W16: seen on a SMART max, meaning open:
    // kept, in no index.
    for (int id : {231, 330, 1008, 1240, 1241, 1, 2, 3, 1007, 1101, 1111, 1118, 1126, 1129}) {
        EXPECT_TRUE(PrismaParser::isKnownUnnamedRespEventId(id)) << id;
        EXPECT_EQ(PrismaParser::mapRespEventId(id), EventType::OTHER) << id;
        EXPECT_EQ(PrismaParser::respEventName(id), nullptr) << id;
    }
    for (int id : {101, 161, 999, 1232, 1230, 1231})
        EXPECT_FALSE(PrismaParser::isKnownUnnamedRespEventId(id)) << id;
    // hms-cpap SDD-085 amendment A: named therapy start / end, still no index.
    EXPECT_EQ(PrismaParser::mapRespEventId(1230), EventType::OTHER);
    EXPECT_EQ(PrismaParser::mapRespEventId(1231), EventType::OTHER);
    EXPECT_STREQ(PrismaParser::respEventName(1230), "therapy start");
    EXPECT_STREQ(PrismaParser::respEventName(1231), "therapy end");
}

// ── Therapy mode mapping ────────────────────────────────────────────────────

TEST(PrismaParser, TherapyModeMapping) {
    EXPECT_EQ(PrismaParser::mapTherapyMode(1), 0);   // CPAP
    EXPECT_EQ(PrismaParser::mapTherapyMode(2), 1);   // APAP
    EXPECT_EQ(PrismaParser::mapTherapyMode(3), 7);   // AcSV -> ASV
    EXPECT_EQ(PrismaParser::mapTherapyMode(9), 2);   // Auto-S -> BiPAP
    EXPECT_EQ(PrismaParser::mapTherapyMode(10), 2);  // Auto-S/T -> BiPAP
    EXPECT_FALSE(PrismaParser::mapTherapyMode(99).has_value());
}

// ── WMEDF signal file ───────────────────────────────────────────────────────

TEST(PrismaParser, WmedfFileOpens) {
    auto path = fixturePath("signal_000373.wmedf");
    ASSERT_FALSE(path.empty()) << "signal_000373.wmedf fixture not found";

    EDFFile edf;
    ASSERT_TRUE(edf.open(path));

    EXPECT_EQ(edf.num_signals, 18);
    EXPECT_GT(edf.actual_records, 0);
    EXPECT_DOUBLE_EQ(edf.record_duration, 1.0);

    // Check known channel names
    EXPECT_GE(edf.findSignalExact("Pressure"), 0);
    EXPECT_GE(edf.findSignalExact("RespFlow"), 0);
    EXPECT_GE(edf.findSignalExact("LeakFlowBreath"), 0);
    EXPECT_GE(edf.findSignalExact("SpO2"), 0);
    EXPECT_GE(edf.findSignalExact("HeartFrequency"), 0);
    EXPECT_GE(edf.findSignalExact("ObstructLevel"), 0);
    EXPECT_GE(edf.findSignalExact("BreathFrequency"), 0);
    EXPECT_GE(edf.findSignalExact("BreathVolume"), 0);
}

TEST(PrismaParser, Wmedf8BitDetection) {
    auto path = fixturePath("signal_000373.wmedf");
    ASSERT_FALSE(path.empty());

    EDFFile edf;
    ASSERT_TRUE(edf.open(path));

    // Pressure should be 16-bit (#2), most others 8-bit (#1)
    int pressure_idx = edf.findSignalExact("Pressure");
    ASSERT_GE(pressure_idx, 0);
    EXPECT_EQ(edf.signals[pressure_idx].bytes_per_sample, 2);

    int breath_freq_idx = edf.findSignalExact("BreathFrequency");
    ASSERT_GE(breath_freq_idx, 0);
    EXPECT_EQ(edf.signals[breath_freq_idx].bytes_per_sample, 1);
}

TEST(PrismaParser, WmedfReadSignals) {
    auto path = fixturePath("signal_000373.wmedf");
    ASSERT_FALSE(path.empty());

    EDFFile edf;
    ASSERT_TRUE(edf.open(path));

    // Read pressure (16-bit)
    std::vector<double> pressure;
    int pressure_idx = edf.findSignalExact("Pressure");
    int count = edf.readSignal(pressure_idx, pressure);
    EXPECT_GT(count, 0);

    // Read breath frequency (8-bit)
    std::vector<double> breath_freq;
    int bf_idx = edf.findSignalExact("BreathFrequency");
    count = edf.readSignal(bf_idx, breath_freq);
    EXPECT_GT(count, 0);

    // Read SpO2 (8-bit)
    std::vector<double> spo2;
    int spo2_idx = edf.findSignalExact("SpO2");
    count = edf.readSignal(spo2_idx, spo2);
    EXPECT_GT(count, 0);
}

// ── Event XML parsing ───────────────────────────────────────────────────────

TEST(PrismaParser, ParseEventXml) {
    auto path = fixturePath("event_000373.xml");
    ASSERT_FALSE(path.empty()) << "event_000373.xml fixture not found";

    ParsedSession session;
    auto now = std::chrono::system_clock::now();
    ASSERT_TRUE(PrismaParser::parseEventXml(path, session, now));

    EXPECT_GT(session.events.size(), 0u);

    // Should have device settings from DeviceEvent elements
    ASSERT_TRUE(session.settings.has_value());
    EXPECT_TRUE(session.settings->therapy_mode.has_value());
}

TEST(PrismaParser, ParseEventXmlSmall) {
    auto path = fixturePath("event_000351.xml");
    ASSERT_FALSE(path.empty());

    ParsedSession session;
    auto now = std::chrono::system_clock::now();
    ASSERT_TRUE(PrismaParser::parseEventXml(path, session, now));

    EXPECT_GT(session.events.size(), 0u);
}

// SMART max writes RespEvent attributes spaced out (RespEventID = "101"); the
// extractor must handle both that and the tight DeviceEvent form in one file.
TEST(PrismaParser, ParseEventXmlSpacedAttributes) {
    auto tmp = fs::temp_directory_path() / "prisma_spaced_event.xml";
    {
        std::ofstream out(tmp);
        out << "<?xml version=\"1.0\" encoding=\"utf-8\"?>\n<desc>\n"
            << "<DeviceEvent  DeviceEventID=\"0\" Time=\"0\" ParameterID=\"1003\" NewValue=\"2\"/>\n"
            << "<RespEvent RespEventID = \"101\" EndTime = \"120\" Duration = \"15\"/>\n"
            << "<RespEvent RespEventID = \"102\" EndTime = \"240\" Duration = \"12\"/>\n"
            << "<RespEvent RespEventID = \"111\" EndTime = \"360\" Duration = \"20\"/>\n"
            << "<RespEvent RespEventID = \"121\" EndTime = \"480\" Duration = \"8\"/>\n"
            << "<RespEvent RespEventID = \"1230\" EndTime = \"1\" Duration = \"10\"/>\n"
            << "</desc>\n";
    }
    ParsedSession session;
    auto now = std::chrono::system_clock::now();
    ASSERT_TRUE(PrismaParser::parseEventXml(tmp.string(), session, now));

    // 4 clinical events parsed (OA, CA, hypopnea, RERA), and 1230, a known id
    // whose meaning is open, kept as OTHER (ingest SDD-064 D4).
    ASSERT_EQ(session.events.size(), 5u);
    EXPECT_EQ(session.events[4].event_type, EventType::OTHER);
    EXPECT_EQ(session.events[4].details, "prisma RespEventID 1230 (therapy start)");
    // DeviceEvent (tight form) still parsed in the same file.
    ASSERT_TRUE(session.settings.has_value());
    EXPECT_TRUE(session.settings->therapy_mode.has_value());

    fs::remove(tmp);
}

// ── Full session parse ──────────────────────────────────────────────────────

TEST(PrismaParser, FullSessionParse) {
    auto event_path = fixturePath("event_000373.xml");
    auto signal_path = fixturePath("signal_000373.wmedf");
    auto device_path = fixturePath("device.xml");
    ASSERT_FALSE(event_path.empty());
    ASSERT_FALSE(signal_path.empty());

    // Create a temp directory with the session files
    auto tmp = fs::temp_directory_path() / "prisma_test_session";
    fs::create_directories(tmp);
    fs::copy_file(event_path, tmp / "event_000373.xml", fs::copy_options::overwrite_existing);
    fs::copy_file(signal_path, tmp / "signal_000373.wmedf", fs::copy_options::overwrite_existing);
    if (!device_path.empty())
        fs::copy_file(device_path, tmp / "device.xml", fs::copy_options::overwrite_existing);

    PrismaParser parser;
    auto session = parser.parseSession(tmp.string(), "prisma_test", "Prisma 20A");

    fs::remove_all(tmp);

    ASSERT_NE(session, nullptr);
    EXPECT_EQ(session->manufacturer, DeviceManufacturer::LOWENSTEIN);
    EXPECT_EQ(session->device_id, "prisma_test");
    EXPECT_EQ(session->serial_number, "TESTSN00");
    // SDD-008: the firmware rides with the session; DeviceType has no name.
    EXPECT_EQ(session->firmware, "5.05");
    EXPECT_EQ(session->product_name, "");
    EXPECT_TRUE(session->session_start.has_value());
    EXPECT_TRUE(session->session_end.has_value());
    EXPECT_TRUE(session->duration_seconds.has_value());
    EXPECT_GT(*session->duration_seconds, 0);
    EXPECT_GT(session->events.size(), 0u);
    EXPECT_GT(session->breathing_summary.size(), 0u);
    EXPECT_TRUE(session->has_events);
    EXPECT_EQ(session->status, ParsedSession::Status::COMPLETED);

    ASSERT_TRUE(session->metrics.has_value());
    EXPECT_GE(session->metrics->ahi, 0.0);
    EXPECT_GT(session->metrics->total_events, 0);

    // Every event lies inside the recording it came with. The fixture writes
    // its times in tenths, as the machine does, so a parser that read them as
    // seconds would put the later events up to ten times past the end.
    const auto start = *session->session_start;
    const auto end = start + std::chrono::seconds(*session->duration_seconds);
    for (const auto& e : session->events) {
        EXPECT_GE(e.timestamp, start);
        EXPECT_LE(e.timestamp + std::chrono::milliseconds(
                      static_cast<long long>(e.duration_seconds * 1000)), end);
        EXPECT_LE(e.duration_seconds, 10.0);
    }
}

// hms-cpap issue #54: RespEvent EndTime and Duration are tenths of a second.
// The reporter's example: a recording starting 23:00:00 and an OA with
// EndTime 36000 and Duration 150 is a 15 s apnea that started at 23:59:45,
// not a 150 s one at 08:57:30.
TEST(PrismaParser, EventTimesAreTenthsOfASecond) {
    auto tmp = fs::temp_directory_path() / "prisma_tenths_event.xml";
    {
        std::ofstream out(tmp);
        out << "<?xml version=\"1.0\" encoding=\"utf-8\"?>\n<desc>\n"
            << "<RespEvent RespEventID = \"101\" EndTime = \"36000\" Duration = \"150\"/>\n"
            << "<RespEvent  RespEventID=\"111\" EndTime=\"36005\" Duration=\"5\"/>\n"
            << "</desc>\n";
    }
    ParsedSession session;
    const std::chrono::system_clock::time_point start{std::chrono::seconds(1700000000)};
    ASSERT_TRUE(PrismaParser::parseEventXml(tmp.string(), session, start));
    fs::remove(tmp);

    ASSERT_EQ(session.events.size(), 2u);
    EXPECT_EQ(session.events[0].event_type, EventType::OBSTRUCTIVE);
    EXPECT_DOUBLE_EQ(session.events[0].duration_seconds, 15.0);
    EXPECT_EQ(session.events[0].timestamp, start + std::chrono::seconds(3585));
    // Sub-second precision survives: 3600.5 s end, 0.5 s long.
    EXPECT_DOUBLE_EQ(session.events[1].duration_seconds, 0.5);
    EXPECT_EQ(session.events[1].timestamp, start + std::chrono::seconds(3600));
}

// ── Factory detection ───────────────────────────────────────────────────────

TEST(PrismaParser, FactoryCreatesLowenstein) {
    auto parser = createParser(DeviceManufacturer::LOWENSTEIN);
    ASSERT_NE(parser, nullptr);
    EXPECT_EQ(parser->manufacturer(), DeviceManufacturer::LOWENSTEIN);
}

TEST(PrismaParser, FactoryAutoDetectsFromDir) {
    auto tmp = fs::temp_directory_path() / "prisma_detect_test";
    fs::create_directories(tmp);

    // Create dummy files to trigger detection
    std::ofstream(tmp / "event_000001.xml") << "<desc></desc>";
    std::ofstream(tmp / "signal_000001.wmedf") << "dummy";

    auto parser = createParser(tmp.string());
    fs::remove_all(tmp);

    ASSERT_NE(parser, nullptr);
    EXPECT_EQ(parser->manufacturer(), DeviceManufacturer::LOWENSTEIN);
}

} // namespace cpapdash::parser

#endif // CPAPDASH_WITH_LOWENSTEIN
