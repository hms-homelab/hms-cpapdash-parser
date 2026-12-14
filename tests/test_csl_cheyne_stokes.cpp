// A ResMed CSL holds the machine's Cheyne-Stokes stretches as pairs of
// annotations of no duration, "CSR Start" then "CSR End". The parser used to
// look only at whether a CSL existed; every stretch in it went unread.
//
// The files here are built with writeResMedAnnotations, in the layout an
// AirSense 11 writes (a 768-byte header, a 64-byte record per annotation), so
// an empty CSL is 832 bytes and one stretch makes it 960, the sizes a real
// AirSense 11 card shows.
#include <gtest/gtest.h>

#include "cpapdash/parser/EDFFile.h"
#include "cpapdash/parser/EDFParser.h"
#include "cpapdash/parser/EDFWriter.h"
#include "cpapdash/parser/Models.h"

#include <chrono>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

using namespace cpapdash::parser;
namespace fs = std::filesystem;

namespace {

const WallClock kStart{2026, 3, 14, 23, 0, 0};

void writeField(std::vector<uint8_t>& buf, int off, int len, const std::string& v) {
    for (int i = 0; i < len; ++i)
        buf[off + i] = (i < static_cast<int>(v.size())) ? v[i] : ' ';
}

// A minimal one-minute BRP, so a session has the checkpoint it requires.
std::vector<uint8_t> buildBRP() {
    const int ns = 1, spr = 1500;
    const int header_bytes = 256 + 256 * ns;
    std::vector<uint8_t> buf(header_bytes + spr * 2, 0);
    writeField(buf, 0, 8, "0");
    writeField(buf, 8, 80, "X");
    writeField(buf, 88, 80, "Startdate");
    writeField(buf, 168, 8, "14.03.26");
    writeField(buf, 176, 8, "23.00.00");
    writeField(buf, 184, 8, std::to_string(header_bytes));
    writeField(buf, 192, 44, "");
    writeField(buf, 236, 8, "1");
    writeField(buf, 244, 8, "60");
    writeField(buf, 252, 4, std::to_string(ns));
    int base = 256;
    for (auto [w, v] : std::vector<std::pair<int, std::string>>{
             {16, "Flow.40ms"}, {80, ""}, {8, "L/s"}, {8, "-2"}, {8, "3"},
             {8, "-1000"}, {8, "1500"}, {80, ""}, {8, std::to_string(spr)}, {32, ""}}) {
        writeField(buf, base, w * ns, v);
        base += w * ns;
    }
    return buf;
}

std::vector<uint8_t> annotations(const std::vector<EDFWriteAnnotation>& a) {
    ResMedAnnotationFile f;
    f.start = kStart;
    f.serial = "00000000000";
    f.model_id = 46;
    f.annotations = a;
    return writeResMedAnnotations(f);
}

std::unique_ptr<ParsedSession> parse(const std::vector<uint8_t>& csl,
                                     const std::vector<uint8_t>& eve = {}) {
    static const auto brp = buildBRP();
    EDFParser::SessionBuffers b;
    b.brp.push_back({brp.data(), brp.size()});
    if (!eve.empty()) b.eve.push_back({eve.data(), eve.size()});
    b.csl.push_back({csl.data(), csl.size()});
    return EDFParser::parseSessionFromBuffers(b, "dev", "ResMed");
}

std::vector<SleepEvent> csr(const ParsedSession& s) {
    std::vector<SleepEvent> out;
    for (const auto& e : s.events)
        if (e.event_type == EventType::CSR) out.push_back(e);
    return out;
}

std::chrono::system_clock::time_point startOf(const std::vector<uint8_t>& file) {
    EDFFile edf;
    EXPECT_TRUE(edf.open(file.data(), file.size()));
    return edf.getStartTime();
}

}  // namespace

TEST(CslCheyneStokes, OneStretchIsOneEventFromStartToEnd) {
    const auto csl = annotations({{9687, 0, "CSR Start"}, {10497, 0, "CSR End"}});
    ASSERT_EQ(csl.size(), 960u) << "the size an AirSense 11 CSL with one stretch has";

    auto s = parse(csl);
    ASSERT_NE(s, nullptr);
    const auto c = csr(*s);
    ASSERT_EQ(c.size(), 1u) << "a Start and its End are one stretch, not two events";
    EXPECT_DOUBLE_EQ(c[0].duration_seconds, 810.0);
    EXPECT_EQ(c[0].timestamp, startOf(csl) + std::chrono::seconds(9687));
    EXPECT_EQ(c[0].details.value_or(""), "CSR");
}

TEST(CslCheyneStokes, EveryStretchOfTheNightIsRead) {
    const auto csl = annotations({{706, 0, "CSR Start"}, {1613, 0, "CSR End"},
                                  {9252, 0, "CSR Start"}, {10242, 0, "CSR End"}});
    auto s = parse(csl);
    ASSERT_NE(s, nullptr);
    const auto c = csr(*s);
    ASSERT_EQ(c.size(), 2u);
    EXPECT_DOUBLE_EQ(c[0].duration_seconds, 907.0);
    EXPECT_DOUBLE_EQ(c[1].duration_seconds, 990.0);
}

TEST(CslCheyneStokes, AnEmptyCslAddsNothingAndStillMarksTheSummary) {
    const auto csl = annotations({});
    ASSERT_EQ(csl.size(), 832u) << "Recording starts alone, as on a night without Cheyne-Stokes";
    auto s = parse(csl);
    ASSERT_NE(s, nullptr);
    EXPECT_TRUE(csr(*s).empty());
    EXPECT_TRUE(s->events.empty()) << "\"Recording starts\" in a CSL is not an event";
    EXPECT_TRUE(s->has_summary);
}

TEST(CslCheyneStokes, AStartWithNoEndKeepsItsStartAndNoLength) {
    auto s = parse(annotations({{1200, 0, "CSR Start"}}));
    ASSERT_NE(s, nullptr);
    const auto c = csr(*s);
    ASSERT_EQ(c.size(), 1u) << "the start is known, so it is kept";
    EXPECT_DOUBLE_EQ(c[0].duration_seconds, 0.0) << "the end is not known, so it is not guessed";
    EXPECT_EQ(c[0].details.value_or(""), "CSR Start");
}

TEST(CslCheyneStokes, AnEndWithNoStartIsSkipped) {
    auto s = parse(annotations({{500, 0, "CSR End"}, {900, 0, "CSR Start"}, {1500, 0, "CSR End"}}));
    ASSERT_NE(s, nullptr);
    const auto c = csr(*s);
    ASSERT_EQ(c.size(), 1u);
    EXPECT_DOUBLE_EQ(c[0].duration_seconds, 600.0);
}

TEST(CslCheyneStokes, AStretchIsInNoIndexAndNotTimeInApnea) {
    const auto eve = annotations({{3000, 14, "Obstructive Apnea"}});
    const auto csl = annotations({{9687, 0, "CSR Start"}, {10497, 0, "CSR End"}});
    auto s = parse(csl, eve);
    ASSERT_NE(s, nullptr);
    ASSERT_TRUE(s->metrics);
    EXPECT_EQ(s->metrics->obstructive_apneas, 1);
    ASSERT_TRUE(s->metrics->max_event_duration);
    EXPECT_DOUBLE_EQ(*s->metrics->max_event_duration, 14.0)
        << "a 13-minute stretch is not the night's longest apnea";
    EXPECT_DOUBLE_EQ(*s->metrics->avg_event_duration, 14.0);
}

TEST(CslCheyneStokes, TheDirectoryFormReadsTheCslToo) {
    const fs::path dir = fs::temp_directory_path() / ("csl_" + std::to_string(::getpid()));
    fs::create_directories(dir);
    auto put = [&](const std::string& name, const std::vector<uint8_t>& b) {
        std::ofstream(dir / name, std::ios::binary).write(reinterpret_cast<const char*>(b.data()), b.size());
    };
    put("20260314_230000_BRP.edf", buildBRP());
    put("20260314_230000_CSL.edf", annotations({{1905, 0, "CSR Start"}, {3385, 0, "CSR End"}}));

    auto s = EDFParser::parseSession(dir.string(), "dev", "ResMed");
    fs::remove_all(dir);
    ASSERT_NE(s, nullptr);
    const auto c = csr(*s);
    ASSERT_EQ(c.size(), 1u);
    EXPECT_DOUBLE_EQ(c[0].duration_seconds, 1480.0);
}
