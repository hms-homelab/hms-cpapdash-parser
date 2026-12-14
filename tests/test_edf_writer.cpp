// A night that reaches us as a live stream lands as the files a card would
// have carried. These tests prove the writer's files are what this library's
// own readers take: a plain EDF round-trips through EDFFile, and a BRP and PLD
// laid out from an AirSense 11's stream (80 s with the blower running and
// nobody on the mask) parse into a session with the machine's serial, its
// breathing minute and its slow channels, exactly as a card's files would.
#include <gtest/gtest.h>

#include "cpapdash/parser/EDFFile.h"
#include "cpapdash/parser/EDFParser.h"
#include "cpapdash/parser/EDFWriter.h"

#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>

using namespace cpapdash::parser;

namespace {

std::string fixturePath(const std::string& name) {
    return std::string(CPAPDASH_PARSER_SOURCE_DIR) + "/tests/fixtures/" + name;
}

// One CSV column set per line, '#' lines and the header skipped; "null" is NaN.
std::vector<std::vector<double>> readCsv(const std::string& path, size_t columns) {
    std::vector<std::vector<double>> cols(columns);
    std::ifstream in(path);
    std::string line;
    bool header_seen = false;
    while (std::getline(in, line)) {
        if (line.empty() || line[0] == '#') continue;
        if (!header_seen) { header_seen = true; continue; }
        std::stringstream ss(line);
        std::string cell;
        size_t c = 0;
        while (std::getline(ss, cell, ',') && c < columns) {
            cols[c++].push_back(cell == "null" ? std::nan("") : std::stod(cell));
        }
    }
    return cols;
}

// A made-up serial in the machine's eleven-digit shape.
const std::string kSerial = "12345678901";

WallClock sampleStart() {
    // The machine's own clock, as the card would have named the file.
    return WallClock{2026, 10, 17, 6, 44, 52};
}

}  // namespace

TEST(EDFWriter, APlainEDFRoundTripsThroughTheReader) {
    EDFWriteSpec spec;
    spec.recording       = "Startdate 17-OCT-2026 X X X SRN=" + kSerial;
    spec.start           = sampleStart();
    spec.record_duration = 1.0;
    EDFWriteSignal s;
    s.label              = "Flow.40ms";
    s.phys_dim           = "L/min";
    s.phys_min           = -300;
    s.phys_max           = 300;
    s.samples_per_record = 25;
    for (int i = 0; i < 25 * 3; i++) s.samples.push_back(50.0 * std::sin(i * 0.2));
    spec.signals.push_back(s);

    const auto bytes = writeEDF(spec);
    ASSERT_EQ(bytes.size(), 256u + 256u + 3u * 25u * 2u);
    EDFFile edf;
    ASSERT_TRUE(edf.open(bytes.data(), bytes.size()));
    EXPECT_EQ(edf.num_signals, 1);
    EXPECT_EQ(edf.num_records_header, 3);
    EXPECT_DOUBLE_EQ(edf.record_duration, 1.0);
    EXPECT_EQ(edf.start_year, 2026);
    EXPECT_EQ(edf.start_month, 10);
    EXPECT_EQ(edf.start_day, 17);
    EXPECT_EQ(edf.start_hour, 6);
    EXPECT_EQ(edf.start_minute, 44);
    EXPECT_EQ(edf.start_second, 52);
    EXPECT_EQ(edf.recording, "Startdate 17-OCT-2026 X X X SRN=" + kSerial);
    EXPECT_TRUE(edf.complete);
    const int idx = edf.findSignal("Flow");
    ASSERT_GE(idx, 0);
    EXPECT_EQ(edf.signals[idx].samples_per_record, 25);
    EXPECT_EQ(edf.signals[idx].phys_dim, "L/min");
    std::vector<double> back;
    ASSERT_EQ(edf.readSignal(idx, back), 75);
    for (int i = 0; i < 75; i++) EXPECT_NEAR(back[i], s.samples[i], 0.01) << "sample " << i;
}

TEST(EDFWriter, TrailingSamplesThatDoNotFillARecordAreDropped) {
    EDFWriteSpec spec;
    spec.start = WallClock{2026, 1, 1, 0, 0, 0};
    EDFWriteSignal s;
    s.label = "Press.40ms"; s.phys_dim = "cmH2O"; s.phys_min = 0; s.phys_max = 40;
    s.samples_per_record = 25;
    s.samples.assign(25 * 3 + 7, 8.0);
    spec.signals.push_back(s);
    const auto bytes = writeEDF(spec);
    EDFFile edf;
    ASSERT_TRUE(edf.open(bytes.data(), bytes.size()));
    EXPECT_EQ(edf.num_records_header, 3);
    EXPECT_TRUE(writeEDF(EDFWriteSpec{}).empty()) << "no signal, no file";
}

TEST(EDFWriter, ValuesAreClampedToTheSignalsRange) {
    EDFWriteSpec spec;
    spec.start = WallClock{2026, 1, 1, 0, 0, 0};
    EDFWriteSignal s;
    s.label = "Press.40ms"; s.phys_dim = "cmH2O"; s.phys_min = 0; s.phys_max = 40;
    s.samples_per_record = 1;
    s.samples = {-5.0, 20.0, 99.0, std::nan("")};
    spec.signals.push_back(s);
    const auto bytes = writeEDF(spec);
    EDFFile edf;
    ASSERT_TRUE(edf.open(bytes.data(), bytes.size()));
    std::vector<double> back;
    ASSERT_EQ(edf.readSignal(0, back), 4);
    EXPECT_NEAR(back[0], 0.0, 0.001);
    EXPECT_NEAR(back[1], 20.0, 0.001);
    EXPECT_NEAR(back[2], 40.0, 0.001);
    EXPECT_NEAR(back[3], 0.0, 0.001) << "a NaN reads as zero, never as garbage";
}

TEST(EDFWriter, TheResMedNamesAndRecordingField) {
    EXPECT_EQ(resmedFileName(sampleStart(), "BRP"), "20261017_064452_BRP.edf");
    EXPECT_EQ(resmedFileName(WallClock{2026, 1, 2, 3, 4, 5}, "PLD"), "20260102_030405_PLD.edf");
    EXPECT_EQ(resmedRecordingField(sampleStart(), kSerial),
              "Startdate 17-OCT-2026 X X X SRN=" + kSerial);
    EXPECT_EQ(resmedRecordingField(sampleStart(), kSerial, 39523, 2),
              "Startdate 17-OCT-2026 X X X SRN=" + kSerial + " MID=39523 VID=2");
    EXPECT_EQ(resmedRecordingField(sampleStart(), ""), "Startdate 17-OCT-2026 X X X");
}

TEST(EDFWriter, AStreamLandsAsACardSession) {
    const auto fast = readCsv(fixturePath("as11_stream_sample_fast.csv"), 2);
    const auto slow = readCsv(fixturePath("as11_stream_sample_slow.csv"), 9);
    ASSERT_EQ(fast[0].size(), 2000u) << "80 s at 25 Hz";
    ASSERT_EQ(slow[0].size(), 40u) << "80 s per 2 s";

    StreamedBRP brp;
    brp.start  = sampleStart();
    brp.serial = kSerial;
    for (double v : fast[0]) brp.flow_lpm.push_back(v * 60.0);   // the stream's L/s
    brp.press_cmh2o = fast[1];
    const auto brp_bytes = writeResMedBRP(brp);
    ASSERT_FALSE(brp_bytes.empty());

    StreamedPLD pld;
    pld.start            = sampleStart();
    pld.serial           = kSerial;
    pld.mask_press_cmh2o = slow[0];
    pld.press_cmh2o      = slow[1];
    pld.epr_press_cmh2o  = slow[2];
    pld.leak_lps         = slow[3];
    pld.resp_rate        = slow[4];
    pld.tidal_volume_l   = slow[5];
    pld.minute_vent_lpm  = slow[6];
    pld.snore            = slow[7];
    pld.flow_limitation  = slow[8];
    const auto pld_bytes = writeResMedPLD(pld);
    ASSERT_FALSE(pld_bytes.empty());

    // The files as the readers see them.
    {
        EDFFile edf;
        ASSERT_TRUE(edf.open(brp_bytes.data(), brp_bytes.size()));
        EXPECT_EQ(edf.num_records_header, 80);
        EXPECT_GE(edf.findSignal("Flow"), 0);
        EXPECT_GE(edf.findSignalPrefix("Press"), 0);
    }
    {
        EDFFile edf;
        ASSERT_TRUE(edf.open(pld_bytes.data(), pld_bytes.size()));
        EXPECT_EQ(edf.num_records_header, 40);
        EXPECT_DOUBLE_EQ(edf.record_duration, 2.0);
        for (const char* label : {"MaskPress", "EprPress", "Leak", "RespRate", "TidVol", "MinVent",
                                  "Snore", "FlowLim"})
            EXPECT_GE(edf.findSignal(label), 0) << label;
        EXPECT_GE(edf.findSignalPrefix("Press"), 0);
    }

    // And as a session, the way a card's night is parsed.
    auto session = EDFParser::parseSessionFromBuffers(
        brp_bytes.data(), brp_bytes.size(), pld_bytes.data(), pld_bytes.size(), nullptr, 0,
        std::vector<EDFParser::ByteView>{}, "device-1", "sample", "20261017_064452");
    ASSERT_TRUE(session);
    EXPECT_EQ(session->serial_number, kSerial);
    ASSERT_TRUE(session->session_start.has_value());
    EXPECT_EQ(session->data_records, 80);
    EXPECT_TRUE(session->file_complete);
    ASSERT_GE(session->breathing_summary.size(), 1u) << "80 s holds one whole minute";
    const auto& minute = session->breathing_summary.front();
    EXPECT_GT(minute.max_flow_rate, 0.0) << "the blower's flow was there";
    EXPECT_GE(minute.max_pressure, 0.0);
}

TEST(EDFWriter, TheRingLandsAsASADFileBesideTheBreathing) {
    const auto fast = readCsv(fixturePath("as11_stream_sample_fast.csv"), 2);
    ASSERT_EQ(fast[0].size(), 2000u);
    StreamedBRP brp;
    brp.start  = sampleStart();
    brp.serial = kSerial;
    for (double v : fast[0]) brp.flow_lpm.push_back(v * 60.0);
    brp.press_cmh2o = fast[1];
    const auto brp_bytes = writeResMedBRP(brp);
    ASSERT_FALSE(brp_bytes.empty());

    // 80 s of a ring read every 2 s, each reading held for its two seconds;
    // seconds 10 and 11 had no reading (the ring off the finger).
    StreamedSAD sad;
    sad.start  = sampleStart();
    sad.serial = kSerial;
    for (int s = 0; s < 80; s++) {
        const bool none = (s == 10 || s == 11);
        sad.spo2_pct.push_back(none ? std::nan("") : 96.0 + (s / 2) % 3);
        sad.pulse_bpm.push_back(none ? std::nan("") : 60.0 + (s / 2) % 5);
    }
    const auto sad_bytes = writeResMedSAD(sad);
    ASSERT_FALSE(sad_bytes.empty());

    {
        EDFFile edf;
        ASSERT_TRUE(edf.open(sad_bytes.data(), sad_bytes.size()));
        EXPECT_EQ(edf.num_records_header, 80);
        EXPECT_DOUBLE_EQ(edf.record_duration, 1.0);
        EXPECT_EQ(edf.recording, "Startdate 17-OCT-2026 X X X SRN=" + kSerial);
        ASSERT_GE(edf.findSignal("SpO2"), 0);
        ASSERT_GE(edf.findSignal("Pulse"), 0);
        std::vector<double> spo2;
        ASSERT_EQ(edf.readSignal(edf.findSignal("SpO2"), spo2), 80);
        EXPECT_NEAR(spo2[0], 96.0, 0.01);
        EXPECT_NEAR(spo2[2], 97.0, 0.01);
        EXPECT_NEAR(spo2[10], -1.0, 0.01) << "no reading is written as -1, the machine's null";
        std::vector<double> pulse;
        ASSERT_EQ(edf.readSignal(edf.findSignal("Pulse"), pulse), 80);
        EXPECT_NEAR(pulse[11], -1.0, 0.01);
        EXPECT_NEAR(pulse[12], 60.0 + 6 % 5, 0.01);
    }
    {
        // On disk the null is the raw int16 -1 (0xFFFF), never 0,
        // under a digital minimum of 0, exactly as a ResMed SAD carries it.
        const size_t header = 256 + 256 * 2;
        auto raw = [&](size_t record, size_t signal) {
            const size_t at = header + (record * 2 + signal) * 2;
            return static_cast<int16_t>(sad_bytes[at] | (sad_bytes[at + 1] << 8));
        };
        EXPECT_EQ(raw(10, 0), -1);
        EXPECT_EQ(raw(11, 1), -1);
        EXPECT_EQ(raw(9, 0), 96 + 4 % 3);
        const std::string hdr(sad_bytes.begin(), sad_bytes.begin() + header);
        EXPECT_EQ(hdr.substr(256 + 2 * (16 + 80 + 8 + 8 + 8), 8), "0       ") << "digital minimum stays 0";
    }

    // Parsed as a card's session: the vitals are per second, and the seconds
    // without a reading carry none (not a zero).
    auto session = EDFParser::parseSessionFromBuffers(
        brp_bytes.data(), brp_bytes.size(), nullptr, 0, sad_bytes.data(), sad_bytes.size(),
        std::vector<EDFParser::ByteView>{}, "device-1", "sample", "20261017_064452");
    ASSERT_TRUE(session);
    ASSERT_EQ(session->vitals.size(), 80u);
    ASSERT_TRUE(session->vitals[0].spo2.has_value());
    EXPECT_NEAR(*session->vitals[0].spo2, 96.0, 0.01);
    ASSERT_TRUE(session->vitals[0].heart_rate.has_value());
    EXPECT_EQ(*session->vitals[0].heart_rate, 60);
    EXPECT_FALSE(session->vitals[10].spo2.has_value());
    EXPECT_FALSE(session->vitals[11].heart_rate.has_value());
    EXPECT_TRUE(session->vitals[12].spo2.has_value());
}

TEST(EDFWriter, ASADWithNoReadingsIsNoFile) {
    StreamedSAD sad;
    sad.start  = sampleStart();
    sad.serial = kSerial;
    EXPECT_TRUE(writeResMedSAD(sad).empty());
    sad.pulse_bpm = {62.0, 63.0};
    const auto bytes = writeResMedSAD(sad);
    ASSERT_FALSE(bytes.empty()) << "one signal is enough; the other is padded with no-reading";
    EDFFile edf;
    ASSERT_TRUE(edf.open(bytes.data(), bytes.size()));
    EXPECT_EQ(edf.num_records_header, 2);
    std::vector<double> spo2;
    ASSERT_EQ(edf.readSignal(edf.findSignal("SpO2"), spo2), 2);
    EXPECT_NEAR(spo2[1], -1.0, 0.01) << "the padded signal carries the machine's null";
}

// ── The card's own scale ─────────────────────────────────────────────────────
// A reader that takes raw * gain without the offset, as ResMed's files allow,
// reads a written value right only if physical zero sits at digital zero. The
// ranges are the ones an AirSense 11 writes on its card.

namespace {

// One signal of an EDF, read straight from the header and the data records.
struct RawSignal {
    std::string label, dim;
    double pmin = 0, pmax = 0;
    int dmin = 0, dmax = 0, spr = 0;
    std::vector<int> samples;   // as stored
    double gain() const { return (pmax - pmin) / (dmax - dmin); }
    // What a reader gets that has no offset: the stored number times the gain.
    double noOffset(size_t i) const { return samples[i] * gain(); }
};

std::string headerField(const std::vector<uint8_t>& b, size_t at, size_t n) {
    std::string s(b.begin() + static_cast<long>(at), b.begin() + static_cast<long>(at + n));
    while (!s.empty() && s.back() == ' ') s.pop_back();
    return s;
}

std::vector<RawSignal> rawSignals(const std::vector<uint8_t>& b) {
    const int ns = std::atoi(headerField(b, 252, 4).c_str());
    const int hl = std::atoi(headerField(b, 184, 8).c_str());
    const int nr = std::atoi(headerField(b, 236, 8).c_str());
    std::vector<RawSignal> out(static_cast<size_t>(ns));
    size_t o = 256;
    auto each = [&](size_t width, auto&& set) {
        for (int i = 0; i < ns; i++)
            set(out[static_cast<size_t>(i)], headerField(b, o + static_cast<size_t>(i) * width, width));
        o += width * static_cast<size_t>(ns);
    };
    each(16, [](RawSignal& r, const std::string& s) { r.label = s; });
    o += 80 * static_cast<size_t>(ns);
    each(8, [](RawSignal& r, const std::string& s) { r.dim = s; });
    each(8, [](RawSignal& r, const std::string& s) { r.pmin = std::atof(s.c_str()); });
    each(8, [](RawSignal& r, const std::string& s) { r.pmax = std::atof(s.c_str()); });
    each(8, [](RawSignal& r, const std::string& s) { r.dmin = std::atoi(s.c_str()); });
    each(8, [](RawSignal& r, const std::string& s) { r.dmax = std::atoi(s.c_str()); });
    o += 80 * static_cast<size_t>(ns);
    each(8, [](RawSignal& r, const std::string& s) { r.spr = std::atoi(s.c_str()); });

    size_t rec = 0;
    for (const auto& r : out) rec += static_cast<size_t>(r.spr) * 2;
    for (int k = 0; k < nr; k++) {
        size_t at = static_cast<size_t>(hl) + static_cast<size_t>(k) * rec;
        for (auto& r : out)
            for (int j = 0; j < r.spr; j++, at += 2)
                r.samples.push_back(static_cast<int16_t>(b[at] | (b[at + 1] << 8)));
    }
    return out;
}

StreamedPLD steadyPld(size_t n) {
    StreamedPLD p;
    p.start  = sampleStart();
    p.serial = kSerial;
    p.mask_press_cmh2o.assign(n, 10.0);
    p.press_cmh2o.assign(n, 10.5);
    p.epr_press_cmh2o.assign(n, 8.5);
    p.leak_lps.assign(n, 0.1);
    p.resp_rate.assign(n, 16.0);
    p.tidal_volume_l.assign(n, 0.5);
    p.minute_vent_lpm.assign(n, 8.0);
    p.snore.assign(n, 0.2);
    p.flow_limitation.assign(n, 0.3);
    return p;
}

}  // namespace

TEST(EDFWriter, EveryResMedSignalHasZeroAtZero) {
    StreamedBRP brp;
    brp.start = sampleStart();
    brp.flow_lpm.assign(50, 30.0);
    brp.press_cmh2o.assign(50, 9.0);
    StreamedSAD sad;
    sad.start = sampleStart();
    sad.spo2_pct.assign(10, 95.0);
    sad.pulse_bpm.assign(10, 70.0);
    for (const auto& file : {writeResMedBRP(brp), writeResMedPLD(steadyPld(10)), writeResMedSAD(sad)}) {
        ASSERT_FALSE(file.empty());
        const auto sigs = rawSignals(file);
        ASSERT_FALSE(sigs.empty());
        for (const auto& s : sigs)
            EXPECT_NEAR(s.pmin, s.dmin * s.gain(), 1e-9) << s.label << " has an offset";
    }
}

TEST(EDFWriter, ThePldRangesAreTheCards) {
    const auto sigs = rawSignals(writeResMedPLD(steadyPld(10)));
    ASSERT_EQ(sigs.size(), 9u);
    struct Want { const char* label; const char* dim; double hi; int dig_hi; };
    const Want want[] = {
        {"MaskPress.2s", "cmH2O", 40, 2000}, {"Press.2s", "cmH2O", 50, 2500},
        {"EprPress.2s", "cmH2O", 30, 1500},  {"Leak.2s", "L/s", 2, 100},
        {"RespRate.2s", "bpm", 90, 450},     {"TidVol.2s", "L", 4, 200},
        {"MinVent.2s", "L/min", 30, 240},    {"Snore.2s", "", 5, 250},
        {"FlowLim.2s", "", 1, 100},
    };
    for (size_t i = 0; i < 9; i++) {
        EXPECT_EQ(sigs[i].label, want[i].label);
        EXPECT_EQ(sigs[i].dim, want[i].dim);
        EXPECT_EQ(sigs[i].pmin, 0.0);
        EXPECT_EQ(sigs[i].pmax, want[i].hi) << want[i].label;
        EXPECT_EQ(sigs[i].dmin, 0);
        EXPECT_EQ(sigs[i].dmax, want[i].dig_hi) << want[i].label;
        EXPECT_EQ(sigs[i].spr, 1);
    }
}

// AirCurve parity: an ASV's streamed target ventilation (the _TGT stream) is
// the card's TgtVent.2s, with the header a real AirCurve 11 ASV card carries:
// L/min 0..30 over 0..240, between MinVent.2s and Snore.2s.
TEST(EDFWriter, AnAsvPldCarriesTgtVentWhereTheCardDoes) {
    auto pld = steadyPld(10);
    pld.target_vent_lpm.assign(10, 6.5);
    const auto sigs = rawSignals(writeResMedPLD(pld));
    ASSERT_EQ(sigs.size(), 10u);
    EXPECT_EQ(sigs[6].label, "MinVent.2s");
    ASSERT_EQ(sigs[7].label, "TgtVent.2s");
    EXPECT_EQ(sigs[7].dim, "L/min");
    EXPECT_EQ(sigs[7].pmin, 0.0);
    EXPECT_EQ(sigs[7].pmax, 30.0);
    EXPECT_EQ(sigs[7].dmin, 0);
    EXPECT_EQ(sigs[7].dmax, 240);
    EXPECT_EQ(sigs[7].spr, 1);
    EXPECT_NEAR(sigs[7].noOffset(0), 6.5, 0.13);
    EXPECT_EQ(sigs[8].label, "Snore.2s");
    // Without the stream, no TgtVent: every other machine's PLD is unchanged.
    EXPECT_EQ(rawSignals(writeResMedPLD(steadyPld(10))).size(), 9u);
}

TEST(EDFWriter, ARespiratoryRateOf16IsReadAs16WithoutAnOffset) {
    const auto sigs = rawSignals(writeResMedPLD(steadyPld(10)));
    ASSERT_EQ(sigs[4].label, "RespRate.2s");
    for (size_t i = 0; i < sigs[4].samples.size(); i++) EXPECT_NEAR(sigs[4].noOffset(i), 16.0, 0.1);
    ASSERT_EQ(sigs[0].label, "MaskPress.2s");
    EXPECT_NEAR(sigs[0].noOffset(0), 10.0, 0.02);
    EXPECT_GE(sigs[0].samples[0], 0) << "never below zero";
}

TEST(EDFWriter, FlowIsWrittenInLitresPerSecondAndParsesBackAsTheLitresPerMinuteGiven) {
    StreamedBRP brp;
    brp.start  = sampleStart();
    brp.serial = kSerial;
    // Two minutes of a steady breath: +30 L/min in, -30 L/min out, 2 s each.
    for (int i = 0; i < 25 * 120; i++) {
        brp.flow_lpm.push_back((i / 50) % 2 == 0 ? 30.0 : -30.0);
        brp.press_cmh2o.push_back(9.0);
    }
    brp.flow_lpm[0] = 90.0;
    brp.flow_lpm[1] = -60.0;
    const auto file = writeResMedBRP(brp);
    const auto sigs = rawSignals(file);
    ASSERT_EQ(sigs.size(), 2u);
    EXPECT_EQ(sigs[0].label, "Flow.40ms");
    EXPECT_EQ(sigs[0].dim, "L/s");
    EXPECT_EQ(sigs[0].pmin, -2.0);
    EXPECT_EQ(sigs[0].pmax, 3.0);
    EXPECT_EQ(sigs[0].dmin, -1000);
    EXPECT_EQ(sigs[0].dmax, 1500);
    EXPECT_NEAR(sigs[0].noOffset(0), 1.5, 0.003);    // 90 L/min
    EXPECT_NEAR(sigs[0].noOffset(1), -1.0, 0.003);   // -60 L/min
    EXPECT_EQ(sigs[1].label, "Press.40ms");
    EXPECT_NEAR(sigs[1].noOffset(2), 9.0, 0.02);

    // Parsed as a card's night, the minute's peak is the L/min that went in,
    // not sixty times it.
    auto session = EDFParser::parseSessionFromBuffers(
        file.data(), file.size(), nullptr, 0, nullptr, 0, std::vector<EDFParser::ByteView>{},
        "device-1", "sample", "20261017_064452");
    ASSERT_TRUE(session);
    ASSERT_GE(session->breathing_summary.size(), 1u);
    EXPECT_NEAR(session->breathing_summary.front().max_flow_rate, 90.0, 0.5);
}

// ── A flow-only BRP: no pressure signal ──────────────────────────────────────

namespace {

// A BRP holding Flow ONLY, at 5 Hz, as a Philips waveform is laid out: ten
// minutes of a 15/min sine, peak 40 L/min.
std::vector<uint8_t> flowOnlyBrp() {
    EDFWriteSignal flow;
    flow.label = "Flow.200ms";
    flow.phys_dim = "L/s";
    flow.phys_min = -2.0;
    flow.phys_max = 3.0;
    flow.dig_min = -1000;
    flow.dig_max = 1500;
    flow.samples_per_record = 5;
    for (int i = 0; i < 5 * 600; ++i)
        flow.samples.push_back(40.0 * std::sin(2.0 * M_PI * (i / 5.0) / 4.0 + 0.3) / 60.0);
    EDFWriteSpec spec;
    spec.start = sampleStart();
    spec.recording = resmedRecordingField(spec.start, kSerial);
    spec.signals = {flow};
    return writeEDF(spec);
}

}  // namespace

TEST(EDFWriter, AFlowOnlyBrpHasBreathingButNoPressureAndNoLeak) {
    const auto file = flowOnlyBrp();
    ASSERT_FALSE(file.empty());
    auto session = EDFParser::parseSessionFromBuffers(
        file.data(), file.size(), nullptr, 0, nullptr, 0, std::vector<EDFParser::ByteView>{},
        "device-1", "sample", "20261017_064452");
    ASSERT_TRUE(session);
    ASSERT_GE(session->breathing_summary.size(), 9u);
    for (const auto& m : session->breathing_summary) {
        EXPECT_FALSE(m.pressure_measured);
        EXPECT_FALSE(m.leak_rate.has_value()) << "no leak estimated from flow alone";
    }
    session->calculateMetrics();
    ASSERT_TRUE(session->metrics);
    EXPECT_FALSE(session->metrics->avg_pressure.has_value()) << "not 0 cmH2O: none";
    EXPECT_FALSE(session->metrics->pressure_p95.has_value());
    EXPECT_FALSE(session->metrics->avg_leak_rate.has_value());
    ASSERT_TRUE(session->metrics->avg_respiratory_rate.has_value());
    EXPECT_NEAR(*session->metrics->avg_respiratory_rate, 15.0, 1.0);
}

TEST(EDFWriter, AFlowOnlyMinuteDoesNotPullAMachinesPressureDown) {
    // A night of two files: a machine's BRP at 9 cmH2O and a flow-only one.
    StreamedBRP brp;
    brp.start = sampleStart();
    brp.serial = kSerial;
    for (int i = 0; i < 25 * 300; i++) {
        brp.flow_lpm.push_back((i / 50) % 2 == 0 ? 30.0 : -30.0);
        brp.press_cmh2o.push_back(9.0);
    }
    const auto machine = writeResMedBRP(brp);
    auto a = EDFParser::parseSessionFromBuffers(
        machine.data(), machine.size(), nullptr, 0, nullptr, 0,
        std::vector<EDFParser::ByteView>{}, "device-1", "sample", "20261017_064452");
    const auto flow_only = flowOnlyBrp();
    auto b = EDFParser::parseSessionFromBuffers(
        flow_only.data(), flow_only.size(), nullptr, 0, nullptr, 0,
        std::vector<EDFParser::ByteView>{}, "device-1", "sample", "20261017_064452");
    ASSERT_TRUE(a && b);
    a->breathing_summary.insert(a->breathing_summary.end(), b->breathing_summary.begin(),
                                b->breathing_summary.end());
    a->calculateMetrics();
    ASSERT_TRUE(a->metrics && a->metrics->avg_pressure);
    EXPECT_NEAR(*a->metrics->avg_pressure, 9.0, 0.05) << "the machine's 9, not averaged with 0";
}

// ── EVE / CSL: the machine's event files ─────────────────────────────────────

TEST(EDFWriter, AnEveIsTheMachinesLayoutRecordForRecord) {
    // Two records and their CRCs as an AirSense 11 wrote them on its own EVE
    // (the CRC is the only thing here not derived from the format itself).
    ResMedAnnotationFile f;
    f.start = WallClock{2026, 10, 25, 9, 35, 15};
    f.serial = kSerial;
    f.annotations.push_back({679, 21, "Obstructive Apnea"});
    const auto b = writeResMedAnnotations(f);
    ASSERT_EQ(b.size(), 768u + 2u * 64u) << "a 768-byte header, a 64-byte record each";
    const std::string hdr(b.begin(), b.begin() + 256);
    EXPECT_EQ(hdr.substr(192, 5), "EDF+D");
    EXPECT_EQ(hdr.substr(236, 8), "2       ") << "Recording starts, then the event";

    const std::string r0(b.begin() + 768, b.begin() + 768 + 64);
    const std::string want0 = std::string("+0\x14\x14\0+0\x15", 8) + "0\x14Recording starts\x14";
    EXPECT_EQ(r0.substr(0, want0.size()), want0);
    EXPECT_EQ(static_cast<uint8_t>(r0[62]), 0x94);
    EXPECT_EQ(static_cast<uint8_t>(r0[63]), 0xD7);

    const std::string r1(b.begin() + 768 + 64, b.begin() + 768 + 128);
    const std::string want1 = std::string("+0\x14\x14\0+679\x15", 10) + "21\x14Obstructive Apnea\x14";
    EXPECT_EQ(r1.substr(0, want1.size()), want1);
    EXPECT_EQ(static_cast<uint8_t>(r1[62]), 0xD6);
    EXPECT_EQ(static_cast<uint8_t>(r1[63]), 0x3F);
}

TEST(EDFWriter, AWrittenEveReadsBackAsTheMachinesAnnotationsOnItsClock) {
    ResMedAnnotationFile f;
    f.start = sampleStart();
    f.serial = kSerial;
    f.model_id = 46;
    f.annotations.push_back({120, 21, "Obstructive Apnea"});
    f.annotations.push_back({300, 11, "Central Apnea"});
    f.annotations.push_back({450, 0, "Hypopnea"});
    const auto b = writeResMedAnnotations(f);

    EDFFile edf;
    ASSERT_TRUE(edf.open(b.data(), b.size()));
    EXPECT_TRUE(edf.isEDFPlus());
    EXPECT_NE(edf.recording.find("SRN=" + kSerial + " MID=46"), std::string::npos);
    // The reader leaves the "Recording starts" marker out, as for a card's.
    const auto ann = edf.readAnnotations();
    ASSERT_EQ(ann.size(), 3u);
    EXPECT_EQ(ann[0].description, "Obstructive Apnea");
    EXPECT_DOUBLE_EQ(ann[0].onset_sec, 120.0) << "stamped at its end";
    EXPECT_DOUBLE_EQ(ann[0].duration_sec, 21.0);
    EXPECT_EQ(ann[1].description, "Central Apnea");
    EXPECT_EQ(ann[2].description, "Hypopnea");
    EXPECT_DOUBLE_EQ(ann[2].duration_sec, 0.0);
}

TEST(EDFWriter, ACslCarriesTheMachinesCsrMarkersAndAnEmptyOneOnlyItsStart) {
    ResMedAnnotationFile f;
    f.start = sampleStart();
    f.serial = kSerial;
    EXPECT_EQ(writeResMedAnnotations(f).size(), 768u + 64u) << "an event-free night: Recording starts";
    f.annotations.push_back({7687, 0, "CSR Start"});
    f.annotations.push_back({8400, 0, "CSR End"});
    const auto b = writeResMedAnnotations(f);
    EDFFile edf;
    ASSERT_TRUE(edf.open(b.data(), b.size()));
    const auto ann = edf.readAnnotations();
    ASSERT_EQ(ann.size(), 2u);
    EXPECT_EQ(ann[0].description, "CSR Start");
    EXPECT_DOUBLE_EQ(ann[0].onset_sec, 7687.0);
    EXPECT_EQ(ann[1].description, "CSR End");
}

TEST(EDFWriter, AnAnnotationTooLongForARecordIsCutToFitNotSpilled) {
    ResMedAnnotationFile f;
    f.start = sampleStart();
    f.annotations.push_back({100000, 120, std::string(80, 'x')});
    const auto b = writeResMedAnnotations(f);
    ASSERT_EQ(b.size(), 768u + 2u * 64u);
    const std::string r1(b.begin() + 768 + 64, b.begin() + 768 + 126);
    EXPECT_EQ(r1.back(), '\0') << "the record still closes inside its 62 bytes";
    EDFFile edf;
    ASSERT_TRUE(edf.open(b.data(), b.size()));
    EXPECT_EQ(edf.readAnnotations().size(), 1u);
}

// ── A last record part filled (hms-cpap #212) ──────────────────────────────
// A Bluetooth recovery had 273 flow and pressure samples at 6.25 Hz, in the
// stored-pages BRP layout of 4 s records of 25. Only whole records were
// written, so 250 were kept and the last 23 (3.68 s) dropped. The last record
// is now written too, each signal's missing samples as the no-data marker
// 0x8000, and read back as exactly the samples there were.

namespace {

// The stored-pages BRP: Flow.40ms and Press.40ms at 25 per 4 s record in the
// card's ranges, then a record-closing Crc16 of `crc_records` samples (its
// range the whole int16, as the card's), filled with a stand-in checksum.
EDFWriteSpec storedBrpSpec(size_t n, size_t crc_records) {
    EDFWriteSpec spec;
    spec.recording       = resmedRecordingField(sampleStart(), kSerial);
    spec.start           = sampleStart();
    spec.record_duration = 4.0;
    EDFWriteSignal flow;
    flow.label = "Flow.40ms"; flow.phys_dim = "L/s";
    flow.phys_min = -2.0; flow.phys_max = 3.0; flow.dig_min = -1000; flow.dig_max = 1500;
    flow.samples_per_record = 25;
    // One breath a record (0.25 Hz), 0.5 L/s either way.
    for (size_t i = 0; i < n; i++) flow.samples.push_back(0.5 * std::sin(2.0 * M_PI * i / 25.0));
    EDFWriteSignal press;
    press.label = "Press.40ms"; press.phys_dim = "cmH2O";
    press.phys_min = 0.0; press.phys_max = 40.0; press.dig_min = 0; press.dig_max = 2000;
    press.samples_per_record = 25;
    for (size_t i = 0; i < n; i++) press.samples.push_back(8.0 + (i % 10) * 0.1);
    EDFWriteSignal crc;
    crc.label = "Crc16"; crc.phys_min = -32768; crc.phys_max = 32767;
    crc.samples_per_record = 1;
    crc.samples.assign(crc_records, 4660.0);
    spec.signals = {flow, press, crc};
    return spec;
}

// Word `w` of record `r` of a storedBrpSpec file (flow 0-24, pressure 25-49, Crc16 50).
constexpr size_t kBrpHeader = 256 + 256 * 3, kBrpRecord = 51 * 2;
int16_t brpWord(const std::vector<uint8_t>& b, size_t r, size_t w) {
    const size_t at = kBrpHeader + r * kBrpRecord + w * 2;
    return static_cast<int16_t>(b[at] | (b[at + 1] << 8));
}
void setBrpWord(std::vector<uint8_t>& b, size_t r, size_t w, int16_t v) {
    const size_t at = kBrpHeader + r * kBrpRecord + w * 2;
    b[at]     = static_cast<uint8_t>(static_cast<uint16_t>(v) & 0xFF);
    b[at + 1] = static_cast<uint8_t>(static_cast<uint16_t>(v) >> 8);
}

std::unique_ptr<ParsedSession> parseBrp(const std::vector<uint8_t>& brp) {
    return EDFParser::parseSessionFromBuffers(brp.data(), brp.size(), nullptr, 0, nullptr, 0,
                                              std::vector<EDFParser::ByteView>{}, "device-1",
                                              "sample", "20261017_064452");
}

}  // namespace

TEST(EDFWriter, The273StoredSamplesOfIssue212AreAllWrittenAndReadBack) {
    const auto spec = storedBrpSpec(273, 11);
    const auto bytes = writeEDF(spec);
    EDFFile edf;
    ASSERT_TRUE(edf.open(bytes.data(), bytes.size()));
    EXPECT_EQ(edf.num_records_header, 11) << "ten whole records and the 23 samples after them";
    ASSERT_EQ(bytes.size(), kBrpHeader + 11 * kBrpRecord);

    // On disk: the last record's 23 samples, then the marker for the 2 it lacks.
    EXPECT_NE(brpWord(bytes, 10, 22), -32768);
    EXPECT_EQ(brpWord(bytes, 10, 23), -32768);
    EXPECT_EQ(brpWord(bytes, 10, 24), -32768);
    EXPECT_NE(brpWord(bytes, 10, 25 + 22), -32768);
    EXPECT_EQ(brpWord(bytes, 10, 25 + 23), -32768);
    EXPECT_EQ(brpWord(bytes, 10, 25 + 24), -32768);
    EXPECT_EQ(brpWord(bytes, 10, 50), 4660) << "the record's Crc16 is its own, not a marker";

    const auto runs = edf.dataRuns();
    ASSERT_EQ(runs.size(), 1u);
    EXPECT_EQ(runs[0], std::make_pair(0, 11)) << "one stretch, the part record its last";
    EXPECT_EQ(edf.dataSamples(0), 273);
    EXPECT_EQ(edf.dataSamples(1), 273);
    EXPECT_EQ(edf.dataSamples(2), 11);
    std::vector<double> flow, press;
    ASSERT_EQ(edf.readSignal(0, flow), 275);
    ASSERT_EQ(edf.readSignal(1, press), 275);
    for (size_t i = 0; i < 273; i++) {
        EXPECT_NEAR(flow[i], spec.signals[0].samples[i], 0.002) << "flow " << i;
        EXPECT_NEAR(press[i], spec.signals[1].samples[i], 0.02) << "pressure " << i;
    }

    // Parsed: 43.68 s of flow is 43 whole seconds of therapy, never 44.
    const auto session = parseBrp(bytes);
    ASSERT_TRUE(session);
    EXPECT_EQ(session->duration_seconds.value_or(0), 43);
    ASSERT_TRUE(session->session_start && session->session_end);
    EXPECT_EQ(std::chrono::duration_cast<std::chrono::seconds>(*session->session_end -
                                                               *session->session_start).count(), 43);
    ASSERT_FALSE(session->breaths.empty());
    for (const auto& b : session->breaths)
        EXPECT_LT(b.onset, *session->session_start + std::chrono::milliseconds(43680))
            << "no breath from the marker";

    // Before: 250 samples, 40 s. The 23 samples add 3 whole seconds.
    const auto before = parseBrp(writeEDF(storedBrpSpec(250, 10)));
    ASSERT_TRUE(before);
    EXPECT_EQ(before->duration_seconds.value_or(0), 40);
}

TEST(EDFWriter, ACrc16ThatIsMinus32768IsAChecksumNotAMarker) {
    // The Crc16's range is the whole int16: 0x8000 is a checksum it can have.
    auto bytes = writeEDF(storedBrpSpec(275, 11));
    setBrpWord(bytes, 3, 50, -32768);
    setBrpWord(bytes, 10, 50, -32768);
    EDFFile edf;
    ASSERT_TRUE(edf.open(bytes.data(), bytes.size()));
    const auto runs = edf.dataRuns();
    ASSERT_EQ(runs.size(), 1u);
    EXPECT_EQ(runs[0], std::make_pair(0, 11));
    EXPECT_EQ(edf.dataSamples(0), 275);
    EXPECT_EQ(edf.dataSamples(2), 11);
}

TEST(EDFWriter, AWholeMarkerRecordIsStillABreakAndALastOneReadsAsBefore) {
    // Record 5 the no-data record, every word of it 0x8000: two stretches, the
    // second ending in the part record.
    auto bytes = writeEDF(storedBrpSpec(273, 11));
    for (size_t w = 0; w < 51; w++) setBrpWord(bytes, 5, w, -32768);
    {
        EDFFile edf;
        ASSERT_TRUE(edf.open(bytes.data(), bytes.size()));
        const auto runs = edf.dataRuns();
        ASSERT_EQ(runs.size(), 2u);
        EXPECT_EQ(runs[0], std::make_pair(0, 5));
        EXPECT_EQ(runs[1], std::make_pair(6, 5));
        edf.setWindow(6, 5);
        EXPECT_EQ(edf.dataSamples(0), 4 * 25 + 23);
        const auto session = parseBrp(bytes);
        ASSERT_TRUE(session);
        EXPECT_EQ(session->duration_seconds.value_or(0), 20 + 19) << "20 s, the break, then 19.68 s";
    }
    // A last record that is a marker entirely is not a part record: read
    // whole by a window that holds it, as before, and left out of the stretches.
    auto whole = writeEDF(storedBrpSpec(275, 11));
    for (size_t w = 0; w < 51; w++) setBrpWord(whole, 10, w, -32768);
    EDFFile edf;
    ASSERT_TRUE(edf.open(whole.data(), whole.size()));
    EXPECT_EQ(edf.dataSamples(0), 275);
    const auto runs = edf.dataRuns();
    ASSERT_EQ(runs.size(), 1u);
    EXPECT_EQ(runs[0], std::make_pair(0, 10));
}

TEST(EDFWriter, MarkerSamplesInsideTheFileEndTheirStretch) {
    // Record 2's last five flow samples are the marker, its pressure is not:
    // the stretch ends with record 2, flow 70 samples into it, and the next
    // record starts the next stretch at its own time.
    auto bytes = writeEDF(storedBrpSpec(273, 11));
    for (size_t k = 20; k < 25; k++) setBrpWord(bytes, 2, k, -32768);
    EDFFile edf;
    ASSERT_TRUE(edf.open(bytes.data(), bytes.size()));
    const auto runs = edf.dataRuns();
    ASSERT_EQ(runs.size(), 2u);
    EXPECT_EQ(runs[0], std::make_pair(0, 3));
    EXPECT_EQ(runs[1], std::make_pair(3, 8));
    edf.setWindow(0, 3);
    EXPECT_EQ(edf.dataSamples(0), 70);
    EXPECT_EQ(edf.dataSamples(1), 75) << "each signal keeps what it has";
    edf.setWindow(3, 8);
    EXPECT_EQ(edf.dataSamples(0), 7 * 25 + 23);
    const auto session = parseBrp(bytes);
    ASSERT_TRUE(session);
    EXPECT_EQ(session->duration_seconds.value_or(0), 11 + 31) << "11.2 s, then 31.68 s";
}

TEST(EDFWriter, ASignalWhoseRangeHoldsTheMarkerStillGetsWholeRecordsOnly) {
    // A tail of 23 on a signal of the whole int16 range cannot be padded: the
    // marker would read as a value. Its file stops at the whole records.
    auto spec = storedBrpSpec(273, 11);
    spec.signals[1].dig_min = -32768;
    spec.signals[1].dig_max = 32767;
    EDFFile edf;
    const auto bytes = writeEDF(spec);
    ASSERT_TRUE(edf.open(bytes.data(), bytes.size()));
    EXPECT_EQ(edf.num_records_header, 10);
    // And a Crc16 that does not reach the part record keeps the file at the
    // records it does reach.
    const auto capped = writeEDF(storedBrpSpec(273, 10));
    EDFFile c;
    ASSERT_TRUE(c.open(capped.data(), capped.size()));
    EXPECT_EQ(c.num_records_header, 10);
}

TEST(EDFWriter, OneSamplePerRecordLayoutsHaveNoPartRecord) {
    // PLD and SAD carry one sample a record: every sample fills one, so the
    // writer pads nothing there and their record count is the shortest signal's.
    StreamedPLD pld;
    pld.start  = sampleStart();
    pld.serial = kSerial;
    pld.press_cmh2o.assign(7, 10.0);
    pld.leak_lps.assign(5, 0.1);
    EDFFile edf;
    const auto bytes = writeResMedPLD(pld);
    ASSERT_TRUE(edf.open(bytes.data(), bytes.size()));
    EXPECT_EQ(edf.num_records_header, 5);
    EXPECT_EQ(edf.dataSamples(edf.findSignalPrefix("Press")), 5);
}

namespace {

// A PLD or SAD the way the 11 series writes one: one sample a record per
// channel, each from zero, then the record's Crc16. `rows` records.
std::vector<uint8_t> oneHzFile(const std::vector<std::pair<std::string, double>>& chans,
                               double record_duration, size_t rows) {
    EDFWriteSpec spec;
    spec.recording       = resmedRecordingField(sampleStart(), kSerial);
    spec.start           = sampleStart();
    spec.record_duration = record_duration;
    for (const auto& [label, value] : chans) {
        EDFWriteSignal s;
        s.label = label; s.phys_min = 0; s.phys_max = 300; s.dig_min = 0; s.dig_max = 300;
        s.samples_per_record = 1;
        s.samples.assign(rows, value);
        spec.signals.push_back(s);
    }
    EDFWriteSignal crc;
    crc.label = "Crc16"; crc.phys_min = -32768; crc.phys_max = 32767;
    crc.samples_per_record = 1;
    crc.samples.assign(rows, 4660.0);
    spec.signals.push_back(crc);
    return writeEDF(spec);
}

// Channel `c` of record `r` of a oneHzFile of `ns` signals (the Crc16 counted).
void setOneHz(std::vector<uint8_t>& b, size_t ns, size_t r, size_t c, int16_t v) {
    const size_t at = 256 + 256 * ns + (r * ns + c) * 2;
    b[at]     = static_cast<uint8_t>(static_cast<uint16_t>(v) & 0xFF);
    b[at + 1] = static_cast<uint8_t>(static_cast<uint16_t>(v) >> 8);
}

}  // namespace

TEST(EDFWriter, AMarkerSampleInAPldRecordIsNoValueForThatChannel) {
    // The last record's Leak.2s is the marker, its Press.2s real: the leak
    // has four samples, not a fifth of -655 L/s, and the pressure five.
    auto pld = oneHzFile({{"Press.2s", 10.0}, {"Leak.2s", 1.0}}, 2.0, 5);
    setOneHz(pld, 3, 4, 1, -32768);
    const auto brp = writeEDF(storedBrpSpec(275, 11));
    auto session = EDFParser::parseSessionFromBuffers(
        brp.data(), brp.size(), pld.data(), pld.size(), nullptr, 0,
        std::vector<EDFParser::ByteView>{}, "device-1", "sample", "20261017_064452");
    ASSERT_TRUE(session);
    ASSERT_EQ(session->native_samples.leak.size(), 4u);
    for (double v : session->native_samples.leak) EXPECT_NEAR(v, 60.0, 0.5);
    EXPECT_EQ(session->native_samples.therapy.size(), 5u);
}

TEST(EDFWriter, MarkerSamplesInASadRecordAreNoReading) {
    // Record 4: SpO2 the marker, the pulse real. Record 5: both the marker,
    // the Crc16 its own, so not the no-data record: no second at all.
    auto sad = oneHzFile({{"Pulse.1s", 62.0}, {"SpO2.1s", 95.0}}, 1.0, 6);
    setOneHz(sad, 3, 4, 1, -32768);
    {
        const auto brp = writeEDF(storedBrpSpec(275, 11));
        auto copy = sad;
        copy.resize(256 + 256 * 3 + 5 * 3 * 2);       // records 0 to 4
        // The header still says 6; the reader takes the 5 records there are.
        auto session = EDFParser::parseSessionFromBuffers(
            brp.data(), brp.size(), nullptr, 0, copy.data(), copy.size(),
            std::vector<EDFParser::ByteView>{}, "device-1", "sample", "20261017_064452");
        ASSERT_TRUE(session);
        ASSERT_EQ(session->vitals.size(), 5u);
        EXPECT_FALSE(session->vitals[4].spo2.has_value());
        ASSERT_TRUE(session->vitals[4].heart_rate.has_value());
        EXPECT_EQ(*session->vitals[4].heart_rate, 62);
    }
    setOneHz(sad, 3, 5, 0, -32768);
    setOneHz(sad, 3, 5, 1, -32768);
    const auto brp = writeEDF(storedBrpSpec(275, 11));
    auto session = EDFParser::parseSessionFromBuffers(
        brp.data(), brp.size(), nullptr, 0, sad.data(), sad.size(),
        std::vector<EDFParser::ByteView>{}, "device-1", "sample", "20261017_064452");
    ASSERT_TRUE(session);
    // Record 4 ends a stretch (its SpO2 the marker) and record 5 is its own,
    // with nothing in it: five seconds of vitals, the fifth with a pulse only.
    ASSERT_EQ(session->vitals.size(), 5u);
    EXPECT_FALSE(session->vitals[4].spo2.has_value());
}
