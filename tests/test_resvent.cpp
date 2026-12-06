// Resvent iBreeze (SDD-016), on card files built here in code.
//
// They follow the layout docs/RESVENT_FORMAT.md describes, with invented
// dates, values and serial. No byte of a real card is in this file.

#include <gtest/gtest.h>

#include "cpapdash/parser/ISessionParser.h"
#include "cpapdash/parser/ResventParser.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <functional>
#include <map>
#include <string>
#include <vector>

using namespace cpapdash::parser;
namespace fs = std::filesystem;

namespace {

// ── A writer, independent of the parser ─────────────────────────────────────

// The check, bit by bit as the format document states it, so the tests do not
// verify the library's CRC against itself.
uint32_t checkOf(const std::string& body) {
    const size_t total = ((body.size() + 4 + 255) / 256) * 256;
    uint32_t c = 0xFFFFFFFFu;
    for (size_t at = 0; at < total; at += 4) {
        uint32_t word = 0;
        for (size_t k = 0; k < 4; ++k)
            if (at + k < body.size())
                word |= static_cast<uint32_t>(static_cast<uint8_t>(body[at + k])) << (8 * k);
        c ^= word;
        for (int bit = 0; bit < 32; ++bit) c = (c & 0x80000000u) ? (c << 1) ^ 0x04C11DB7u : c << 1;
    }
    return c;
}

void put16(std::string& s, int v) {
    s.push_back(static_cast<char>(v & 0xFF));
    s.push_back(static_cast<char>((v >> 8) & 0xFF));
}
void putFloat(std::string& s, float f) {
    uint32_t raw;
    std::memcpy(&raw, &f, sizeof raw);
    put16(s, static_cast<int>(raw & 0xFFFF));
    put16(s, static_cast<int>(raw >> 16));
}
void putText(std::string& s, const std::string& text, size_t width) {
    std::string t = text.substr(0, width);
    t.resize(width, '\0');
    s += t;
}

std::string sealed(const std::string& body) {
    std::string out;
    const uint32_t c = checkOf(body);
    put16(out, static_cast<int>(c & 0xFFFF));
    put16(out, static_cast<int>(c >> 16));
    return out + body;
}

struct Clock {
    int y, mo, d, h, mi, s;
};

struct ChannelSpec {
    std::string name, unit;
    float pmin, pmax;
    int dmin, dmax;
    int per_record;
    std::function<int(size_t)> digital;   // the sample's digital value, by index in the file
};

std::string signalFile(Clock start, int seconds_per_record, int records,
                       const std::vector<ChannelSpec>& channels) {
    std::string b;
    put16(b, 0);
    for (int v : {start.y - 2000, start.mo, start.d, start.h, start.mi, start.s})
        b.push_back(static_cast<char>(v));
    put16(b, static_cast<int>(0x20 + 32 * channels.size()));
    put16(b, records);
    put16(b, seconds_per_record);
    put16(b, static_cast<int>(channels.size()));
    b.resize(0x20, '\0');
    for (const auto& c : channels) {
        putText(b, c.name, 9);
        putText(b, c.unit, 9);
        putFloat(b, c.pmin);
        putFloat(b, c.pmax);
        put16(b, c.dmin);
        put16(b, c.dmax);
        put16(b, c.per_record);
    }
    for (int r = 0; r < records; ++r)
        for (const auto& c : channels)
            for (int k = 0; k < c.per_record; ++k)
                put16(b, c.digital(static_cast<size_t>(r) * c.per_record + k));
    return sealed(b);
}

std::string keyValueFile(const std::vector<std::pair<std::string, std::string>>& items) {
    std::string b;
    for (const auto& [k, v] : items) {
        std::string line = k + "=" + v;
        line.resize(std::max<size_t>(line.size(), 23), ' ');
        b += line + "\n";
    }
    return sealed(b);
}

std::string eventFile(const std::vector<ResventEvent>& events) {
    std::string b;
    for (const auto& e : events)
        b += "ID=" + std::to_string(e.id) + ",DT=" + std::to_string(e.start) +
             ",DR=" + std::to_string(e.duration_s) + ",GD=" + std::to_string(e.gd) + ",\n";
    return sealed(b);
}

const uint8_t* bytes(const std::string& s) { return reinterpret_cast<const uint8_t*>(s.data()); }

// ── An invented session ─────────────────────────────────────────────────────

const Clock kStart{2031, 1, 15, 22, 0, 0};
// kStart as the machine stamps it: its local clock read as if it were UTC+8.
// 2031-01-15 22:00:00 as a count of seconds, less eight hours.
constexpr long long kStartStamp = 1926280800LL - 8 * 3600;
constexpr int kMinutes = 6;

// 15 breaths a minute of 30 L/min, flat (a held breath) from 1:00 to 1:20.
int flowDigital(size_t i) {
    const double t = static_cast<double>(i) / 25.0;
    if (t >= 60.0 && t < 80.0) return 0;
    return static_cast<int>(std::lround(3000.0 * std::sin(2.0 * 3.14159265358979 * t / 4.0)));
}

std::string waveform(Clock start = kStart, int records = kMinutes * 6, size_t skip = 0) {
    return signalFile(start, 10, records,
                      {{"Pressure", "cmH2O", 0, 100, 0, 10000, 250, [](size_t) { return 600; }},
                       {"Flow", "L/min", -200, 200, -20000, 20000, 250,
                        [skip](size_t i) { return flowDigital(i + skip); }}});
}

std::string trends(int spo2 = 0, int pr = 0) {
    const auto constant = [](int v) { return [v](size_t) { return v; }; };
    return signalFile(kStart, 30, kMinutes * 2,
                      {{"Press", "cmH2O", 0, 40, 0, 4000, 15, constant(600)},
                       {"IPAP", "cmH2O", 0, 40, 0, 4000, 15, constant(700)},
                       {"EPAP", "cmH2O", 0, 40, 0, 4000, 15, constant(500)},
                       // 2.0 L/min, with one 9.0 in the second minute
                       {"Leak", "L/min", 0, 120, 0, 1200, 15,
                        [](size_t i) { return i == 40 ? 90 : 20; }},
                       {"Vt", "ml", 0, 3000, 0, 3000, 15, constant(500)},
                       {"MV", "L/min", 0, 40, 0, 4000, 15, constant(750)},
                       {"RR", "Bpm", 0, 60, 0, 600, 15, constant(150)},
                       {"Ti", "s", 0, 4, 0, 4000, 15, constant(1500)},
                       {"I:E", "", 0, 3, 0, 3000, 15, constant(600)},
                       {"SpO2", "", 0, 100, 0, 1000, 15, constant(spo2)},
                       {"PR", "", 0, 200, 0, 1000, 15, constant(pr)}});
}

std::string sessionStat(int vent_mode = 3, int used = kMinutes * 60 + 4) {
    return keyValueFile({{"VentId", "1"},
                         {"secStart", std::to_string(kStartStamp)},
                         {"secUsed", std::to_string(used)},
                         {"secHumid", "0"},
                         {"cntAHI", "1"},
                         {"cntOAI", "1"},
                         {"cntCAI", "0"},
                         {"cntAI", "1"},
                         {"cntHI", "2"},
                         {"cntRERA", "3"},
                         {"VentMode", std::to_string(vent_mode)},
                         {"cntBreath", "85"}});
}

ResventSessionFiles sessionFiles() {
    ResventSessionFiles f;
    f.number = 1;
    f.waveforms = {waveform()};
    f.trends = {trends()};
    f.stat = sessionStat();
    f.events = eventFile({{resvent_event::kObstructiveApnea, kStartStamp + 60, 20, 0}});
    f.alarms = sealed("");
    return f;
}

ResventConfigFiles configFiles(int vent_mode) {
    ResventConfigFiles c;
    c.tctrl = keyValueFile({{"VentMode", std::to_string(vent_mode)}, {"FastParam", "0"}});
    c.comfort = keyValueFile({{"Humidity", "4"}, {"RampTime", "10"}, {"RampPress", "400"},
                              {"iPR", "3"}, {"HeatTube", "2"}});
    c.cpap = keyValueFile({{"Press", "800"}, {"PMax", "1500"}, {"PMin", "500"}});
    c.apap = keyValueFile({{"Press", "600"}, {"PMax", "1200"}, {"PMin", "400"}});
    c.syscfg = keyValueFile({{"models", "iBreeze 20A"}, {"sn", "ZZ-00000000"}, {"hw", "V00.00.00"}});
    return c;
}

WallClock clockOf(std::chrono::system_clock::time_point t) { return wallClockOf(t); }

void write(const fs::path& path, const std::string& data) {
    fs::create_directories(path.parent_path());
    std::ofstream(path, std::ios::binary).write(data.data(), static_cast<std::streamsize>(data.size()));
}

class ResventCard : public ::testing::Test {
protected:
    void SetUp() override {
        root_ = fs::temp_directory_path() /
                ("resvent_" + std::to_string(reinterpret_cast<uintptr_t>(this)));
        fs::remove_all(root_);
        day_ = root_ / "THERAPY" / "RECORD" / "203101" / "15";
        const ResventSessionFiles one = sessionFiles();
        write(day_ / "W01_01", one.waveforms[0]);
        write(day_ / "P01_01", one.trends[0]);
        write(day_ / "STAT01", one.stat);
        write(day_ / "EV01", one.events);
        write(day_ / "ALM01", one.alarms);
        // A second session an hour later, two minutes, no events.
        write(day_ / "W02_01", waveform({2031, 1, 15, 23, 0, 0}, 12));
        write(day_ / "EV02", sealed(""));
        write(day_ / "STAT", keyValueFile({{"Clearup", "255"}, {"secUsed", "484"}}));
        const ResventConfigFiles c = configFiles(resvent_mode::kApap);
        write(root_ / "THERAPY" / "CONFIG" / "TCTRL", c.tctrl);
        write(root_ / "THERAPY" / "CONFIG" / "COMFORT", c.comfort);
        write(root_ / "THERAPY" / "CONFIG" / "N_CPAP", c.cpap);
        write(root_ / "THERAPY" / "CONFIG" / "N_APAP", c.apap);
        write(root_ / "THERAPY" / "CONFIG" / "SYSCFG", c.syscfg);
    }
    void TearDown() override { fs::remove_all(root_); }
    fs::path root_, day_;
};

}  // namespace

// ── The check ───────────────────────────────────────────────────────────────

TEST(ResventCheck, KnownValues) {
    // From an implementation written apart from this library and this test.
    EXPECT_EQ(resventCheck(nullptr, 0), 0xE55E964Fu);
    const std::string text = "VentMode=3\n";
    EXPECT_EQ(resventCheck(bytes(text), text.size()), 0xA7051A3Au);
    std::string ramp;
    for (int r = 0; r < 2; ++r)
        for (int i = 0; i < 256; ++i) ramp.push_back(static_cast<char>(i));
    ramp += "xyz";
    EXPECT_EQ(resventCheck(bytes(ramp), ramp.size()), 0x2DC39306u);
    // Either side of a 256-byte boundary: the padded length counts the check's four.
    const std::string a252(252, 'A'), a253(253, 'A');
    EXPECT_EQ(resventCheck(bytes(a252), a252.size()), 0x55F611ABu);
    EXPECT_EQ(resventCheck(bytes(a253), a253.size()), 0xF35E6379u);
    EXPECT_EQ(checkOf(a253), 0xF35E6379u);   // the test's own writer agrees
}

TEST(ResventCheck, AFileVerifiesUntilAByteChanges) {
    std::string f = sessionStat();
    EXPECT_TRUE(resventVerify(bytes(f), f.size()));
    f[20] ^= 1;
    EXPECT_FALSE(resventVerify(bytes(f), f.size()));
    // The placeholder the machine writes before the check.
    std::string g = sessionStat();
    g.replace(0, 4, "\xff\xff\xff\xff", 4);
    EXPECT_FALSE(resventVerify(bytes(g), g.size()));
    EXPECT_FALSE(resventVerify(bytes(g), 3));
    EXPECT_FALSE(resventVerify(nullptr, 0));
    const std::string empty = sealed("");
    EXPECT_EQ(empty, std::string("\x4f\x96\x5e\xe5", 4));
    EXPECT_TRUE(resventVerify(bytes(empty), empty.size()));
}

// ── Signals ─────────────────────────────────────────────────────────────────

TEST(ResventSignals, AWaveformFileReadsItsHeaderChannelsAndSamples) {
    const std::string f = waveform();
    std::string why;
    const auto w = parseResventSignals(bytes(f), f.size(), &why);
    ASSERT_TRUE(w) << why;
    EXPECT_EQ(w->start.year, 2031);
    EXPECT_EQ(w->start.month, 1);
    EXPECT_EQ(w->start.day, 15);
    EXPECT_EQ(w->start.hour, 22);
    EXPECT_EQ(w->records, 36);
    EXPECT_EQ(w->seconds_per_record, 10);
    EXPECT_EQ(w->durationSeconds(), 360);
    ASSERT_EQ(w->channels.size(), 2u);
    const ResventChannel* pressure = w->channel("Pressure");
    const ResventChannel* flow = w->channel("Flow");
    ASSERT_TRUE(pressure && flow);
    EXPECT_EQ(pressure->unit, "cmH2O");
    EXPECT_EQ(flow->unit, "L/min");
    EXPECT_DOUBLE_EQ(flow->rate_hz, 25.0);
    ASSERT_EQ(flow->values.size(), 9000u);
    EXPECT_NEAR(pressure->values[1234], 6.0, 1e-6);
    EXPECT_NEAR(flow->values[25], 30.0, 0.01);     // a quarter of a 4 s breath
    EXPECT_NEAR(flow->values[75], -30.0, 0.01);
    EXPECT_NEAR(flow->values[1600], 0.0, 1e-9);    // inside the held breath
    EXPECT_EQ(w->channel("Nope"), nullptr);
}

TEST(ResventSignals, ATrendFileHasElevenChannelsEveryTwoSeconds) {
    const std::string f = trends();
    const auto p = parseResventSignals(bytes(f), f.size());
    ASSERT_TRUE(p);
    EXPECT_EQ(p->seconds_per_record, 30);
    ASSERT_EQ(p->channels.size(), 11u);
    const char* names[] = {"Press", "IPAP", "EPAP", "Leak", "Vt", "MV", "RR", "Ti", "I:E", "SpO2", "PR"};
    for (size_t i = 0; i < 11; ++i) {
        EXPECT_EQ(p->channels[i].name, names[i]);
        EXPECT_DOUBLE_EQ(p->channels[i].rate_hz, 0.5);
        EXPECT_EQ(p->channels[i].values.size(), 180u);
    }
    EXPECT_NEAR(p->channel("Leak")->values[0], 2.0, 1e-6);
    EXPECT_NEAR(p->channel("Leak")->values[40], 9.0, 1e-6);
    EXPECT_NEAR(p->channel("Ti")->values[0], 1.5, 1e-6);
    EXPECT_EQ(p->channel("I:E")->unit, "");
}

TEST(ResventSignals, AFileThatIsNotItsLayoutIsRefusedWithAReason) {
    std::string why;
    std::string f = waveform();
    f[300] ^= 1;
    EXPECT_FALSE(parseResventSignals(bytes(f), f.size(), &why));
    EXPECT_EQ(why, "check failed");

    const std::string empty = sealed("");
    EXPECT_FALSE(parseResventSignals(bytes(empty), empty.size(), &why));
    EXPECT_EQ(why, "shorter than its header");

    // Sealed again after losing its last record: the check passes, the count does not.
    const std::string whole = waveform();
    const std::string cut = sealed(whole.substr(4, whole.size() - 4 - 1000));
    EXPECT_FALSE(parseResventSignals(bytes(cut), cut.size(), &why));
    EXPECT_EQ(why, "data is not its declared records");

    const std::string text = sessionStat();
    EXPECT_FALSE(parseResventSignals(bytes(text), text.size(), &why));
}

// ── Text files ──────────────────────────────────────────────────────────────

TEST(ResventKeyValues, ReadsKeysInOrderWithTheirPaddingGone) {
    const std::string f = sessionStat();
    const auto s = parseResventKeyValues(bytes(f), f.size());
    ASSERT_TRUE(s);
    EXPECT_EQ(s->items.front().first, "VentId");
    EXPECT_EQ(s->integer("secStart"), kStartStamp);
    EXPECT_EQ(s->integer("secUsed"), 364);
    EXPECT_EQ(s->text("VentMode"), "3");
    EXPECT_TRUE(s->has("cntBreath"));
    EXPECT_FALSE(s->has("Clearup"));
    EXPECT_EQ(s->integer("missing", -1), -1);
    EXPECT_EQ(s->text("missing", "x"), "x");
    const std::string n = keyValueFile({{"medPress", "3.000"}, {"word", "abc"}});
    const auto v = parseResventKeyValues(bytes(n), n.size());
    EXPECT_DOUBLE_EQ(v->number("medPress"), 3.0);
    EXPECT_DOUBLE_EQ(v->number("word", 7.5), 7.5);
    std::string bad = f, why;
    bad[9] ^= 1;
    EXPECT_FALSE(parseResventKeyValues(bytes(bad), bad.size(), &why));
    EXPECT_EQ(why, "check failed");
}

TEST(ResventEvents, OneLineIsOneEvent) {
    const std::string f = eventFile({{17, kStartStamp + 60, 20, 0}, {20, kStartStamp + 200, 3, 1}});
    std::string why;
    const auto ev = parseResventEvents(bytes(f), f.size(), &why);
    ASSERT_TRUE(ev) << why;
    ASSERT_EQ(ev->size(), 2u);
    EXPECT_EQ((*ev)[0].id, 17);
    EXPECT_EQ((*ev)[0].start, kStartStamp + 60);
    EXPECT_EQ((*ev)[0].duration_s, 20);
    EXPECT_EQ((*ev)[1].id, 20);
    EXPECT_EQ((*ev)[1].gd, 1);

    const std::string none = sealed("");
    ASSERT_TRUE(parseResventEvents(bytes(none), none.size()));
    EXPECT_TRUE(parseResventEvents(bytes(none), none.size())->empty());

    const std::string torn = sealed("ID=17,DR=5,GD=0,\n");
    EXPECT_FALSE(parseResventEvents(bytes(torn), torn.size(), &why));
    EXPECT_EQ(why, "an event line without ID or DT");
}

TEST(ResventClock, AMachineStampIsItsLocalClockEightHoursOn) {
    const WallClock w = clockOf(resventStampLabel(kStartStamp));
    EXPECT_EQ(w.year, 2031);
    EXPECT_EQ(w.month, 1);
    EXPECT_EQ(w.day, 15);
    EXPECT_EQ(w.hour, 22);
    EXPECT_EQ(w.minute, 0);
    EXPECT_EQ(w.second, 0);
    // Across midnight and a month end.
    const WallClock next = clockOf(resventStampLabel(kStartStamp + 17 * 86400 + 3 * 3600 + 61));
    EXPECT_EQ(next.month, 2);
    EXPECT_EQ(next.day, 2);
    EXPECT_EQ(next.hour, 1);
    EXPECT_EQ(next.minute, 1);
    EXPECT_EQ(next.second, 1);
}

// ── One session ─────────────────────────────────────────────────────────────

TEST(ResventSession, ReadsAsOneSessionOnTheMachinesClock) {
    std::vector<std::string> problems;
    const auto s = ResventParser::sessionFromFiles(sessionFiles(), configFiles(resvent_mode::kApap),
                                                   "dev", "My iBreeze", &problems);
    ASSERT_TRUE(s);
    EXPECT_TRUE(problems.empty());
    EXPECT_EQ(s->manufacturer, DeviceManufacturer::RESVENT);
    EXPECT_EQ(s->device_id, "dev");
    EXPECT_EQ(s->device_name, "My iBreeze");
    EXPECT_EQ(s->product_name, "iBreeze 20A");
    EXPECT_EQ(s->serial_number, "ZZ-00000000");
    ASSERT_TRUE(s->session_start);
    const WallClock at = clockOf(*s->session_start);
    EXPECT_EQ(at.hour, 22);
    EXPECT_EQ(at.day, 15);
    // The machine's own count of seconds used, not the waveform's rounded one.
    EXPECT_EQ(s->duration_seconds, 364);
    EXPECT_EQ(*s->session_end - *s->session_start, std::chrono::seconds(364));
    EXPECT_EQ(s->data_records, 36);
    EXPECT_TRUE(s->file_complete);
    EXPECT_EQ(s->status, ParsedSession::Status::COMPLETED);
    EXPECT_EQ(s->parse_warnings, 0);
}

TEST(ResventSession, AMinuteRowCarriesTheWaveformAndTheMachinesTrends) {
    const auto s = ResventParser::sessionFromFiles(sessionFiles(), {}, "d", "n");
    ASSERT_TRUE(s);
    ASSERT_EQ(s->breathing_summary.size(), static_cast<size_t>(kMinutes));
    EXPECT_TRUE(s->has_summary);
    const BreathingSummary& first = s->breathing_summary[0];
    EXPECT_EQ(first.timestamp, *s->session_start);
    EXPECT_EQ(s->breathing_summary[3].timestamp - first.timestamp, std::chrono::minutes(3));
    EXPECT_NEAR(first.max_flow_rate, 30.0, 0.05);
    EXPECT_NEAR(first.min_flow_rate, -30.0, 0.05);
    EXPECT_TRUE(first.pressure_measured);
    EXPECT_NEAR(first.avg_pressure, 6.0, 1e-6);
    // The machine's figures, as its trend file gives them.
    ASSERT_TRUE(first.therapy_pressure && first.leak_rate && first.respiratory_rate);
    EXPECT_NEAR(*first.therapy_pressure, 6.0, 1e-6);
    EXPECT_NEAR(*first.respiratory_rate, 15.0, 1e-6);
    EXPECT_NEAR(*first.tidal_volume, 500.0, 1e-6);
    EXPECT_NEAR(*first.minute_ventilation, 7.5, 1e-6);
    EXPECT_NEAR(*first.inspiratory_time, 1.5, 1e-6);
    EXPECT_NEAR(*first.ie_ratio, 0.6, 1e-6);
    EXPECT_NEAR(*first.expiratory_time, 2.5, 1e-6);
    EXPECT_NEAR(*first.leak_rate, 2.0, 1e-6);
    // The second minute holds the one 9.0 L/min sample (index 40, at 80 s).
    const BreathingSummary& second = s->breathing_summary[1];
    EXPECT_NEAR(*second.leak_max, 9.0, 1e-6);
    EXPECT_NEAR(*second.leak_min, 2.0, 1e-6);
    EXPECT_NEAR(*second.leak_rate, (29 * 2.0 + 9.0) / 30.0, 1e-6);
    // Every sample is kept at the machine's own rate for the night's percentiles.
    EXPECT_EQ(s->native_samples.leak.size(), 180u);
    EXPECT_EQ(s->native_samples.therapy.size(), 180u);
    EXPECT_FALSE(s->breaths.empty());
    EXPECT_TRUE(s->vitals.empty());   // no oximeter: SpO2 and pulse read zero
}

TEST(ResventSession, EventsAreTheMachinesAndAnUnknownIdGoesToOther) {
    ResventSessionFiles f = sessionFiles();
    f.events = eventFile({{20, kStartStamp + 200, 3, 0},
                          {resvent_event::kObstructiveApnea, kStartStamp + 60, 20, 0}});
    const auto s = ResventParser::sessionFromFiles(f, {}, "d", "n");
    ASSERT_TRUE(s);
    ASSERT_EQ(s->events.size(), 2u);   // in time order, whatever the file's
    EXPECT_EQ(s->events[0].event_type, EventType::OBSTRUCTIVE);
    EXPECT_EQ(s->events[0].timestamp - *s->session_start, std::chrono::seconds(60));
    EXPECT_DOUBLE_EQ(s->events[0].duration_seconds, 20.0);
    EXPECT_EQ(s->events[0].source, EventSource::Machine);
    EXPECT_FALSE(s->events[0].details);
    EXPECT_EQ(s->events[1].event_type, EventType::OTHER);
    ASSERT_TRUE(s->events[1].details);
    EXPECT_EQ(*s->events[1].details, "resvent id 20");
    EXPECT_EQ(s->parse_warnings, 1);
    EXPECT_TRUE(s->has_events);

    ASSERT_TRUE(s->metrics);
    EXPECT_EQ(s->metrics->obstructive_apneas, 1);
    EXPECT_EQ(s->metrics->other_events, 1);
    EXPECT_EQ(s->metrics->index_kind, SessionMetrics::IndexKind::AHI);
    // One apnea in 364 s; the unknown id is in no index.
    EXPECT_NEAR(s->metrics->ahi, 3600.0 / 364.0, 0.01);

    // The machine's own counts ride beside ours, never instead of them.
    ASSERT_TRUE(s->machine_reported);
    EXPECT_EQ(s->machine_reported->obstructive_apneas, 1);
    EXPECT_EQ(s->machine_reported->hypopneas, 2);
    EXPECT_EQ(s->machine_reported->reras, 3);
}

TEST(ResventSession, AnOximeterShowsUpAsVitals) {
    ResventSessionFiles f = sessionFiles();
    f.trends = {trends(950, 300)};   // 95.0 %, 60 bpm
    const auto s = ResventParser::sessionFromFiles(f, {}, "d", "n");
    ASSERT_TRUE(s);
    ASSERT_EQ(s->vitals.size(), 180u);
    EXPECT_NEAR(*s->vitals[0].spo2, 95.0, 1e-6);
    EXPECT_EQ(*s->vitals[0].heart_rate, 60);
    EXPECT_EQ(s->vitals[1].timestamp - s->vitals[0].timestamp, std::chrono::seconds(2));
}

TEST(ResventSession, PartsOfOneSessionAreJoinedInOrder) {
    ResventSessionFiles f = sessionFiles();
    f.waveforms = {waveform(kStart, 18), waveform({2031, 1, 15, 22, 3, 0}, 18, 4500)};
    const auto s = ResventParser::sessionFromFiles(f, {}, "d", "n");
    ASSERT_TRUE(s);
    EXPECT_EQ(s->data_records, 36);
    EXPECT_EQ(s->breathing_summary.size(), static_cast<size_t>(kMinutes));
    EXPECT_NEAR(s->breathing_summary[5].max_flow_rate, 30.0, 0.05);
}

TEST(ResventSession, AFileThatFailsIsLeftOutAndNamed) {
    // The waveform: no session.
    ResventSessionFiles f = sessionFiles();
    f.waveforms[0][100] ^= 1;
    std::vector<std::string> problems;
    EXPECT_FALSE(ResventParser::sessionFromFiles(f, {}, "d", "n", &problems));
    ASSERT_EQ(problems.size(), 1u);
    EXPECT_EQ(problems[0], "W01_01: check failed");

    // Anything else: the session without it.
    f = sessionFiles();
    f.trends[0][100] ^= 1;
    f.events[6] ^= 1;
    f.stat[6] ^= 1;
    f.alarms = sealed("something");
    problems.clear();
    const auto s = ResventParser::sessionFromFiles(f, {}, "d", "n", &problems);
    ASSERT_TRUE(s);
    EXPECT_EQ(problems, (std::vector<std::string>{"STAT01: check failed", "P01_01: check failed",
                                                  "EV01: check failed",
                                                  "ALM01: alarms present, not read"}));
    EXPECT_TRUE(s->events.empty());
    EXPECT_FALSE(s->breathing_summary[0].therapy_pressure);
    EXPECT_FALSE(s->machine_reported);
    EXPECT_EQ(s->duration_seconds, 360);   // the waveform's, with no summary to say
    EXPECT_EQ(s->parse_warnings, 1);
    // A problem list is optional.
    EXPECT_TRUE(ResventParser::sessionFromFiles(f, {}, "d", "n"));
}

// ── Settings ────────────────────────────────────────────────────────────────

TEST(ResventSettings, EachModeReadsItsOwnPressures) {
    const auto apap = ResventParser::settingsFrom(configFiles(resvent_mode::kApap));
    ASSERT_TRUE(apap);
    EXPECT_EQ(apap->therapy_mode, 1);
    EXPECT_DOUBLE_EQ(*apap->min_pressure, 4.0);
    EXPECT_DOUBLE_EQ(*apap->max_pressure, 12.0);
    EXPECT_FALSE(apap->set_pressure);
    EXPECT_EQ(apap->ramp_time, 10);
    EXPECT_DOUBLE_EQ(*apap->ramp_pressure, 4.0);
    EXPECT_EQ(apap->humidifier_level, 4);
    EXPECT_EQ(apap->tube_temp, 2);
    EXPECT_EQ(apap->flex_level, 3);

    const auto cpap = ResventParser::settingsFrom(configFiles(resvent_mode::kCpap));
    EXPECT_EQ(cpap->therapy_mode, 0);
    EXPECT_DOUBLE_EQ(*cpap->set_pressure, 8.0);
    EXPECT_FALSE(cpap->min_pressure);
}

TEST(ResventSettings, TheSessionsOwnModeWinsAndAnUnknownOneIsLeftUnsaid) {
    // The card says APAP now; the session was recorded in CPAP.
    ResventSessionFiles f = sessionFiles();
    f.stat = sessionStat(resvent_mode::kCpap);
    const auto s = ResventParser::sessionFromFiles(f, configFiles(resvent_mode::kApap), "d", "n");
    ASSERT_TRUE(s && s->settings);
    EXPECT_EQ(s->settings->therapy_mode, 0);
    EXPECT_DOUBLE_EQ(*s->settings->set_pressure, 8.0);

    const auto unknown = ResventParser::settingsFrom(configFiles(7));
    ASSERT_TRUE(unknown);
    EXPECT_FALSE(unknown->therapy_mode);
    EXPECT_FALSE(unknown->set_pressure);
    EXPECT_EQ(unknown->ramp_time, 10);

    EXPECT_FALSE(ResventParser::settingsFrom({}));
    // No card settings at all: the session still says its mode.
    const auto bare = ResventParser::sessionFromFiles(sessionFiles(), {}, "d", "n");
    ASSERT_TRUE(bare->settings);
    EXPECT_EQ(bare->settings->therapy_mode, 1);
}

// ── A card on disk ──────────────────────────────────────────────────────────

TEST_F(ResventCard, TheDayFolderIsTheNightAndReturnsItsSessions) {
    EXPECT_EQ(ResventParser::listDays(root_.string()), std::vector<std::string>{day_.string()});
    EXPECT_TRUE(ResventParser::listDays((root_ / "nowhere").string()).empty());

    std::vector<std::string> problems;
    const auto day = ResventParser::parseDay(day_.string(), "dev", "name", &problems);
    EXPECT_TRUE(problems.empty());
    ASSERT_EQ(day.size(), 2u);
    EXPECT_EQ(clockOf(*day[0]->session_start).hour, 22);
    EXPECT_EQ(clockOf(*day[1]->session_start).hour, 23);
    EXPECT_EQ(day[0]->events.size(), 1u);
    EXPECT_TRUE(day[1]->events.empty());
    EXPECT_EQ(day[1]->duration_seconds, 120);
    // The card's settings and identity reach every session.
    EXPECT_EQ(day[0]->serial_number, "ZZ-00000000");
    ASSERT_TRUE(day[0]->settings);
    EXPECT_DOUBLE_EQ(*day[0]->settings->max_pressure, 12.0);
    ASSERT_TRUE(day[1]->settings);   // no STAT02: the card's own mode
    EXPECT_EQ(day[1]->settings->therapy_mode, 1);
}

TEST_F(ResventCard, ASessionWithoutItsWaveformAndAMissingFolderAreProblems) {
    write(day_ / "STAT03", sessionStat());
    std::vector<std::string> problems;
    EXPECT_EQ(ResventParser::parseDay(day_.string(), "d", "n", &problems).size(), 2u);
    EXPECT_EQ(problems, std::vector<std::string>{"session 3: no waveform file"});

    problems.clear();
    EXPECT_TRUE(ResventParser::parseDay((root_ / "THERAPY/RECORD/209901/01").string(), "d", "n",
                                        &problems).empty());
    EXPECT_EQ(problems, std::vector<std::string>{"folder could not be read"});
}

TEST_F(ResventCard, TheSessionInterfacePicksBySessionStart) {
    ResventParser parser;
    EXPECT_EQ(parser.manufacturer(), DeviceManufacturer::RESVENT);
    const auto first = parser.parseSession(day_.string(), "d", "n");
    ASSERT_TRUE(first);
    EXPECT_EQ(clockOf(*first->session_start).hour, 22);
    const auto later = parser.parseSession(day_.string(), "d", "n",
                                           wallClockLabel({2031, 1, 15, 23, 0, 0}));
    ASSERT_TRUE(later);
    EXPECT_EQ(clockOf(*later->session_start).hour, 23);
    // A start that matches none: the folder's first.
    const auto other = parser.parseSession(day_.string(), "d", "n",
                                           wallClockLabel({2031, 1, 15, 3, 0, 0}));
    EXPECT_EQ(clockOf(*other->session_start).hour, 22);
    EXPECT_FALSE(parser.parseSession((root_ / "nowhere").string(), "d", "n"));
}

TEST_F(ResventCard, IsDetectedFromItsRootItsTherapyFolderOrADayFolder) {
    EXPECT_EQ(detectManufacturer(root_.string()), DeviceManufacturer::RESVENT);
    EXPECT_EQ(detectManufacturer((root_ / "THERAPY").string()), DeviceManufacturer::RESVENT);
    EXPECT_EQ(detectManufacturer(day_.string()), DeviceManufacturer::RESVENT);
    EXPECT_NE(detectManufacturer((root_ / "THERAPY" / "CONFIG").string()),
              DeviceManufacturer::RESVENT);
    const auto parser = createParser(root_.string());
    ASSERT_TRUE(parser);
    EXPECT_EQ(parser->manufacturer(), DeviceManufacturer::RESVENT);
    EXPECT_TRUE(createParser(DeviceManufacturer::RESVENT));
}

// ── Buffers and names ───────────────────────────────────────────────────────

TEST(ResventBuffers, ASessionReadsFromItsFilesByName) {
    const ResventSessionFiles f = sessionFiles();
    const ResventConfigFiles c = configFiles(resvent_mode::kApap);
    const std::string later = waveform({2031, 1, 15, 23, 0, 0}, 12);
    std::map<std::string, std::pair<const uint8_t*, size_t>> buffers;
    const auto add = [&](const std::string& name, const std::string& data) {
        buffers[name] = {bytes(data), data.size()};
    };
    add("W02_01", later);
    add("THERAPY/RECORD/203101/15/W01_01", f.waveforms[0]);   // a path is fine too
    add("p01_01", f.trends[0]);                               // and any case
    add("STAT01", f.stat);
    add("EV01", f.events);
    add("N_APAP", c.apap);
    add("TCTRL", c.tctrl);
    add("STAT", f.stat);   // the day's file is not a session's
    buffers["ALM01"] = {nullptr, 0};

    ResventParser parser;
    const auto s = parser.parseSessionFromBuffers(buffers, "dev", "name");
    ASSERT_TRUE(s);
    EXPECT_EQ(clockOf(*s->session_start).hour, 22);   // the lowest-numbered session
    EXPECT_EQ(s->events.size(), 1u);
    EXPECT_NEAR(*s->breathing_summary[0].therapy_pressure, 6.0, 1e-6);
    EXPECT_DOUBLE_EQ(*s->settings->max_pressure, 12.0);

    EXPECT_FALSE(parser.parseSessionFromBuffers({}, "d", "n"));
    std::map<std::string, std::pair<const uint8_t*, size_t>> only_text;
    only_text["STAT01"] = {bytes(f.stat), f.stat.size()};
    EXPECT_FALSE(parser.parseSessionFromBuffers(only_text, "d", "n"));
}

TEST(ResventDetect, ARecordPathNamesTheBrandAndNothingElseDoes) {
    EXPECT_TRUE(isResventRecordPath("THERAPY/RECORD/203101/15/STAT"));
    EXPECT_TRUE(isResventRecordPath("E:\\therapy\\record\\203101\\15\\w01_01"));
    EXPECT_TRUE(isResventRecordPath("/mnt/card/THERAPY/RECORD/203101/15/W12_03"));
    EXPECT_FALSE(isResventRecordPath("THERAPY/RECORD/203101/15/EV01"));
    EXPECT_FALSE(isResventRecordPath("THERAPY/RECORD/2031/15/STAT"));
    EXPECT_FALSE(isResventRecordPath("THERAPY/RECORD/203101/STAT"));
    EXPECT_FALSE(isResventRecordPath("THERAPY/CONFIG/TCTRL"));
    EXPECT_FALSE(isResventRecordPath("RECORD/203101/15/STAT"));
    EXPECT_FALSE(isResventRecordPath("DATALOG/20310115/20310115_220000_BRP.edf"));
    EXPECT_FALSE(isResventRecordPath(""));

    EXPECT_EQ(detectManufacturer(std::vector<std::string>{"THERAPY/CONFIG/TCTRL",
                                                          "THERAPY/RECORD/203101/15/W01_01"}),
              DeviceManufacturer::RESVENT);
    EXPECT_EQ(detectManufacturer(std::vector<std::string>{"THERAPY/CONFIG/TCTRL"}),
              DeviceManufacturer::UNKNOWN);
    // The other brands are found as before.
    EXPECT_EQ(detectManufacturer(std::vector<std::string>{"STR.edf", "DATALOG/20310115/x_BRP.edf"}),
              DeviceManufacturer::RESMED);
}
