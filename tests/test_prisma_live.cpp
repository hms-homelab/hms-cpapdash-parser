// A prisma night read while it is being written (ingest SDD-064 §3.2).
//
// A prisma appends whole records to the open run's signal_NNN.wmedf and
// complete elements to its event_NNN.xml as it records. These read each
// growing copy from where the last read stopped, and must agree with the
// whole-file read of the same bytes: a minute read in two halves is the same
// minute, an event read from the tail is the same event.
//
// Every file here is SYNTHETIC: built in the test, no card, no serial, no
// person's data.
#include <gtest/gtest.h>

#include "cpapdash/parser/PrismaParser.h"
#include "cpapdash/parser/Models.h"

#include <chrono>
#include <string>
#include <vector>

using namespace cpapdash::parser;

namespace {

struct Chan {
    std::string label;
    int samples_per_record;
    int bytes;   // 1 => "#1" (8-bit), 2 => standard 16-bit
};

void pad(std::string& out, const std::string& v, size_t width) {
    std::string s = v.substr(0, width);
    s.resize(width, ' ');
    out += s;
}

// The SMART max channel layout, with per-channel sample rates and widths of
// the kind that machine writes (two 16-bit flow channels at 5 per record,
// two pressures at 2 per record, the rest 8-bit at 1 per record).
std::vector<Chan> smartLayout() {
    return {
        {"RespFlow", 5, 2}, {"LeakFlowBreath", 1, 1}, {"ObstructLevel", 1, 1},
        {"Pressure", 2, 1}, {"CPAPPressure", 1, 1}, {"PressureMeasured", 2, 1},
        {"FlowFull", 5, 2}, {"rRMV", 1, 1}, {"SPRStatus", 1, 1},
        {"IPAP", 1, 1}, {"EPAP", 1, 1}, {"rMVFluctuation", 1, 1},
    };
}

int recordBytes(const std::vector<Chan>& chans) {
    int n = 0;
    for (const auto& c : chans) n += c.samples_per_record * c.bytes;
    return n;
}

// A WMEDF of `records` one-second records. Each record's samples vary with the
// record number, so a minute that came from the wrong records reads different.
// Digital range equals the physical one: digital == physical.
std::vector<uint8_t> makeWmedf(const std::vector<Chan>& chans, int records) {
    const int ns = static_cast<int>(chans.size());
    const int header_bytes = 256 + ns * 256;
    std::string h;
    pad(h, "0", 8);
    pad(h, "Patient Name", 80);
    pad(h, "Recording start at 01.01.2030 22:00:00", 80);
    pad(h, "01.01.30", 8);
    pad(h, "22.00.00", 8);
    pad(h, std::to_string(header_bytes), 8);
    pad(h, "", 44);
    pad(h, std::to_string(records), 8);
    pad(h, "1", 8);
    pad(h, std::to_string(ns), 4);
    for (const auto& c : chans) pad(h, c.label, 16);
    for (int i = 0; i < ns; ++i) pad(h, "transducer", 80);
    for (int i = 0; i < ns; ++i) pad(h, "hPa", 8);
    for (const auto& c : chans) pad(h, c.bytes == 2 ? "-32768" : "0", 8);
    for (const auto& c : chans) pad(h, c.bytes == 2 ? "32767" : "255", 8);
    for (const auto& c : chans) pad(h, c.bytes == 2 ? "-32768" : "0", 8);
    for (const auto& c : chans) pad(h, c.bytes == 2 ? "32767" : "255", 8);
    for (int i = 0; i < ns; ++i) pad(h, "", 80);
    for (const auto& c : chans) pad(h, std::to_string(c.samples_per_record), 8);
    for (const auto& c : chans) pad(h, c.bytes == 2 ? "#2" : "#1", 32);

    std::vector<uint8_t> out(h.begin(), h.end());
    for (int r = 0; r < records; ++r)
        for (std::size_t ci = 0; ci < chans.size(); ++ci)
            for (int s = 0; s < chans[ci].samples_per_record; ++s) {
                const int v = 1 + (r * 7 + static_cast<int>(ci) * 3 + s) % 40;
                if (chans[ci].bytes == 2) {
                    out.push_back(static_cast<uint8_t>(v & 0xff));
                    out.push_back(static_cast<uint8_t>((v >> 8) & 0xff));
                } else {
                    out.push_back(static_cast<uint8_t>(v));
                }
            }
    return out;
}

std::vector<BreathingSummary> wholeFileMinutes(const std::vector<uint8_t>& buf) {
    auto t = PrismaParser::parseSignalTail(buf.data(), buf.size(), 0);
    return t ? t->minutes : std::vector<BreathingSummary>{};
}

void expectSameMinute(const BreathingSummary& a, const BreathingSummary& b) {
    EXPECT_EQ(a.timestamp, b.timestamp);
    EXPECT_DOUBLE_EQ(a.avg_pressure, b.avg_pressure);
    EXPECT_DOUBLE_EQ(a.avg_flow_rate, b.avg_flow_rate);
    EXPECT_EQ(a.leak_rate, b.leak_rate);
    EXPECT_EQ(a.mask_pressure, b.mask_pressure);
    EXPECT_EQ(a.flow_limitation, b.flow_limitation);
}

}  // namespace

// ── the signal file ─────────────────────────────────────────────────────────

// The record size is the header's, never a constant: the sum over channels
// of samples per record times sample width.
TEST(PrismaLive, SignalRecordSizeComesFromTheHeader) {
    const auto chans = smartLayout();
    const auto buf = makeWmedf(chans, 3);
    const auto t = PrismaParser::parseSignalTail(buf.data(), buf.size(), 0);
    ASSERT_TRUE(t.has_value());
    EXPECT_EQ(t->record_bytes, recordBytes(chans));
    EXPECT_EQ(t->header_bytes, 256 + 12 * 256);
    EXPECT_DOUBLE_EQ(t->record_seconds, 1.0);
    EXPECT_EQ(t->records, 3);
}

// A copy that ends inside a record counts only its whole records; the
// partial one is read on the next copy.
TEST(PrismaLive, SignalPartialRecordIsNotCounted) {
    const auto chans = smartLayout();
    auto buf = makeWmedf(chans, 10);
    buf.resize(buf.size() - static_cast<std::size_t>(recordBytes(chans)) / 2);
    const auto t = PrismaParser::parseSignalTail(buf.data(), buf.size(), 0);
    ASSERT_TRUE(t.has_value());
    EXPECT_EQ(t->records, 9);
}

// Read as it grows, from the last whole record each time: the minutes come out
// the same as one read of the final file, aligned to the recording start.
TEST(PrismaLive, SignalReadInStepsMatchesTheWholeFile) {
    const auto chans = smartLayout();
    const auto final_buf = makeWmedf(chans, 155);
    const auto whole = wholeFileMinutes(final_buf);
    ASSERT_EQ(whole.size(), 3u);   // 60 + 60 + 35 records

    long long cursor = 0;
    std::vector<BreathingSummary> live;   // minute index -> latest reading
    // The machine hands each copy over about every 11 records.
    for (int n = 11; n <= 165; n += 11) {
        const int records = std::min(n, 155);
        const auto buf = makeWmedf(chans, records);
        const auto t = PrismaParser::parseSignalTail(buf.data(), buf.size(), cursor);
        ASSERT_TRUE(t.has_value());
        EXPECT_FALSE(t->restarted);
        EXPECT_EQ(t->records, records);
        EXPECT_EQ(t->first_record % 60, 0);
        EXPECT_LE(t->first_record, cursor);
        const std::size_t first_minute = static_cast<std::size_t>(t->first_record / 60);
        for (std::size_t i = 0; i < t->minutes.size(); ++i) {
            const std::size_t m = first_minute + i;
            if (live.size() <= m) live.resize(m + 1, BreathingSummary(t->minutes[i].timestamp));
            live[m] = t->minutes[i];
        }
        // Only the minutes whose 60th record is in are complete.
        int expect_complete = 0;
        for (std::size_t i = 0; i < t->minutes.size(); ++i)
            if (t->first_record + static_cast<long long>(i + 1) * 60 <= records) ++expect_complete;
        EXPECT_EQ(t->complete_minutes, expect_complete);
        cursor = t->records;
    }
    ASSERT_EQ(live.size(), whole.size());
    for (std::size_t m = 0; m < whole.size(); ++m) expectSameMinute(live[m], whole[m]);
}

// The tail of a grown file holds only the minutes the new records touch.
TEST(PrismaLive, SignalTailCoversOnlyTheNewRecordsMinutes) {
    const auto chans = smartLayout();
    const auto buf = makeWmedf(chans, 130);
    const auto t = PrismaParser::parseSignalTail(buf.data(), buf.size(), 125);
    ASSERT_TRUE(t.has_value());
    EXPECT_EQ(t->first_record, 120);
    ASSERT_EQ(t->minutes.size(), 1u);
    EXPECT_EQ(t->complete_minutes, 0);
    EXPECT_EQ(t->minutes[0].timestamp, t->start + std::chrono::seconds(120));
    expectSameMinute(t->minutes[0], wholeFileMinutes(buf)[2]);
}

// The same name, a shorter file: a new recording. Read from its start.
TEST(PrismaLive, SignalShorterThanTheCursorRestarts) {
    const auto chans = smartLayout();
    const auto buf = makeWmedf(chans, 20);
    const auto t = PrismaParser::parseSignalTail(buf.data(), buf.size(), 155);
    ASSERT_TRUE(t.has_value());
    EXPECT_TRUE(t->restarted);
    EXPECT_EQ(t->first_record, 0);
    EXPECT_EQ(t->records, 20);
    ASSERT_EQ(t->minutes.size(), 1u);
}

// Nothing new: no minute past the cursor's own (still partial) one.
TEST(PrismaLive, SignalNoNewRecordsReReadsOnlyTheOpenMinute) {
    const auto chans = smartLayout();
    const auto buf = makeWmedf(chans, 60);
    const auto t = PrismaParser::parseSignalTail(buf.data(), buf.size(), 60);
    ASSERT_TRUE(t.has_value());
    EXPECT_EQ(t->records, 60);
    EXPECT_TRUE(t->minutes.empty());
    EXPECT_EQ(t->complete_minutes, 0);
}

TEST(PrismaLive, SignalGarbageIsNotAWmedf) {
    const std::string junk = "not a wmedf at all";
    EXPECT_FALSE(PrismaParser::parseSignalTail(
        reinterpret_cast<const uint8_t*>(junk.data()), junk.size(), 0).has_value());
    EXPECT_FALSE(PrismaParser::parseSignalTail(nullptr, 0, 0).has_value());
}

// ── the event file ──────────────────────────────────────────────────────────

namespace {

const std::string kProlog =
    "<?xml version=\"1.0\" encoding=\"utf-8\"?>\n<!-- started 0 -->\n<desc>\n"
    "<DeviceEvent  DeviceEventID=\"0\" Time=\"0\" ParameterID=\"1003\" NewValue=\"2\"/>\n";

std::string resp(int id, int end, int dur) {
    return "<RespEvent RespEventID = \"" + std::to_string(id) + "\" EndTime = \"" +
           std::to_string(end) + "\" Duration = \"" + std::to_string(dur) +
           "\" Pressure = \"600\" Strength = \"0\"/>\n";
}

const std::chrono::system_clock::time_point kStart{std::chrono::seconds(1893535200)};

}  // namespace

// Each copy read from the last complete element: every element once, in
// order, the same events the whole-file read gives.
TEST(PrismaLive, EventsReadInStepsMatchTheWholeFile) {
    const std::vector<std::string> lines = {
        resp(1230, 1, 10), resp(1240, 1, 10), resp(1241, 1, 10), resp(161, 202, 101),
        resp(330, 225, 100), resp(101, 900, 120), resp(111, 1523, 158), resp(330, 1600, 100),
    };
    std::string xml = kProlog;
    std::size_t cursor = 0;
    std::vector<int> ids;
    std::vector<SleepEvent> events;
    for (const auto& l : lines) {
        xml += l;
        const auto t = PrismaParser::parseEventTail(xml, cursor, kStart);
        EXPECT_FALSE(t.restarted);
        ids.insert(ids.end(), t.resp_event_ids.begin(), t.resp_event_ids.end());
        events.insert(events.end(), t.events.begin(), t.events.end());
        cursor = t.consumed;
    }
    // The machine closes the file at the stop.
    xml += "</desc>";
    const auto last = PrismaParser::parseEventTail(xml, cursor, kStart);
    EXPECT_TRUE(last.events.empty());

    EXPECT_EQ(ids, (std::vector<int>{1230, 1240, 1241, 161, 330, 101, 111, 330}));
    ASSERT_EQ(events.size(), 8u);
    EXPECT_EQ(events[0].event_type, EventType::OTHER);
    EXPECT_EQ(events[3].event_type, EventType::LARGE_LEAK);
    EXPECT_EQ(events[5].event_type, EventType::OBSTRUCTIVE);
    // Tenths of a second: EndTime 900, Duration 120 is 78 s in, 12 s long.
    EXPECT_EQ(events[5].timestamp, kStart + std::chrono::seconds(78));
    EXPECT_DOUBLE_EQ(events[5].duration_seconds, 12.0);

    const auto whole = PrismaParser::parseEventTail(xml, 0, kStart);
    ASSERT_EQ(whole.events.size(), events.size());
    for (std::size_t i = 0; i < events.size(); ++i) {
        EXPECT_EQ(whole.events[i].event_type, events[i].event_type);
        EXPECT_EQ(whole.events[i].timestamp, events[i].timestamp);
    }
    ASSERT_TRUE(whole.settings.has_value());
    EXPECT_TRUE(whole.settings->therapy_mode.has_value());
}

// An element still being written is not read, and not skipped: the next
// copy reads it whole.
TEST(PrismaLive, EventHalfWrittenElementWaits) {
    const std::string full = kProlog + resp(101, 600, 100);
    const std::string half = full.substr(0, full.size() - 20);
    const auto a = PrismaParser::parseEventTail(half, 0, kStart);
    EXPECT_TRUE(a.events.empty());
    EXPECT_EQ(a.consumed, kProlog.size());
    const auto b = PrismaParser::parseEventTail(full, a.consumed, kStart);
    ASSERT_EQ(b.events.size(), 1u);
    EXPECT_EQ(b.events[0].event_type, EventType::OBSTRUCTIVE);
}

// A closing tag is never consumed: an element written where it stood is read.
TEST(PrismaLive, EventClosingTagIsNotConsumed) {
    const std::string closed = kProlog + resp(101, 600, 100) + "</desc>";
    const auto a = PrismaParser::parseEventTail(closed, 0, kStart);
    ASSERT_EQ(a.events.size(), 1u);
    EXPECT_EQ(closed.substr(a.consumed), "</desc>");
    const std::string reopened = kProlog + resp(101, 600, 100) + resp(111, 900, 100) + "</desc>";
    const auto b = PrismaParser::parseEventTail(reopened, a.consumed, kStart);
    ASSERT_EQ(b.events.size(), 1u);
    EXPECT_EQ(b.events[0].event_type, EventType::HYPOPNEA);
}

// An id the parser does not know at all is reported, not kept.
TEST(PrismaLive, EventUnknownIdIsReportedNotKept) {
    const auto t = PrismaParser::parseEventTail(kProlog + resp(9999, 50, 10), 0, kStart);
    EXPECT_TRUE(t.events.empty());
    EXPECT_EQ(t.unknown_resp_event_ids, (std::vector<int>{9999}));
}

TEST(PrismaLive, EventShorterThanTheCursorRestarts) {
    const auto t = PrismaParser::parseEventTail(kProlog + resp(101, 600, 100), 100000, kStart);
    EXPECT_TRUE(t.restarted);
    EXPECT_EQ(t.events.size(), 1u);
}

// ingest SDD-064 D4: a known-but-unnamed id is kept with its number and never
// moves the AHI.
TEST(PrismaLive, KnownUnnamedIdsStayOutOfTheAhi) {
    const std::string xml = kProlog + resp(330, 100, 100) + resp(1230, 1, 10) +
                            resp(1240, 1, 10) + resp(1241, 1, 10) + resp(101, 600, 100) +
                            resp(330, 700, 100);
    const auto t = PrismaParser::parseEventTail(xml, 0, kStart);
    ParsedSession s;
    s.session_start = kStart;
    s.duration_seconds = 3600;
    s.events = t.events;
    s.calculateMetrics();
    ASSERT_TRUE(s.metrics.has_value());
    EXPECT_DOUBLE_EQ(s.metrics->ahi, 1.0);   // the one obstructive apnea in an hour
    EXPECT_EQ(s.metrics->obstructive_apneas, 1);
    EXPECT_EQ(s.metrics->other_events, 5);
    ASSERT_EQ(t.events.size(), 6u);
    ASSERT_TRUE(t.events[0].details.has_value());
    EXPECT_NE(t.events[0].details->find("330"), std::string::npos);
    EXPECT_FALSE(t.events[4].details.has_value());   // a named event carries no note
}
