#ifdef CPAPDASH_WITH_LOWENSTEIN

// SDD-015: prisma files written as the machine writes them.
//
// The round-trip rule: every tree the writer makes is read back here by
// PrismaParser. The golden files under tests/fixtures/lowenstein/writer/ come
// from gen/make_writer_golden.py, an independent implementation of the same
// layout; the writer must equal them byte for byte. All data is synthetic
// (serial 12345678, a night in January 2030).

#include <gtest/gtest.h>
#include "cpapdash/parser/PrismaCardWriter.h"
#include "cpapdash/parser/PrismaParser.h"
#include "cpapdash/parser/EDFFile.h"

#include <filesystem>
#include <fstream>
#include <set>
#include <unistd.h>

namespace cpapdash::parser {

namespace fs = std::filesystem;

#ifndef CPAPDASH_PARSER_SOURCE_DIR
#define CPAPDASH_PARSER_SOURCE_DIR "."
#endif

namespace {

std::string goldenDir() {
    for (const std::string& base : {std::string(CPAPDASH_PARSER_SOURCE_DIR) + "/", std::string(""),
                                    std::string("../"), std::string("../../")}) {
        const std::string p = base + "tests/fixtures/lowenstein/writer";
        std::error_code ec;
        if (fs::is_directory(p, ec)) return p;
    }
    return "";
}

std::vector<uint8_t> readFile(const fs::path& p) {
    std::ifstream in(p, std::ios::binary);
    return {std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
}

std::string str(const std::vector<uint8_t>& b) { return {b.begin(), b.end()}; }

// The same synthetic inputs as make_writer_golden.py.
const char* kConfiguration =
    "{\"version\":\"1.10.7\",\"acfl\":0,\"devid\":\"0x92\",\"date\":\"1894660000\",\"hash\":\"key-1894660000\","
    "\"dev\": {\"setversion\":\"1.10.7\",\"fwversion\":\"9.99.0000\",\"fwname\":\"synthetic\",\"fwhash\":\"0000000\","
    "\"sn\":\"0xbc614e\",\"hwsn\":\"0x1\",\"devid\":\"0x92\",\"extwdev\":\"0x3\",\"hwversion\":\"1\"},"
    "\"cfg\": {\"1\":146,\"5\":0,\"6\":2,\"7\":400,\"8\":2000,\"9\":400,\"10\":2000,\"11\":400,\"12\":400,\"13\":0,"
    "\"14\":0,\"15\":1,\"16\":3,\"17\":1,\"18\":0,\"19\":0,\"21\":15,\"38\":1300},\"crc\": \"0x00000000\"}";
const char* kStatistics =
    "{\"version\":\"1.2.4\",\"date\":\"1894622400\",\"hash\":\"1894680000\",\"dev\": {\"sn\":\"0xbc614e\"},"
    "\"use\": {\"1\":6,\"2\":0,\"3\":6,\"4\":7,\"31\":1894680000},\"days\": [{\"day\": {\"5\":1894662605,\"6\":6,"
    "\"17\":0,\"18\":0}}],\"crc\": \"0x00000000\"}";
const char* kBundle =
    "{\"configuration\": \"<synthetic>\", \"statistics\": \"<synthetic>\", "
    "\"signature\": \"c3ludGhldGlj\", \"certificate\": \"synthetic\"}";

constexpr int64_t kRun1 = 1894662605LL * 1000;   // 2030-01-14 23:10:05, machine wall clock
constexpr int64_t kRun2 = 1894675200LL * 1000;   // 2030-01-15 02:40:00

PrismaBleSecond sec(int64_t run_start_ms, int i) {
    PrismaBleSecond s;
    s.machine_ms = run_start_ms + i * 1000LL + 250;   // a reading lands mid-second
    s.p = 400 + 10 * (i % 7);
    s.bf = 12 + i % 5;
    s.lfm = i % 9;
    s.ml = 1; s.ssr = 0; s.ssrt = 0; s.tbf = 1;
    return s;
}

PrismaBleNight syntheticNight() {
    PrismaBleNight n;
    n.serial = "12345678";
    n.configuration = kConfiguration;
    n.statistics = kStatistics;
    n.bundle = kBundle;
    n.bundle_matches_card = true;
    PrismaBleRun r1;
    r1.start_machine_ms = kRun1;
    r1.end_machine_ms = kRun1 + 300400;
    for (int i = 0; i < 300; ++i) r1.seconds.push_back(sec(kRun1, i));
    PrismaBleRun r2;   // the cloud's even seconds, with a 16 s hole
    r2.start_machine_ms = kRun2;
    for (int i = 0; i <= 238; i += 2) r2.seconds.push_back(sec(kRun2, i));
    for (int i = 254; i <= 312; i += 2) r2.seconds.push_back(sec(kRun2, i));
    n.runs = {r1, r2};
    return n;
}

std::unique_ptr<ParsedSession> parsePair(const PrismaTree& t, const std::string& dir,
                                         const std::string& nnn) {
    const auto& sig = t.files.at(dir + "signal_" + nnn + ".wmedf");
    const auto& ev = t.files.at(dir + "event_" + nnn + ".xml");
    std::map<std::string, std::pair<const uint8_t*, size_t>> bufs = {
        {"signal_" + nnn + ".wmedf", {sig.data(), sig.size()}},
        {"event_" + nnn + ".xml", {ev.data(), ev.size()}},
    };
    PrismaParser p;
    return p.parseSessionFromBuffers(bufs, "dev", "prisma");
}

// A STORE-only ZIP reader, independent of the writer: local headers in order.
std::map<std::string, std::vector<uint8_t>> unzipStore(const std::vector<uint8_t>& z,
                                                       std::string* why) {
    std::map<std::string, std::vector<uint8_t>> out;
    auto u16 = [&](size_t o) { return static_cast<uint32_t>(z[o] | (z[o + 1] << 8)); };
    auto u32 = [&](size_t o) { return u16(o) | (u16(o + 2) << 16); };
    size_t o = 0;
    while (o + 30 <= z.size() && u32(o) == 0x04034b50) {
        const uint32_t method = u16(o + 8), crc = u32(o + 14), csize = u32(o + 18),
                       usize = u32(o + 22), nlen = u16(o + 26), xlen = u16(o + 28);
        if (method != 0 || csize != usize) { *why = "not STORE"; return {}; }
        const std::string name(z.begin() + o + 30, z.begin() + o + 30 + nlen);
        const size_t d = o + 30 + nlen + xlen;
        std::vector<uint8_t> data(z.begin() + d, z.begin() + d + csize);
        if (PrismaCardWriter::crc32(data.data(), data.size()) != crc) { *why = "crc " + name; return {}; }
        out[name] = std::move(data);
        o = d + csize;
    }
    // The central directory must follow and count the same entries.
    size_t eocd = z.size() >= 22 ? z.size() - 22 : 0;
    if (u32(eocd) != 0x06054b50 || u16(eocd + 10) != out.size() || u32(eocd + 16) != o) {
        *why = "end of central directory";
        return {};
    }
    return out;
}

}  // namespace

// ── small pieces ────────────────────────────────────────────────────────────

TEST(PrismaWriter, Crc32IsZlibs) {
    const std::string s = "123456789";
    EXPECT_EQ(PrismaCardWriter::crc32(reinterpret_cast<const uint8_t*>(s.data()), s.size()),
              0xCBF43926u);
}

TEST(PrismaWriter, NamesAndClocks) {
    EXPECT_EQ(PrismaCardWriter::serialFolder("12345678"), "0012345678");
    EXPECT_EQ(PrismaCardWriter::serialFolder("0012345678"), "0012345678");
    EXPECT_EQ(PrismaCardWriter::shortSerial("0012345678"), "12345678");
    // Noon to noon: 23:10 on the 14th and 02:40 on the 15th are both the 14th.
    EXPECT_EQ(PrismaCardWriter::sleepDay(kRun1), "20300114");
    EXPECT_EQ(PrismaCardWriter::sleepDay(kRun2), "20300114");
    EXPECT_EQ(PrismaCardWriter::sleepDay(1894708800LL * 1000), "20300115");   // 12:00 on the 15th
    // base_datetime: machine UTC 2030-01-14 22:00:00, offset +3600, read when the
    // reader's UTC said 21:59:30: the machine's wall clock is 1 h 30 s ahead.
    const int64_t reader = (1894662605LL - 4205) * 1000 - 30000;   // 21:59:30 UTC
    auto shift = PrismaCardWriter::machineClockShiftMs("20300114220000,3600", reader);
    ASSERT_TRUE(shift);
    EXPECT_EQ(*shift, 3600 * 1000 + 30000);
    EXPECT_FALSE(PrismaCardWriter::machineClockShiftMs("2030011422,3600", reader));
    EXPECT_FALSE(PrismaCardWriter::machineClockShiftMs("20301314220000,0", reader));
}

TEST(PrismaWriter, ConfigurationCfg) {
    auto cfg = PrismaCardWriter::configurationCfg(kConfiguration);
    EXPECT_EQ(cfg.size(), 18u);
    EXPECT_EQ(cfg.at(1), 146);
    EXPECT_EQ(cfg.at(9), 400);
    EXPECT_EQ(cfg.at(38), 1300);
    EXPECT_TRUE(PrismaCardWriter::configurationCfg("{\"dev\": {}}").empty());
}

TEST(PrismaWriter, EventXmlShape) {
    const std::string x = PrismaCardWriter::eventXml(kRun1, 3004, kConfiguration, true);
    EXPECT_EQ(x.rfind("<?xml version=\"1.0\" encoding=\"utf-8\"?>\n<!-- started 1894619405 -->\n", 0), 0u);
    EXPECT_NE(x.find("<!-- written from Bluetooth: no flow, no timed events -->"), std::string::npos);
    EXPECT_NE(x.find("<DeviceEvent  DeviceEventID=\"0\" Time=\"0\" ParameterID=\"9\" NewValue=\"400\"/>"),
              std::string::npos);
    EXPECT_NE(x.find("<RespEvent RespEventID = \"1231\" EndTime = \"3004\""), std::string::npos);
    EXPECT_EQ(x.substr(x.size() - 7), "</desc>");   // no line end after it, as the machine
    EXPECT_EQ(x.find('\r'), std::string::npos);
    EXPECT_EQ(PrismaCardWriter::eventXml(kRun1, 10, kConfiguration, false).find("Bluetooth"),
              std::string::npos);
}

TEST(PrismaWriter, SmartMaxHeaderLayout) {
    // All twelve SMART max channels: 3328 B of header, 32 B a record (SDD-015 §3.2).
    std::vector<WmedfChannel> chans;
    for (const char* l : {"RespFlow", "LeakFlowBreath", "ObstructLevel", "Pressure", "CPAPPressure",
                          "PressureMeasured", "FlowFull", "rRMV", "SPRStatus", "IPAP", "EPAP",
                          "rMVFluctuation"}) {
        auto c = PrismaCardWriter::channelLayout(l);
        ASSERT_TRUE(c) << l;
        for (int r = 0; r < 155; ++r)
            for (int k = 0; k < c->samples_per_record; ++k) c->samples.push_back((r + k) % 100);
        chans.push_back(*c);
    }
    std::string why;
    auto f = PrismaCardWriter::wmedf(chans, kRun1, &why);
    ASSERT_FALSE(f.empty()) << why;
    EXPECT_EQ(f.size(), 3328u + 155u * 32u);   // 8288, as tapper 41's run of 155 s
    const std::string h(f.begin(), f.begin() + 256);
    EXPECT_EQ(h.substr(0, 8), "1       ");
    EXPECT_EQ(h.substr(88, 80), std::string("Recording start at      14.01.2030 23:10:05") + std::string(37, ' '));
    EXPECT_EQ(h.substr(168, 16), "14.01.3023.10.05");
    EXPECT_EQ(h.substr(184, 8), "3328    ");
    EXPECT_EQ(h.substr(192, 44), std::string(42, ' ') + "#s");
    EXPECT_EQ(h.substr(236, 20), "155     1       12  ");
    EXPECT_EQ(std::string(f.begin() + 256 + 12 * 224, f.begin() + 256 + 12 * 224 + 32),
              std::string(30, ' ') + "#2");   // RespFlow's width marker
    EXPECT_FALSE(PrismaCardWriter::channelLayout("MaskLevel"));   // never invented
    EXPECT_FALSE(PrismaCardWriter::channelLayout("BreathFrequency"));   // no SMART max label

    EDFFile edf;
    ASSERT_TRUE(edf.open(f.data(), f.size()));
    EXPECT_EQ(edf.num_signals, 12);
    EXPECT_EQ(edf.record_size_bytes, 32);
    EXPECT_EQ(edf.actual_records, 155);
    EXPECT_TRUE(edf.complete);
}

TEST(PrismaWriter, WmedfRefusesUnevenChannels) {
    auto a = *PrismaCardWriter::channelLayout("Pressure");
    auto b = *PrismaCardWriter::channelLayout("LeakFlowBreath");
    a.samples = {1, 2, 3, 4};
    b.samples = {1};
    std::string why;
    EXPECT_TRUE(PrismaCardWriter::wmedf({a, b}, kRun1, &why).empty());
    EXPECT_NE(why.find("disagree"), std::string::npos);
    a.samples = {1, 2, 3};
    EXPECT_TRUE(PrismaCardWriter::wmedf({a}, kRun1, &why).empty());
}

// ── the Bluetooth-only night ────────────────────────────────────────────────

TEST(PrismaWriter, BleNightEqualsGoldenByteForByte) {
    const std::string g = goldenDir();
    ASSERT_FALSE(g.empty()) << "golden files not found";
    const PrismaTree t = PrismaCardWriter::smartFromBle(syntheticNight());
    ASSERT_TRUE(t.ok()) << t.error;
    std::set<std::string> golden;
    for (const auto& e : fs::recursive_directory_iterator(g))
        if (e.is_regular_file()) golden.insert(fs::relative(e.path(), g).generic_string());
    std::set<std::string> ours;
    for (const auto& [k, v] : t.files) ours.insert(k);
    EXPECT_EQ(ours, golden);
    for (const auto& [rel, bytes] : t.files) {
        if (!golden.count(rel)) continue;
        EXPECT_TRUE(bytes == readFile(fs::path(g) / rel)) << rel;
    }
}

TEST(PrismaWriter, BleNightReadsBack) {
    const PrismaTree t = PrismaCardWriter::smartFromBle(syntheticNight());
    ASSERT_TRUE(t.ok()) << t.error;
    const std::string dir = "0012345678/20300114/9000/";

    auto s = parsePair(t, dir, "900");
    ASSERT_TRUE(s);
    EXPECT_EQ(s->duration_seconds.value_or(0), 300);
    EXPECT_EQ(s->breathing_summary.size(), 5u);
    // Minute 1 holds seconds 0..59: P cycles 4.0..4.6 hPa. Pressure only
    // (SDD-015 §11): no leak, no breathing rate in the file.
    double p = 0;
    for (int i = 0; i < 60; ++i) p += (400 + 10 * (i % 7)) / 100.0;
    EXPECT_NEAR(s->breathing_summary[0].avg_pressure, p / 60 * 1.0197, 1e-6);
    EXPECT_FALSE(s->breathing_summary[0].respiratory_rate);
    EXPECT_FALSE(s->breathing_summary[0].leak_rate);
    {
        const auto& f = t.files.at(dir + "signal_900.wmedf");
        EDFFile edf;
        ASSERT_TRUE(edf.open(f.data(), f.size()));
        ASSERT_EQ(edf.num_signals, 1);
        EXPECT_EQ(edf.signals[0].label, "Pressure");
    }
    // No respiratory event: only the run's two markers, both outside every index.
    ASSERT_EQ(s->events.size(), 2u);
    for (const auto& e : s->events) EXPECT_EQ(e.event_type, EventType::OTHER);
    EXPECT_NEAR(std::chrono::duration<double>(s->events[1].timestamp - s->events[0].timestamp).count(),
                299.4, 1e-6);   // 1231 ends at 300.4 s, lasts 1 s; 1230 clamps to 0

    auto s2 = parsePair(t, dir, "901");
    ASSERT_TRUE(s2);
    EXPECT_EQ(s2->duration_seconds.value_or(0), 239);   // 0..238, odd seconds held
    auto s3 = parsePair(t, dir, "902");
    ASSERT_TRUE(s3);
    EXPECT_EQ(s3->duration_seconds.value_or(0), 59);    // a new file after the 16 s hole
    EXPECT_FALSE(t.files.count(dir + "signal_903.wmedf"));
}

TEST(PrismaWriter, BleGapOfTenHoldsElevenSplits) {
    PrismaBleNight n = syntheticNight();
    n.runs.resize(1);
    n.runs[0].seconds.clear();
    for (int i : {0, 1, 2, 12, 13}) n.runs[0].seconds.push_back(sec(kRun1, i));     // 10 s step: held
    for (int i : {24, 25}) n.runs[0].seconds.push_back(sec(kRun1, i));               // 11 s step: split
    const auto t = PrismaCardWriter::smartFromBle(n);
    const std::string dir = "0012345678/20300114/9000/";
    ASSERT_TRUE(t.files.count(dir + "signal_901.wmedf"));
    EXPECT_FALSE(t.files.count(dir + "signal_902.wmedf"));
    EXPECT_EQ(parsePair(t, dir, "900")->duration_seconds.value_or(0), 14);
    EXPECT_EQ(parsePair(t, dir, "901")->duration_seconds.value_or(0), 2);
}

TEST(PrismaWriter, PscloudOnlyWhenTheBundleMatchesTheCard) {
    PrismaBleNight n = syntheticNight();
    n.bundle_matches_card = false;
    auto t = PrismaCardWriter::smartFromBle(n);
    ASSERT_TRUE(t.ok());
    EXPECT_FALSE(t.files.count("Upload_12345678.pscloud"));
    EXPECT_EQ(str(t.files.at("config.pscfg")), kConfiguration);   // verbatim
    EXPECT_EQ(str(t.files.at("statistic.psstat")), kStatistics);
    bool warned = false;
    for (const auto& w : t.warnings) warned |= w.find("W5") != std::string::npos;
    EXPECT_TRUE(warned);
}

TEST(PrismaWriter, BleNightRefusesWithoutSerialOrConfiguration) {
    PrismaBleNight n = syntheticNight();
    n.serial = "";
    EXPECT_FALSE(PrismaCardWriter::smartFromBle(n).ok());
    n = syntheticNight();
    n.configuration = "";
    EXPECT_FALSE(PrismaCardWriter::smartFromBle(n).ok());
    n = syntheticNight();
    n.runs.clear();   // a night with only the bundle: root files, no run
    auto t = PrismaCardWriter::smartFromBle(n);
    ASSERT_TRUE(t.ok());
    EXPECT_EQ(t.files.size(), 3u);
}

TEST(PrismaWriter, WrittenTreeOnDiskParses) {
    const auto t = PrismaCardWriter::smartFromBle(syntheticNight());
    const fs::path root = fs::temp_directory_path() / ("prisma_writer_" + std::to_string(::getpid()));
    std::string why;
    ASSERT_TRUE(PrismaCardWriter::write(t, root.string(), &why)) << why;
    for (const auto& [rel, bytes] : t.files) EXPECT_TRUE(readFile(root / rel) == bytes) << rel;
    // One run alone in a folder is what parseSession reads.
    const fs::path one = root / "one";
    fs::create_directories(one);
    fs::copy_file(root / "0012345678/20300114/9000/signal_900.wmedf", one / "signal_900.wmedf");
    fs::copy_file(root / "0012345678/20300114/9000/event_900.xml", one / "event_900.xml");
    PrismaParser p;
    auto s = p.parseSession(one.string(), "dev", "prisma");
    ASSERT_TRUE(s);
    EXPECT_EQ(s->duration_seconds.value_or(0), 300);
    fs::remove_all(root);
}

// ── the machine's own files ─────────────────────────────────────────────────

TEST(PrismaWriter, HeldFilesPassUnchangedAndOnlyMissingRootsAreAdded) {
    const auto ble = PrismaCardWriter::smartFromBle(syntheticNight());
    std::vector<PrismaHeldFile> held;
    const std::string dir = "0012345678/20300114/0002/";
    held.push_back({dir + "signal_008.wmedf", ble.files.at("0012345678/20300114/9000/signal_900.wmedf")});
    held.push_back({dir + "event_008.xml", {'<', 'x', '/', '>'}});
    held.push_back({dir + "trendCurves.tc", {'{', '}', 0, 1, 2}});
    held.push_back({"statistic.psstat", {'h', 'e', 'l', 'd'}});
    held.push_back({"/" + dir + "event_008.xml", {'d', 'u', 'p'}});
    PrismaBleNight n = syntheticNight();
    const auto t = PrismaCardWriter::fromHeld(held, &n);
    ASSERT_TRUE(t.ok());
    EXPECT_TRUE(t.files.at(dir + "signal_008.wmedf") == held[0].bytes);
    EXPECT_EQ(str(t.files.at(dir + "event_008.xml")), "<x/>");          // first copy kept
    EXPECT_TRUE(t.files.at(dir + "trendCurves.tc") == held[2].bytes);  // copied, never written
    EXPECT_EQ(str(t.files.at("statistic.psstat")), "held");            // the held copy wins
    EXPECT_EQ(str(t.files.at("config.pscfg")), kConfiguration);        // missing: from Bluetooth
    EXPECT_TRUE(t.files.count("Upload_12345678.pscloud"));
    EXPECT_EQ(t.files.size(), 6u);
}

TEST(PrismaWriter, LineContainersRoundTrip) {
    // A synthetic Line night: the parser's own fixture files under their names.
    const auto ble = PrismaCardWriter::smartFromBle(syntheticNight());
    const auto& sig = ble.files.at("0012345678/20300114/9000/signal_900.wmedf");
    const auto& ev = ble.files.at("0012345678/20300114/9000/event_900.xml");
    std::vector<PrismaHeldFile> held = {
        {"signal_000900.wmedf", sig},
        {"mnt/flash/data/therapy/events/20300114/event_000900.xml", ev},
        {"device.xml", {'<', 'D', '/', '>'}},
        {"README.txt", {'x'}},
    };
    auto t = PrismaCardWriter::lineContainers(held, "20300114");
    ASSERT_TRUE(t.ok()) << t.error;
    std::string why;
    auto pdat = unzipStore(t.files.at("therapy.pdat"), &why);
    ASSERT_FALSE(pdat.empty()) << why;
    EXPECT_TRUE(pdat.at("mnt/flash/data/therapy/signals/20300114/signal_000900.wmedf") == sig);
    EXPECT_TRUE(pdat.at("mnt/flash/data/therapy/events/20300114/event_000900.xml") == ev);
    EXPECT_TRUE(pdat.count("mnt/flash/conf/device.xml"));
    EXPECT_EQ(pdat.size(), 3u);   // README.txt has no place in it
    auto pcfg = unzipStore(t.files.at("config.pcfg"), &why);
    ASSERT_EQ(pcfg.size(), 1u) << why;
    EXPECT_TRUE(pcfg.count("mnt/flash/conf/device.xml"));
    int w = 0;
    for (const auto& s : t.warnings)
        w += (s.find("therapy_hash") != std::string::npos) + (s.find("config.pcfg built") != std::string::npos);
    EXPECT_EQ(w, 2);

    // A held config.pcfg and therapy_hash.txt are carried, never rebuilt.
    held.push_back({"therapy_hash.txt", {'h'}});
    t = PrismaCardWriter::lineContainers(held, "20300114", std::vector<uint8_t>{'P', 'K'});
    EXPECT_EQ(str(t.files.at("config.pcfg")), "PK");
    pdat = unzipStore(t.files.at("therapy.pdat"), &why);
    EXPECT_EQ(str(pdat.at("mnt/flash/data/therapy/therapy_hash.txt")), "h");

    // The night read back out of the container.
    const auto& s_in = pdat.at("mnt/flash/data/therapy/signals/20300114/signal_000900.wmedf");
    std::map<std::string, std::pair<const uint8_t*, size_t>> bufs = {
        {"signal_000900.wmedf", {s_in.data(), s_in.size()}}};
    PrismaParser p;
    auto s = p.parseSessionFromBuffers(bufs, "dev", "prisma");
    ASSERT_TRUE(s);
    EXPECT_EQ(s->duration_seconds.value_or(0), 300);

    EXPECT_FALSE(PrismaCardWriter::lineContainers({{"device.xml", {'x'}}}, "20300114").ok());
}

TEST(PrismaWriter, LinePaths) {
    EXPECT_EQ(PrismaCardWriter::linePath("x/statistics_year.bin", ""),
              "mnt/flash/data/statistics/statistics_year.bin");
    EXPECT_EQ(PrismaCardWriter::linePath("trendCurves.tc", "20300114"),
              "mnt/flash/data/therapy/trendcurves/20300114/trendCurves.tc");
    EXPECT_EQ(PrismaCardWriter::linePath("signal_000001.wmedf", ""), "");
    EXPECT_EQ(PrismaCardWriter::linePath("notes.txt", "20300114"), "");
}

TEST(PrismaWriter, ZipIsReadableAndStable) {
    std::map<std::string, std::vector<uint8_t>> files = {{"a/b.txt", {'h', 'i'}}, {"c", {}}};
    const auto z1 = PrismaCardWriter::zip(files, kRun1);
    EXPECT_TRUE(z1 == PrismaCardWriter::zip(files, kRun1));   // deterministic
    std::string why;
    auto back = unzipStore(z1, &why);
    ASSERT_EQ(back.size(), 2u) << why;
    EXPECT_EQ(str(back.at("a/b.txt")), "hi");
    EXPECT_TRUE(back.at("c").empty());
}

}  // namespace cpapdash::parser

#endif  // CPAPDASH_WITH_LOWENSTEIN
