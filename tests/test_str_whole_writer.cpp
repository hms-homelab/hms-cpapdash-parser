// A whole STR built for a machine whose own STR was never received, from what
// is held of its nights. These tests prove the file is one this
// library's own STR reader takes back as an AirSense 10's: the size its layout
// gives, the nights' figures read back, the days without a night read as no
// therapy, each record's Date and Crc16 as the machine writes them, and a
// one-record STR is a valid STR. Every number here is made up.
#include <gtest/gtest.h>

#include "cpapdash/parser/EDFFile.h"
#include "cpapdash/parser/EDFParser.h"
#include "cpapdash/parser/EDFWriter.h"

#include <chrono>
#include <cstdint>
#include <ctime>
#include <string>
#include <vector>

using namespace cpapdash::parser;

namespace {

constexpr size_t kHeader = 256 * 82;   // 81 signals
constexpr size_t kRecord = 198;        // 99 two-byte samples a day

long long dayOf(int y, int m, int d) {
    std::tm t{};
    t.tm_year = y - 1900;
    t.tm_mon  = m - 1;
    t.tm_mday = d;
    t.tm_hour = 12;
    return static_cast<long long>(timegm(&t) / 86400);
}

uint16_t crc16(const uint8_t* p, size_t n) {
    uint16_t c = 0xFFFF;
    for (size_t i = 0; i < n; i++) {
        c = static_cast<uint16_t>(c ^ (static_cast<uint16_t>(p[i]) << 8));
        for (int b = 0; b < 8; b++)
            c = static_cast<uint16_t>((c & 0x8000) ? ((c << 1) ^ 0x1021) : (c << 1));
    }
    return c;
}

int16_t i16(const std::vector<uint8_t>& b, size_t at) {
    return static_cast<int16_t>(b[at] | (b[at + 1] << 8));
}

ResMedSTRFile threeDays() {
    ResMedSTRFile f;
    f.serial    = "23999999456";
    f.first_day = dayOf(2026, 12, 14);
    f.last_day  = dayOf(2026, 12, 16);
    ResMedSTRDay a;
    a.day = f.first_day;
    a.values.values   = {{"Duration", 420}, {"AHI", 3.5}, {"Leak.95", 0.4}, {"MaskPress.95", 11.2}};
    a.values.sessions = {{600, 1020}};
    ResMedSTRDay c;
    c.day = f.last_day;
    c.values.values   = {{"Duration", 300}, {"AHI", 1.2}};
    c.values.sessions = {{660, 760}, {780, 980}};
    f.days = {c, a};   // any order
    return f;
}

}  // namespace

TEST(StrWholeWriter, AnAirSense10StrOfItsLayoutAndSize) {
    const auto str = writeResMedAirSense10STR(threeDays());
    ASSERT_EQ(str.size(), kHeader + 3 * kRecord);
    EDFFile edf;
    ASSERT_TRUE(edf.open(str.data(), str.size()));
    EXPECT_EQ(edf.signals.size(), 81u);
    EXPECT_EQ(edf.actual_records, 3);
    EXPECT_NE(std::string(str.begin() + 88, str.begin() + 168).find("SRN=23999999456"), std::string::npos);
    EXPECT_NE(std::string(str.begin() + 88, str.begin() + 168).find("MID=36"), std::string::npos);
    EXPECT_EQ(std::string(str.begin() + 168, str.begin() + 184), "14.12.2612.00.00");
}

TEST(StrWholeWriter, TheNightsReadBackAndTheDayBetweenIsNoTherapy) {
    const auto str = writeResMedAirSense10STR(threeDays());
    const auto recs = EDFParser::parseSTRFromBuffer(str.data(), str.size(), "dev");
    ASSERT_EQ(recs.size(), 2u) << "the day without a night is not a therapy day";
    EXPECT_DOUBLE_EQ(recs[0].duration_minutes, 420);
    EXPECT_NEAR(recs[0].ahi, 3.5, 0.05);
    EXPECT_NEAR(recs[0].leak_95, 0.4 * 60, 1.3) << "L/s on the card, L/min read";
    EXPECT_NEAR(recs[0].mask_press_95, 11.2, 0.05);
    ASSERT_EQ(recs[0].mask_pairs.size(), 1u);
    EXPECT_EQ(std::chrono::duration_cast<std::chrono::minutes>(recs[0].mask_pairs[0].second -
                                                              recs[0].mask_pairs[0].first).count(),
              420);
    EXPECT_DOUBLE_EQ(recs[1].duration_minutes, 300);
    EXPECT_EQ(recs[1].mask_pairs.size(), 2u);
}

TEST(StrWholeWriter, EveryRecordCarriesItsDateAndCrcAsTheMachineWrites) {
    const auto f   = threeDays();
    const auto str = writeResMedAirSense10STR(f);
    ASSERT_EQ(str.size(), kHeader + 3 * kRecord);
    for (size_t k = 0; k < 3; k++) {
        const size_t at = kHeader + k * kRecord;
        EXPECT_EQ(i16(str, at), static_cast<int16_t>(f.first_day + static_cast<long long>(k))) << "Date, day " << k;
        const uint16_t want = crc16(str.data() + at, kRecord - 2);
        EXPECT_EQ(static_cast<uint16_t>(i16(str, at + kRecord - 2)), want) << "Crc16, day " << k;
    }
    // The day between: every sample after the Date is -1 but its Crc16.
    const size_t mid = kHeader + kRecord;
    for (size_t b = 2; b < kRecord - 2; b += 2) EXPECT_EQ(i16(str, mid + b), -1) << "byte " << b;
}

TEST(StrWholeWriter, OneRecordIsAValidStr) {
    ResMedSTRFile f;
    f.serial    = "23999999456";
    f.first_day = f.last_day = dayOf(2026, 12, 16);
    ResMedSTRDay d;
    d.day = f.first_day;
    d.values.values   = {{"Duration", 441}};
    d.values.sessions = {{640, 1081}};
    f.days = {d};
    const auto str = writeResMedAirSense10STR(f);
    ASSERT_EQ(str.size(), kHeader + kRecord);
    const auto recs = EDFParser::parseSTRFromBuffer(str.data(), str.size(), "dev");
    ASSERT_EQ(recs.size(), 1u);
    EXPECT_DOUBLE_EQ(recs[0].duration_minutes, 441);
}

TEST(StrWholeWriter, NoSerialOrNoDaysIsNoFile) {
    ResMedSTRFile f = threeDays();
    f.serial.clear();
    EXPECT_TRUE(writeResMedAirSense10STR(f).empty());
    f = threeDays();
    f.last_day = f.first_day - 1;
    EXPECT_TRUE(writeResMedAirSense10STR(f).empty());
}

TEST(StrWholeWriter, ADayOutsideTheRangeIsIgnored) {
    ResMedSTRFile f = threeDays();
    ResMedSTRDay late;
    late.day = f.last_day + 5;
    late.values.values = {{"Duration", 100}};
    f.days.push_back(late);
    const auto str = writeResMedAirSense10STR(f);
    ASSERT_EQ(str.size(), kHeader + 3 * kRecord);
    EXPECT_EQ(EDFParser::parseSTRFromBuffer(str.data(), str.size(), "dev").size(), 2u);
}
