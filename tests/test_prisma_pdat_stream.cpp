// ingest SDD-068 D8: a prisma LINE's therapy.pdat read while the machine is
// still writing it. Qualified the way the SDD asks: a therapy.pdat built from
// the parser's own committed (synthetic) prisma fixtures, in the 20A's layout,
// raw deflate, with and without data descriptors, cut at EVERY byte offset;
// each cut must give a prefix of every entry's content and never a wrong byte.
// No customer card is a fixture.
#include "cpapdash/parser/PrismaPdatStream.h"

#include <gtest/gtest.h>
#include <zlib.h>

#include <fstream>
#include <sstream>
#include <string>
#include <vector>

using namespace cpapdash::parser;

namespace {

std::string fixture(const std::string& name) {
    std::ifstream f(std::string(CPAPDASH_PARSER_SOURCE_DIR) + "/tests/fixtures/lowenstein/" + name,
                    std::ios::binary);
    std::ostringstream s;
    s << f.rdbuf();
    return s.str();
}

void put16(std::string& s, uint16_t v) {
    s.push_back(static_cast<char>(v & 0xFF));
    s.push_back(static_cast<char>((v >> 8) & 0xFF));
}
void put32(std::string& s, uint32_t v) {
    for (int i = 0; i < 4; ++i) s.push_back(static_cast<char>((v >> (8 * i)) & 0xFF));
}

std::string rawDeflate(const std::string& in) {
    z_stream zs{};
    deflateInit2(&zs, 6, Z_DEFLATED, -MAX_WBITS, 8, Z_DEFAULT_STRATEGY);
    std::string out(deflateBound(&zs, static_cast<uLong>(in.size())), '\0');
    zs.next_in   = reinterpret_cast<Bytef*>(const_cast<char*>(in.data()));
    zs.avail_in  = static_cast<uInt>(in.size());
    zs.next_out  = reinterpret_cast<Bytef*>(out.data());
    zs.avail_out = static_cast<uInt>(out.size());
    deflate(&zs, Z_FINISH);
    out.resize(zs.total_out);
    deflateEnd(&zs);
    return out;
}

uint32_t crc(const std::string& s) {
    return static_cast<uint32_t>(::crc32(0L, reinterpret_cast<const Bytef*>(s.data()),
                                         static_cast<uInt>(s.size())));
}

enum class Descriptor { None, Signed, Unsigned };

struct Entry {
    std::string name, content;
    bool stored = false;
};

/// A ZIP as the machine would write it: local headers and data in order, then
/// a central directory and its end record.
std::string buildPdat(const std::vector<Entry>& entries, Descriptor dd) {
    std::string zip, central;
    for (const auto& e : entries) {
        const std::string body = e.stored ? e.content : rawDeflate(e.content);
        const bool with_dd = dd != Descriptor::None && !e.stored;
        const uint32_t offset = static_cast<uint32_t>(zip.size());
        put32(zip, 0x04034b50);
        put16(zip, 20);
        put16(zip, with_dd ? 0x0008 : 0);
        put16(zip, e.stored ? 0 : 8);
        put16(zip, 0); put16(zip, 0);                 // time, date
        put32(zip, with_dd ? 0 : crc(e.content));
        put32(zip, with_dd ? 0 : static_cast<uint32_t>(body.size()));
        put32(zip, with_dd ? 0 : static_cast<uint32_t>(e.content.size()));
        put16(zip, static_cast<uint16_t>(e.name.size()));
        put16(zip, 0);
        zip += e.name;
        zip += body;
        if (with_dd) {
            if (dd == Descriptor::Signed) put32(zip, 0x08074b50);
            put32(zip, crc(e.content));
            put32(zip, static_cast<uint32_t>(body.size()));
            put32(zip, static_cast<uint32_t>(e.content.size()));
        }
        put32(central, 0x02014b50);
        put16(central, 20); put16(central, 20);
        put16(central, with_dd ? 0x0008 : 0);
        put16(central, e.stored ? 0 : 8);
        put16(central, 0); put16(central, 0);
        put32(central, crc(e.content));
        put32(central, static_cast<uint32_t>(body.size()));
        put32(central, static_cast<uint32_t>(e.content.size()));
        put16(central, static_cast<uint16_t>(e.name.size()));
        put16(central, 0); put16(central, 0); put16(central, 0); put16(central, 0);
        put32(central, 0);
        put32(central, offset);
        central += e.name;
    }
    const uint32_t cd_at = static_cast<uint32_t>(zip.size());
    zip += central;
    put32(zip, 0x06054b50);
    put16(zip, 0); put16(zip, 0);
    put16(zip, static_cast<uint16_t>(entries.size()));
    put16(zip, static_cast<uint16_t>(entries.size()));
    put32(zip, static_cast<uint32_t>(central.size()));
    put32(zip, cd_at);
    put16(zip, 0);
    return zip;
}

/// The 20A's internal layout, from the synthetic fixtures; one small entry
/// stored rather than deflated, as a writer may do.
std::vector<Entry> lineNight() {
    const std::string dir = "mnt/flash/data/therapy/";
    return {
        {dir + "device.xml", fixture("device.xml")},
        {dir + "event_000373.xml", fixture("event_000373.xml")},
        {dir + "signal_000373.wmedf", fixture("signal_000373.wmedf")},
        {dir + "event_000351.xml", fixture("event_000351.xml")},
        {dir + "configuration.xml", fixture("configuration.xml"), /*stored=*/true},
        {dir + "signal_000351.wmedf", fixture("signal_000351.wmedf")},
    };
}

void expectWhole(const PdatSoFar& r, const std::vector<Entry>& want) {
    // An unread fixture would be empty and pass everything below trivially.
    for (const auto& e : want) ASSERT_GT(e.content.size(), 100u) << e.name << " not read";
    ASSERT_TRUE(r.error.empty()) << r.error;
    EXPECT_TRUE(r.central_directory);
    ASSERT_EQ(r.entries.size(), want.size());
    for (std::size_t i = 0; i < want.size(); ++i) {
        EXPECT_EQ(r.entries[i].name, want[i].name);
        EXPECT_TRUE(r.entries[i].complete) << want[i].name;
        EXPECT_TRUE(r.entries[i].crc_known) << want[i].name;
        EXPECT_TRUE(r.entries[i].crc_ok) << want[i].name;
        EXPECT_EQ(r.entries[i].data, want[i].content) << want[i].name;
    }
}

/// Every cut is a prefix of the whole: earlier entries whole and checked, the
/// last one so far, nothing that is not in the file, entries only ever added.
void expectEveryCutIsAPrefix(const std::string& zip, const std::vector<Entry>& want) {
    std::size_t last_count = 0;
    for (std::size_t n = 0; n <= zip.size(); ++n) {
        const PdatSoFar r = readPdatSoFar(reinterpret_cast<const uint8_t*>(zip.data()), n);
        ASSERT_TRUE(r.error.empty()) << "cut at " << n << ": " << r.error;
        ASSERT_LE(r.entries.size(), want.size()) << "cut at " << n;
        ASSERT_GE(r.entries.size(), last_count) << "cut at " << n << ": an entry went away";
        last_count = r.entries.size();
        for (std::size_t i = 0; i < r.entries.size(); ++i) {
            const auto& got = r.entries[i];
            ASSERT_EQ(got.name, want[i].name) << "cut at " << n;
            ASSERT_LE(got.data.size(), want[i].content.size()) << "cut at " << n;
            ASSERT_EQ(want[i].content.compare(0, got.data.size(), got.data), 0)
                << "cut at " << n << ": " << want[i].name << " is not a prefix";
            if (got.complete) ASSERT_EQ(got.data, want[i].content) << "cut at " << n;
            if (got.crc_known) ASSERT_TRUE(got.crc_ok) << "cut at " << n;
            if (i + 1 < r.entries.size()) {
                ASSERT_TRUE(got.complete) << "cut at " << n << ": only the last may be so far";
                ASSERT_TRUE(got.crc_known) << "cut at " << n;
            }
        }
        if (n < zip.size()) ASSERT_FALSE(r.central_directory && n < zip.size() - 22 &&
                                         r.entries.size() < want.size())
            << "cut at " << n;
    }
    expectWhole(readPdatSoFar(zip), want);
}

}  // namespace

TEST(PrismaPdatStream, AWholePdatReadsEveryEntryWithItsCrc) {
    const auto want = lineNight();
    for (Descriptor dd : {Descriptor::None, Descriptor::Signed, Descriptor::Unsigned})
        expectWhole(readPdatSoFar(buildPdat(want, dd)), want);
}

TEST(PrismaPdatStream, EveryCutGivesOnlyPrefixesSizesInTheHeader) {
    const auto want = lineNight();
    expectEveryCutIsAPrefix(buildPdat(want, Descriptor::None), want);
}

TEST(PrismaPdatStream, EveryCutGivesOnlyPrefixesWithASignedDataDescriptor) {
    const auto want = lineNight();
    expectEveryCutIsAPrefix(buildPdat(want, Descriptor::Signed), want);
}

TEST(PrismaPdatStream, EveryCutGivesOnlyPrefixesWithAnUnsignedDataDescriptor) {
    const auto want = lineNight();
    expectEveryCutIsAPrefix(buildPdat(want, Descriptor::Unsigned), want);
}

TEST(PrismaPdatStream, ACutInsideTheSignalGivesItsBytesSoFarNotAnError) {
    const auto want = lineNight();
    const std::string zip = buildPdat(want, Descriptor::Signed);
    // Somewhere inside the third entry (the big signal): its name is there,
    // part of its content, never complete.
    const auto whole = readPdatSoFar(zip);
    ASSERT_EQ(whole.entries.size(), want.size());
    bool saw_partial = false;
    for (std::size_t n = 0; n < zip.size() && !saw_partial; n += 97) {
        const auto r = readPdatSoFar(reinterpret_cast<const uint8_t*>(zip.data()), n);
        if (r.entries.size() == 3 && !r.entries[2].complete && !r.entries[2].data.empty()) {
            saw_partial = true;
            EXPECT_TRUE(r.error.empty());
            EXPECT_FALSE(r.central_directory);
            EXPECT_LT(r.entries[2].data.size(), want[2].content.size());
        }
    }
    EXPECT_TRUE(saw_partial) << "a cut inside the signal yields a partial entry";
}

TEST(PrismaPdatStream, AChangedByteIsACrcMismatchNotAWrongNight) {
    auto want = lineNight();
    std::string zip = buildPdat(want, Descriptor::None);
    // configuration.xml is stored: change one of its bytes in place.
    const std::string name = want[4].name;
    const std::size_t at = zip.find(name) + name.size();
    zip[at] = static_cast<char>(zip[at] ^ 0x20);
    const auto r = readPdatSoFar(zip);
    ASSERT_TRUE(r.error.empty()) << r.error;
    ASSERT_EQ(r.entries.size(), want.size());
    EXPECT_TRUE(r.entries[4].complete);
    EXPECT_TRUE(r.entries[4].crc_known);
    EXPECT_FALSE(r.entries[4].crc_ok) << "the stored CRC no longer matches";
    EXPECT_TRUE(r.entries[0].crc_ok);
}

TEST(PrismaPdatStream, WhatIsNotAPdatIsSaidNeverGuessed) {
    EXPECT_FALSE(readPdatSoFar(std::string("this is not a zip at all")).error.empty());

    auto want = lineNight();
    std::string zip = buildPdat(want, Descriptor::None);
    zip[8] = 99;   // the first entry's compression method
    EXPECT_NE(readPdatSoFar(zip).error.find("method"), std::string::npos);

    EXPECT_TRUE(readPdatSoFar(std::string()).entries.empty());
    EXPECT_TRUE(readPdatSoFar(std::string("PK\x03", 3)).error.empty()) << "too short is so far";
}
