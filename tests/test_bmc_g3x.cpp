#ifdef CPAPDASH_WITH_BMC

// BMC / React Health Luna G3, the newer card layout (G3X), on synthetic cards
// built here in code to the layout docs/BMC_FORMAT.md gives ("The G3X layout"),
// with an invented serial and invented dates. Offsets are written out here, not
// taken from the header, so a test pins the document and not the code.

#include <gtest/gtest.h>

#include "cpapdash/parser/BmcParser.h"
#include "cpapdash/parser/ISessionParser.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <functional>
#include <map>
#include <string>
#include <vector>

using namespace cpapdash::parser;
namespace fs = std::filesystem;

namespace {

const std::string kSerial = "X0011223344";  // invented, eleven characters

// Document offsets (bytes).
constexpr size_t kRec = 2048;
constexpr size_t kOffTotalFlow = 386, kOffPressure = 586, kOffLeak = 1322, kOffVt = 1324,
                 kOffMv = 1326, kOffRr = 1328, kOffPatientFlow = 1390, kOffSetAboveMin = 1674,
                 kOffSet = 1900;

void put16(std::vector<uint8_t>& b, size_t off, uint16_t v) {
    b[off] = static_cast<uint8_t>(v & 0xFF);
    b[off + 1] = static_cast<uint8_t>(v >> 8);
}
void put32(std::vector<uint8_t>& b, size_t off, uint32_t v) {
    for (int i = 0; i < 4; ++i) b[off + i] = static_cast<uint8_t>((v >> (8 * i)) & 0xFF);
}

// Civil seconds back to a date, written independently of the parser.
void civil(BmcCivilSeconds c, int& y, int& mo, int& d, int& h, int& mi, int& s) {
    int64_t day = c / 86400, tod = c % 86400;
    day += 719468;
    const int64_t era = day / 146097;
    const unsigned doe = static_cast<unsigned>(day - era * 146097);
    const unsigned yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
    const unsigned doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
    const unsigned mp = (5 * doy + 2) / 153;
    d = static_cast<int>(doy - (153 * mp + 2) / 5 + 1);
    mo = static_cast<int>(mp < 10 ? mp + 3 : mp - 9);
    y = static_cast<int>(yoe + era * 400 + (mo <= 2));
    h = static_cast<int>(tod / 3600);
    mi = static_cast<int>((tod % 3600) / 60);
    s = static_cast<int>(tod % 60);
}

void putStamp(std::vector<uint8_t>& b, size_t off, BmcCivilSeconds c) {
    int y, mo, d, h, mi, s;
    civil(c, y, mo, d, h, mi, s);
    b[off] = static_cast<uint8_t>(y - 1900);
    b[off + 1] = static_cast<uint8_t>(mo);
    b[off + 2] = static_cast<uint8_t>(d);
    b[off + 3] = static_cast<uint8_t>(h);
    b[off + 4] = static_cast<uint8_t>(mi);
    b[off + 5] = static_cast<uint8_t>(s);
}

BmcCivilSeconds at(int y, int mo, int d, int h, int mi, int s) {
    return *bmcCivilSeconds(y, mo, d, h, mi, s);
}

const BmcCivilSeconds kEvening = at(2031, 3, 14, 23, 0, 0);  // invented

struct Rec {
    BmcCivilSeconds stamp = 0;
    uint16_t millis = 0;
    uint16_t session = 5;
    std::function<int16_t(int)> pf = [](int) { return int16_t(0); };  // sample -> code
    std::function<int16_t(int)> p = [](int) { return int16_t(1000); };
    int16_t tf = 250;          // 25.0 L/min every sample
    uint16_t leak = 40;        // 4.0 L/min
    uint16_t vt = 450, mv = 65, rr = 14;
    uint16_t set = 1000, set_above_min = 300;  // 10.00 set, minimum 7.00
};

std::vector<uint8_t> record(const Rec& r) {
    std::vector<uint8_t> b(kRec, 0);
    put16(b, 0, 0xAAAD);
    put16(b, 2, r.session);
    putStamp(b, 4, r.stamp);
    put16(b, 10, r.millis);
    for (int i = 0; i < 50; ++i) {
        // Each sample twice in the 100-word blocks.
        for (int k = 0; k < 2; ++k) {
            put16(b, kOffTotalFlow + 4 * i + 2 * k, static_cast<uint16_t>(r.tf));
            put16(b, kOffPressure + 4 * i + 2 * k, static_cast<uint16_t>(r.p(i)));
            put16(b, kOffPatientFlow + 4 * i + 2 * k, static_cast<uint16_t>(r.pf(i)));
        }
    }
    put16(b, kOffLeak, r.leak);
    put16(b, kOffVt, r.vt);
    put16(b, kOffMv, r.mv);
    put16(b, kOffRr, r.rr);
    for (int k = 0; k < 5; ++k) put16(b, kOffSetAboveMin + 2 * k, r.set_above_min);
    put16(b, kOffSet, r.set);
    put16(b, kOffSet + 2, r.set);
    return b;
}

// Breathing: 4 s breaths, 1.6 s inspiration of `insp` codes, 2.4 s expiration
// of insp x 40 / 60, so volumes balance. `pause` seconds (from, to) breathe not.
int16_t breath(long n, int insp = 300) {
    const double pi = std::acos(-1.0);
    const long ph = n % 200;  // 200 samples = 4 s at 50 Hz
    if (ph < 80) return static_cast<int16_t>(std::lround(insp * std::sin(pi * ph / 80.0)));
    return static_cast<int16_t>(std::lround(-insp * 80.0 / 120.0 * std::sin(pi * (ph - 80) / 120.0)));
}

std::vector<uint8_t> run(BmcCivilSeconds start, int seconds, uint16_t session = 5,
                         std::function<void(Rec&, int)> tweak = nullptr) {
    std::vector<uint8_t> out;
    for (int s = 0; s < seconds; ++s) {
        Rec r;
        r.stamp = start + s;
        r.session = session;
        r.pf = [s](int i) { return breath(s * 50L + i); };
        if (tweak) tweak(r, s);
        const auto b = record(r);
        out.insert(out.end(), b.begin(), b.end());
    }
    return out;
}

struct Ev {
    uint16_t session;
    uint8_t type;
    BmcCivilSeconds onset;
    uint16_t millis;
    uint32_t duration_ms;
};

std::vector<uint8_t> evtFile(const std::vector<Ev>& events) {
    std::vector<uint8_t> out;
    for (const auto& e : events) {
        std::vector<uint8_t> r(32, 0);
        put16(r, 0, 0xAAAE);
        put16(r, 2, e.session);
        std::fill(r.begin() + 4, r.begin() + 16, 0xFF);
        r[16] = e.type;
        putStamp(r, 20, e.onset);
        put16(r, 26, e.millis);
        put32(r, 28, e.duration_ms);
        out.insert(out.end(), r.begin(), r.end());
    }
    out.insert(out.end(), 64, 0xFF);  // unwritten slots
    return out;
}

struct Day {
    uint16_t session;
    BmcCivilSeconds noon;
    uint32_t blower, mask;
    uint16_t runs, ahi_x10;
};

std::vector<uint8_t> idxFile(const std::vector<Day>& days) {
    std::vector<uint8_t> out(2048, 0x20);  // header, not read
    for (const auto& d : days) {
        std::vector<uint8_t> b(2048, 0);
        put16(b, 0, 0xAAAA);
        put16(b, 2, d.session);
        int y, mo, dd, h, mi, s;
        civil(d.noon, y, mo, dd, h, mi, s);
        b[8] = static_cast<uint8_t>(y - 1900);
        b[9] = static_cast<uint8_t>(mo);
        b[10] = static_cast<uint8_t>(dd);
        b[11] = 12;
        b[0x80] = 'I';
        b[0x81] = 'T';
        put32(b, 0x94, d.blower);
        put32(b, 0x98, d.mask);
        put16(b, 0xA4, d.runs);
        put16(b, 0xD0 + 20, d.ahi_x10);
        out.insert(out.end(), b.begin(), b.end());
    }
    return out;
}

std::vector<uint8_t> cat(std::vector<uint8_t> a, const std::vector<uint8_t>& b) {
    a.insert(a.end(), b.begin(), b.end());
    return a;
}

std::unique_ptr<ParsedSession> only(const BmcCard& card, BmcNotes* notes = nullptr) {
    EXPECT_EQ(card.sessions.size(), 1u);
    return BmcParser::sessionFromCard(card, card.sessions.at(0), "dev", "Luna", notes);
}

}  // namespace

// ── detection and layout ─────────────────────────────────────────────────────

TEST(BmcG3xDetect, AnElevenCharacterSerialWithItsEventsOrIndexIsABmcCard) {
    EXPECT_EQ(detectManufacturer(std::vector<std::string>{kSerial + ".000", kSerial + ".evt"}),
              DeviceManufacturer::BMC);
    EXPECT_EQ(detectManufacturer(std::vector<std::string>{"card/" + kSerial + ".045",
                                                          "card/" + kSerial + ".set"}),
              DeviceManufacturer::BMC);
    EXPECT_EQ(detectManufacturer(std::vector<std::string>{kSerial + ".001", kSerial + ".IDX"}),
              DeviceManufacturer::BMC);
}

TEST(BmcG3xDetect, NumberedFilesAloneOrUnrelatedNamesAreNot) {
    EXPECT_NE(detectManufacturer(std::vector<std::string>{kSerial + ".000", kSerial + ".001"}),
              DeviceManufacturer::BMC);
    EXPECT_NE(detectManufacturer(std::vector<std::string>{"X0011223344.000", "X0099887766.evt"}),
              DeviceManufacturer::BMC)
        << "the two files must share their serial";
    EXPECT_NE(detectManufacturer(std::vector<std::string>{"SETTINGS.000", "SETTINGS.set"}),
              DeviceManufacturer::BMC)
        << "a stem with too few digits is no serial";
}

TEST(BmcG3xDetect, APhilipsCardStaysPhilips) {
    EXPECT_EQ(detectManufacturer(std::vector<std::string>{"PROP.TXT", kSerial + ".000",
                                                          kSerial + ".evt"}),
              DeviceManufacturer::PHILIPS);
}

TEST(BmcG3xLayout, TheFirstRecordsSyncChoosesTheReader) {
    const auto g3x = run(kEvening, 3);
    EXPECT_EQ(bmcRecordBytes(g3x.data(), g3x.size()), 2048u);
    EXPECT_EQ(*bmcRecordStamp(g3x.data(), 2048), kEvening);
    EXPECT_EQ(buildBmcCard(kSerial, {g3x}, {}).layout, BmcLayout::G3X);

    std::vector<uint8_t> legacy(256, 0);
    legacy[0] = legacy[1] = 0xAA;
    EXPECT_EQ(bmcRecordBytes(legacy.data(), legacy.size()), 256u);
    EXPECT_FALSE(bmcRecordStamp(legacy.data(), 256)) << "no real stamp in it";
    EXPECT_EQ(buildBmcCard("11002233", {legacy}, {}).layout, BmcLayout::Legacy);
}

TEST(BmcG3xRecord, EveryFieldIsReadWhereTheDocumentPutsIt) {
    Rec r;
    r.stamp = kEvening;
    r.millis = 935;
    r.session = 41;
    r.pf = [](int i) { return int16_t(i - 25); };
    r.p = [](int i) { return int16_t(900 + i); };
    r.tf = -16;
    r.leak = 83;
    r.vt = 435;
    r.mv = 71;
    r.rr = 13;
    r.set = 1250;
    r.set_above_min = 0;
    const auto rec = decodeBmcG3xRecord(record(r).data());
    ASSERT_TRUE(rec);
    EXPECT_EQ(rec->stamp, kEvening);
    EXPECT_EQ(rec->millis, 935);
    EXPECT_EQ(rec->session_number, 41);
    EXPECT_EQ(rec->patient_flow[0], -25);
    EXPECT_EQ(rec->patient_flow[49], 24);
    EXPECT_EQ(rec->pressure[10], 910);
    EXPECT_EQ(rec->total_flow_sum, -16 * 50) << "a signed channel";
    EXPECT_EQ(rec->leak, 83);
    EXPECT_EQ(rec->tidal_volume, 435);
    EXPECT_EQ(rec->minute_vent, 71);
    EXPECT_EQ(rec->resp_rate, 13);
    EXPECT_EQ(rec->set_pressure, 1250);
}

TEST(BmcG3xRecord, AWrongSyncAFalseDateOrMillisOver999AreRefused) {
    Rec r;
    r.stamp = kEvening;
    auto b = record(r);
    b[0] = 0xAA;  // 0xAAAA: the legacy sync
    EXPECT_FALSE(decodeBmcG3xRecord(b.data()));
    b = record(r);
    b[5] = 13;  // month 13
    EXPECT_FALSE(decodeBmcG3xRecord(b.data()));
    b = record(r);
    put16(b, 10, 1000);
    EXPECT_FALSE(decodeBmcG3xRecord(b.data()));

    const auto card = buildBmcCard(kSerial, {cat(run(kEvening, 2), b)}, {});
    EXPECT_EQ(card.notes.packets, 3);
    EXPECT_EQ(card.notes.refused_packets, 1);
    EXPECT_EQ(card.g3x.size(), 2u);
}

// ── order and sessions ───────────────────────────────────────────────────────

TEST(BmcG3xSessions, FilesAreOneStreamAndRecordsAreSortedByStampAndMillis) {
    // One run split over two files, written with one record out of order.
    auto a = run(kEvening, 10);
    auto b = run(kEvening + 10, 10);
    std::swap_ranges(b.begin(), b.begin() + kRec, b.begin() + kRec);  // its first two records
    const auto card = buildBmcCard(kSerial, {a, b}, {});
    EXPECT_TRUE(card.notes.out_of_order);
    ASSERT_EQ(card.sessions.size(), 1u);
    EXPECT_EQ(card.sessions[0].seconds, 20);
    for (size_t i = 1; i < card.g3x.size(); ++i) EXPECT_LT(card.g3x[i - 1].stamp, card.g3x[i].stamp);
}

TEST(BmcG3xSessions, TwoRecordsInOneSecondAreBothKeptByTheirMillis) {
    // The seconds step +2 then +0; the milliseconds put them in order.
    auto recs = run(kEvening, 4, 5, [](Rec& r, int s) {
        if (s == 1) r.stamp = r.stamp + 1, r.millis = 71;  // :02.071
        if (s == 2) r.millis = 935;                          // :02.935
    });
    const auto card = buildBmcCard(kSerial, {recs}, {});
    ASSERT_EQ(card.g3x.size(), 4u);
    EXPECT_EQ(card.notes.duplicate_seconds, 0);
    EXPECT_EQ(card.g3x[1].millis, 71);
    EXPECT_EQ(card.g3x[2].millis, 935);
}

TEST(BmcG3xSessions, AnIdenticalStampIsADuplicate) {
    const auto one = run(kEvening, 3);
    const auto card = buildBmcCard(kSerial, {one, run(kEvening + 1, 1)}, {});
    EXPECT_EQ(card.notes.duplicate_seconds, 1);
    EXPECT_EQ(card.g3x.size(), 3u);
}

TEST(BmcG3xSessions, AHoleIsNotANewRunButAMinuteGapIs) {
    const auto card = buildBmcCard(
        kSerial, {cat(cat(run(kEvening, 30), run(kEvening + 34, 30)), run(kEvening + 64 + 61, 30))},
        {});
    ASSERT_EQ(card.sessions.size(), 2u);
    EXPECT_EQ(card.sessions[0].seconds, 60) << "a 4 s hole is missing seconds, not a new run";
    EXPECT_EQ(card.sessions[1].seconds, 30);
}

TEST(BmcG3xSessions, TheTherapyDayTurnsAtNoonEvenWithTheBlowerRunning) {
    const BmcCivilSeconds before_noon = at(2031, 3, 15, 11, 59, 30);
    auto recs = run(before_noon, 60, 7, [](Rec& r, int s) {
        if (s >= 30) r.session = 8;  // the machine's counter at 12:00:00
    });
    const auto card = buildBmcCard(kSerial, {recs}, {});
    ASSERT_EQ(card.sessions.size(), 2u);
    EXPECT_EQ(card.sessions[0].session_number, 7);
    EXPECT_EQ(card.sessions[1].session_number, 8);
    EXPECT_NE(bmcSleepDayNoon(card.sessions[0].start), bmcSleepDayNoon(card.sessions[1].start));
}

// ── events ───────────────────────────────────────────────────────────────────

TEST(BmcG3xEvents, TheFiveAhiTypesAreEmittedAndTheRestCounted) {
    const auto data = run(kEvening, 1800);
    // Written as each event ends, so not in onset order.
    const auto evt = evtFile({
        {5, 7, kEvening + 600, 250, 13400},   // obstructive hypopnea
        {5, 3, kEvening + 100, 0, 12400},     // obstructive apnea
        {5, 8, kEvening + 700, 0, 12300},     // central hypopnea
        {5, 4, kEvening + 300, 500, 14300},   // clear-airway apnea
        {5, 2, kEvening + 500, 0, 12400},     // apnea, not classified
        {5, 10, kEvening + 800, 0, 14300},    // outside the AHI
        {5, 67, kEvening + 10, 0, 420000},    // a span
        {5, 12, kEvening + 20, 0, 400},       // breath marker
        {5, 66, kEvening + 30, 0, 0x04B00000},
        {5, 64, kEvening - 2, 0, 0},
    });
    const auto card = buildBmcCard(kSerial, {data}, evt);
    BmcNotes notes;
    const auto s = only(card, &notes);
    ASSERT_EQ(s->events.size(), 5u);
    EXPECT_EQ(s->events[0].event_type, EventType::OBSTRUCTIVE);
    EXPECT_EQ(s->events[1].event_type, EventType::CLEAR_AIRWAY);
    EXPECT_EQ(s->events[2].event_type, EventType::APNEA);
    EXPECT_EQ(s->events[3].event_type, EventType::HYPOPNEA);
    EXPECT_EQ(*s->events[3].details, "obstructive hypopnea");
    EXPECT_EQ(*s->events[4].details, "central hypopnea");
    EXPECT_DOUBLE_EQ(s->events[0].duration_seconds, 12.4);
    EXPECT_EQ(s->events[1].timestamp, bmcToTimePoint(kEvening + 300) + std::chrono::milliseconds(500));
    EXPECT_EQ(notes.events_emitted, 5);
    EXPECT_EQ(notes.span_types.at(10), 1);
    EXPECT_EQ(notes.span_types.at(67), 1);
    EXPECT_EQ(notes.span_types.at(12), 1);
    EXPECT_EQ(notes.span_types.at(66), 1);
    EXPECT_EQ(notes.span_types.at(64), 1) << "a blower start 2 s before the first record";

    const auto& m = *s->metrics;
    EXPECT_EQ(m.index_kind, SessionMetrics::IndexKind::AHI);
    EXPECT_EQ(m.obstructive_apneas, 1);
    EXPECT_EQ(m.clear_airway_apneas, 1);
    EXPECT_EQ(m.unclassified_apneas, 1);
    EXPECT_EQ(m.hypopneas, 2);
    EXPECT_NEAR(m.ahi, 10.0, 1e-9) << "5 events in half an hour";
}

TEST(BmcG3xEvents, AnEventBegunBeforeNoonUnderTheNewDaysNumberCountsInTheNewDay) {
    const BmcCivilSeconds noon = at(2031, 3, 15, 12, 0, 0);
    auto recs = run(noon - 600, 1200, 7, [](Rec& r, int s) {
        if (s >= 600) r.session = 8;
    });
    const auto evt = evtFile({
        {8, 4, noon - 9, 0, 16000},   // 9 s before the turnover, the new number
        {7, 3, noon - 60, 0, 12000},  // the old day's own
    });
    const auto card = buildBmcCard(kSerial, {recs}, evt);
    ASSERT_EQ(card.sessions.size(), 2u);
    const auto old_day = BmcParser::sessionFromCard(card, card.sessions[0], "d", "n");
    const auto new_day = BmcParser::sessionFromCard(card, card.sessions[1], "d", "n");
    ASSERT_EQ(old_day->events.size(), 1u);
    EXPECT_EQ(old_day->events[0].event_type, EventType::OBSTRUCTIVE);
    ASSERT_EQ(new_day->events.size(), 1u);
    EXPECT_EQ(new_day->events[0].event_type, EventType::CLEAR_AIRWAY);
}

TEST(BmcG3xEvents, AnApneaInNoSessionIsCountedNotPlaced) {
    const auto card = buildBmcCard(kSerial, {run(kEvening, 600)},
                                   evtFile({{5, 3, kEvening + 3600, 0, 12000}}));
    EXPECT_EQ(card.notes.events_outside_session, 1);
    EXPECT_TRUE(only(card)->events.empty());
}

TEST(BmcG3xEvents, FillIsNotABrokenRecordButGarbageIs) {
    auto evt = evtFile({{5, 3, kEvening, 0, 12000}});
    std::vector<uint8_t> junk(32, 0x11);
    evt.insert(evt.end(), junk.begin(), junk.end());
    int refused = 0;
    EXPECT_EQ(decodeBmcG3xEvents(evt.data(), evt.size(), &refused).size(), 1u);
    EXPECT_EQ(refused, 1);
}

// ── the .idx: mask-on time and summary-only days ─────────────────────────────

TEST(BmcG3xIndex, TherapyTimeIsTheMachinesMaskOnTimeSharedAcrossTheDay) {
    const BmcCivilSeconds noon = at(2031, 3, 14, 12, 0, 0);
    // Two runs of the same day: 1800 s and 1200 s of records.
    const auto data = cat(run(kEvening, 1800), run(kEvening + 3600, 1200));
    const auto evt = evtFile({{5, 3, kEvening + 100, 0, 12000}, {5, 8, kEvening + 3700, 0, 12000}});
    // The machine: 3000 s blower on, 2250 s mask on.
    const auto idx = idxFile({{5, noon, 3000, 2250, 2, 32}, {4, noon - 86400, 0, 0, 0, 0}});
    const auto card = buildBmcCard(kSerial, {data}, evt, idx);
    ASSERT_EQ(card.days.size(), 1u) << "a day with no use is not a summary";
    EXPECT_EQ(card.days[0].data_seconds, 3000);
    EXPECT_FALSE(card.days[0].summary_only);
    EXPECT_EQ(card.days[0].ahi_x10, 32);
    ASSERT_EQ(card.sessions.size(), 2u);
    EXPECT_EQ(card.sessions[0].mask_off_seconds + card.sessions[1].mask_off_seconds, 750);
    EXPECT_EQ(card.sessions[0].mask_off_seconds, 450) << "in proportion to length";

    int therapy = 0, events = 0;
    for (const auto& span : card.sessions) {
        const auto s = BmcParser::sessionFromCard(card, span, "d", "n");
        therapy += *s->duration_seconds;
        events += static_cast<int>(s->events.size());
        EXPECT_EQ(s->data_records, span.seconds);
    }
    EXPECT_EQ(therapy, 2250);
    EXPECT_NEAR(events * 3600.0 / therapy, 3.2, 1e-9) << "the machine's own AHI";
}

TEST(BmcG3xIndex, ADayTheCardHasAlmostNoDataForIsSummaryOnlyAndNeverTherapy) {
    const BmcCivilSeconds noon = at(2031, 3, 14, 12, 0, 0);
    const auto idx = idxFile({{5, noon, 27576, 27576, 1, 132}});
    const auto card = buildBmcCard(kSerial, {run(kEvening, 82)}, {}, idx);
    ASSERT_EQ(card.days.size(), 1u);
    EXPECT_TRUE(card.days[0].summary_only);
    EXPECT_EQ(card.notes.summary_only_days, 1);
    const auto s = only(card);
    EXPECT_EQ(*s->duration_seconds, 82) << "what the card holds, nothing made up";
    EXPECT_EQ(s->metrics->ahi, 0);
}

TEST(BmcG3xIndex, WithoutAnIndexTherapyTimeIsBlowerOnTime) {
    const auto card = buildBmcCard(kSerial, {run(kEvening, 600)}, {});
    EXPECT_TRUE(card.days.empty());
    EXPECT_EQ(*only(card)->duration_seconds, 600);
}

TEST(BmcG3xIndex, ALegacyCardIgnoresAnIndex) {
    std::vector<uint8_t> legacy(256, 0);
    auto card = buildBmcCard("11002233", {legacy}, {}, idxFile({{5, kEvening, 10, 5, 1, 0}}));
    EXPECT_EQ(card.layout, BmcLayout::Legacy);
    EXPECT_TRUE(card.days.empty());
}

// ── what is reported per minute ──────────────────────────────────────────────

TEST(BmcG3xMinutes, UnitsAreTheOnesTheFormatDocumentNames) {
    const auto card = buildBmcCard(kSerial, {run(kEvening, 300)}, {});
    const auto s = only(card);
    ASSERT_EQ(s->breathing_summary.size(), 5u);
    const auto& row = s->breathing_summary[2];
    EXPECT_TRUE(row.flow_measured);
    EXPECT_NEAR(row.max_flow_rate, 30.0, 0.1) << "300 codes, 0.1 L/min each";
    EXPECT_NEAR(row.avg_flow_rate, 0.0, 0.2);
    EXPECT_TRUE(row.pressure_measured);
    EXPECT_NEAR(row.avg_pressure, 10.0, 1e-9) << "1000 codes, 0.01 cmH2O each";
    EXPECT_NEAR(*row.total_leak, 25.0, 1e-9) << "total flow, zero at 0";
    EXPECT_NEAR(*row.leak_rate, 4.0, 1e-9);
    EXPECT_NEAR(*row.tidal_volume, 450, 1e-9);
    EXPECT_NEAR(*row.minute_ventilation, 6.5, 1e-9);
    EXPECT_NEAR(*row.respiratory_rate, 14, 1e-9);
    EXPECT_NEAR(*row.therapy_pressure, 10.0, 1e-9);
    EXPECT_FALSE(row.epr_pressure) << "exhalation relief is not read";
    EXPECT_FALSE(row.flow_limitation);
    ASSERT_TRUE(s->settings);
    EXPECT_NEAR(*s->settings->min_pressure, 7.0, 1e-9);
    // 4 s breaths: 15 a minute found in the flow.
    EXPECT_NEAR(*row.ie_ratio, 1.6 / 2.4, 0.05);
    EXPECT_GE(s->breaths.size(), 70u);
    EXPECT_NEAR(s->breaths[10].inspiratory_time, 1.6, 0.1);
    EXPECT_NEAR(*s->metrics->avg_therapy_pressure, 10.0, 1e-9);
    EXPECT_EQ(s->native_samples.leak.size(), 300u);
}

TEST(BmcG3xMinutes, ZeroInTheBreathWordsIsNoReadingNeverAValue) {
    const auto card = buildBmcCard(kSerial, {run(kEvening, 120, 5, [](Rec& r, int) {
                                       r.vt = r.mv = r.rr = 0;
                                       r.set = 0;
                                   })},
                                   {});
    const auto s = only(card);
    for (const auto& row : s->breathing_summary) {
        EXPECT_FALSE(row.tidal_volume);
        EXPECT_FALSE(row.minute_ventilation);
        EXPECT_FALSE(row.respiratory_rate);
        EXPECT_FALSE(row.therapy_pressure);
    }
    EXPECT_FALSE(s->settings);
}

TEST(BmcG3xMinutes, ASecondOfPressureAllZeroIsNoPressureReading) {
    const auto card = buildBmcCard(kSerial, {run(kEvening, 120, 5, [](Rec& r, int s) {
                                       if (s >= 60) r.p = [](int) { return int16_t(0); };
                                   })},
                                   {});
    const auto s = only(card);
    ASSERT_EQ(s->breathing_summary.size(), 2u);
    EXPECT_TRUE(s->breathing_summary[0].pressure_measured);
    EXPECT_FALSE(s->breathing_summary[1].pressure_measured);
    EXPECT_TRUE(s->breathing_summary[1].flow_measured);
}

TEST(BmcG3xMinutes, NoBreathIsCarriedAcrossSecondsTheCardDoesNotHave) {
    // A minute of breathing, then a minute with only every third second present.
    std::vector<uint8_t> data = run(kEvening, 60);
    for (int s = 60; s < 120; s += 3) data = cat(data, run(kEvening + s, 1));
    const auto card = buildBmcCard(kSerial, {data}, {});
    const auto s = only(card);
    ASSERT_EQ(s->breathing_summary.size(), 2u);
    EXPECT_TRUE(s->breathing_summary[1].flow_measured)
        << "every sample of a second that IS on the card counts";
    // ...but no breath is carried across the missing seconds.
    for (const auto& b : s->breaths)
        EXPECT_LT(b.onset, bmcToTimePoint(kEvening + 60)) << "no breath over holes";
}

// ── waveform, flow apneas, folders and buffers ───────────────────────────────

TEST(BmcG3xWaveform, The50HzSamplesCalibratedAndPlacedByTheirMillis) {
    auto data = run(kEvening, 10, 5, [](Rec& r, int s) {
        if (s == 5) r.millis = 500;  // half a second late
    });
    const auto card = buildBmcCard(kSerial, {data}, {});
    const auto w = BmcParser::waveform(card, kEvening, kEvening + 10);
    EXPECT_EQ(w.sample_rate, 50);
    ASSERT_EQ(w.flow.size(), 500u);
    ASSERT_EQ(w.pressure.size(), 500u);
    EXPECT_NEAR(w.flow[20], breath(20) * 0.1, 1e-9);
    EXPECT_NEAR(w.pressure[20], 10.0, 1e-9);
    // Second 5's first sample lands 25 samples in.
    EXPECT_NEAR(w.flow[5 * 50 + 25], breath(5 * 50L) * 0.1, 1e-9);
    const auto outside = BmcParser::waveform(card, kEvening + 100, kEvening + 101);
    EXPECT_TRUE(std::all_of(outside.flow.begin(), outside.flow.end(),
                            [](double v) { return std::isnan(v); }));
}

TEST(BmcG3xFlowApneas, APauseInThePatientFlowIsAnApnea) {
    const auto data = run(kEvening, 600, 5, [](Rec& r, int s) {
        if (s >= 300 && s < 320) r.pf = [](int) { return int16_t(0); };
    });
    const auto card = buildBmcCard(kSerial, {data}, {});
    const auto found = BmcParser::flowApneas(card, card.sessions[0]);
    ASSERT_EQ(found.size(), 1u);
    EXPECT_EQ(found[0].source, EventSource::Computed);
    const auto off = std::chrono::duration<double>(found[0].timestamp - bmcToTimePoint(kEvening)).count();
    EXPECT_NEAR(off, 300, 4);

    BmcParser p;
    p.setFlowApneas(true);
    std::map<std::string, std::pair<const uint8_t*, size_t>> bufs{
        {kSerial + ".000", {data.data(), data.size()}}};
    const auto s = p.parseSessionFromBuffers(bufs, "d", "n");
    ASSERT_TRUE(s);
    EXPECT_EQ(s->computed_events.size(), 1u);
    EXPECT_TRUE(s->events.empty()) << "ours are never the machine's";
}

class BmcG3xDir : public ::testing::Test {
protected:
    fs::path dir_;
    void SetUp() override {
        dir_ = fs::temp_directory_path() /
               ("bmc_g3x_test_" + std::to_string(::testing::UnitTest::GetInstance()->random_seed()) +
                "_" + ::testing::UnitTest::GetInstance()->current_test_info()->name());
        fs::remove_all(dir_);
        fs::create_directories(dir_);
    }
    void TearDown() override { fs::remove_all(dir_); }
    void write(const std::string& name, const std::vector<uint8_t>& bytes) {
        std::ofstream(dir_ / name, std::ios::binary)
            .write(reinterpret_cast<const char*>(bytes.data()),
                   static_cast<std::streamsize>(bytes.size()));
    }
};

TEST_F(BmcG3xDir, AFolderWithNoUsrReadsItsDataEventsAndIndex) {
    const BmcCivilSeconds noon = at(2031, 3, 14, 12, 0, 0);
    write(kSerial + ".000", run(kEvening, 1800));
    write(kSerial + ".001", run(kEvening + 1800, 1800));
    write(kSerial + ".evt", evtFile({{5, 3, kEvening + 2000, 0, 12000}}));
    write(kSerial + ".idx", idxFile({{5, noon, 3600, 2700, 1, 13}}));
    EXPECT_EQ(detectManufacturer(dir_.string()), DeviceManufacturer::BMC);

    const auto card = BmcParser::readCard(dir_.string());
    ASSERT_TRUE(card);
    EXPECT_EQ(card->layout, BmcLayout::G3X);
    EXPECT_EQ(card->serial, kSerial);
    ASSERT_EQ(card->sessions.size(), 1u);
    EXPECT_EQ(card->sessions[0].seconds, 3600) << "the two files are one stream";
    EXPECT_EQ(card->sessions[0].mask_off_seconds, 900);

    auto parser = createParser(dir_.string());
    ASSERT_TRUE(parser);
    const auto s = parser->parseSession(dir_.string(), "d", "n");
    ASSERT_TRUE(s);
    EXPECT_EQ(*s->duration_seconds, 2700);
    EXPECT_EQ(s->events.size(), 1u);
    EXPECT_EQ(BmcParser::listSessions(dir_.string()).size(), 1u);
}

TEST_F(BmcG3xDir, DataWithOnlyItsSettingsFileBesideItIsACardToo) {
    write(kSerial + ".045", run(kEvening, 120));
    write(kSerial + ".set", std::vector<uint8_t>(1536, 0));
    const auto card = BmcParser::readCard(dir_.string());
    ASSERT_TRUE(card);
    EXPECT_EQ(card->sessions.size(), 1u);
    EXPECT_TRUE(card->g3x_events.empty());
}

TEST_F(BmcG3xDir, DataWithNothingBesideItIsNotACard) {
    write(kSerial + ".000", run(kEvening, 120));
    EXPECT_FALSE(BmcParser::readCard(dir_.string()));
}

TEST(BmcG3xBuffers, BuffersReadTheSameAsAFolderIndexIncluded) {
    const BmcCivilSeconds noon = at(2031, 3, 14, 12, 0, 0);
    const auto a = run(kEvening, 600), b = run(kEvening + 2 * 3600, 600);
    const auto evt = evtFile({{5, 4, kEvening + 2 * 3600 + 30, 0, 15000}});
    const auto idx = idxFile({{5, noon, 1200, 900, 2, 40}});
    std::map<std::string, std::pair<const uint8_t*, size_t>> bufs{
        {kSerial + ".000", {a.data(), a.size()}},
        {kSerial + ".001", {b.data(), b.size()}},
        {kSerial + ".evt", {evt.data(), evt.size()}},
        {kSerial + ".idx", {idx.data(), idx.size()}},
    };
    BmcParser p;
    const auto latest = p.parseSessionFromBuffers(bufs, "d", "n");
    ASSERT_TRUE(latest);
    EXPECT_EQ(*latest->duration_seconds, 450);
    EXPECT_EQ(latest->events.size(), 1u);
    EXPECT_EQ(p.lastNotes().layout, BmcLayout::G3X);
    EXPECT_EQ(p.lastNotes().sessions, 2);

    const auto first = p.parseSessionFromBuffers(bufs, "d", "n", "20310314_230500");
    ASSERT_TRUE(first);
    EXPECT_EQ(first->session_start, bmcToTimePoint(kEvening));
    EXPECT_TRUE(first->events.empty());
}

#endif  // CPAPDASH_WITH_BMC
