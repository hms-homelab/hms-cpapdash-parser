#include <gtest/gtest.h>
#include "cpapdash/parser/Models.h"
#include <cmath>

using namespace cpapdash::parser;

// ============================================================================
//  EventType string conversion tests
// ============================================================================

TEST(ModelsTest, EventTypeToStringAllTypes) {
    EXPECT_EQ(eventTypeToString(EventType::APNEA), "Apnea");
    EXPECT_EQ(eventTypeToString(EventType::HYPOPNEA), "Hypopnea");
    EXPECT_EQ(eventTypeToString(EventType::RERA), "RERA");
    EXPECT_EQ(eventTypeToString(EventType::CSR), "CSR");
    EXPECT_EQ(eventTypeToString(EventType::OBSTRUCTIVE), "Obstructive");
    EXPECT_EQ(eventTypeToString(EventType::CENTRAL), "Central");
    EXPECT_EQ(eventTypeToString(EventType::CLEAR_AIRWAY), "Clear Airway");
    EXPECT_EQ(eventTypeToString(EventType::OTHER), "Other");
}

// ============================================================================
//  SleepEvent construction tests
// ============================================================================

TEST(ModelsTest, SleepEventConstruction) {
    auto now = std::chrono::system_clock::now();
    SleepEvent event(EventType::OBSTRUCTIVE, now, 12.5);

    EXPECT_EQ(event.event_type, EventType::OBSTRUCTIVE);
    EXPECT_EQ(event.timestamp, now);
    EXPECT_DOUBLE_EQ(event.duration_seconds, 12.5);
    EXPECT_FALSE(event.details.has_value());
}

TEST(ModelsTest, SleepEventWithDetails) {
    auto now = std::chrono::system_clock::now();
    SleepEvent event(EventType::HYPOPNEA, now, 8.0);
    event.details = "Obstructive Hypopnea";

    EXPECT_TRUE(event.details.has_value());
    EXPECT_EQ(event.details.value(), "Obstructive Hypopnea");
}

// ============================================================================
//  VitalSample tests
// ============================================================================

TEST(ModelsTest, VitalSampleDefaultsEmpty) {
    VitalSample v;
    EXPECT_FALSE(v.spo2.has_value());
    EXPECT_FALSE(v.heart_rate.has_value());
}

TEST(ModelsTest, VitalSampleWithValues) {
    auto now = std::chrono::system_clock::now();
    VitalSample v(now);
    v.spo2 = 96.5;
    v.heart_rate = 72;

    EXPECT_EQ(v.timestamp, now);
    EXPECT_DOUBLE_EQ(v.spo2.value(), 96.5);
    EXPECT_EQ(v.heart_rate.value(), 72);
}

// ============================================================================
//  BreathingSummary tests
// ============================================================================

TEST(ModelsTest, BreathingSummaryDefaultsZero) {
    BreathingSummary bs;
    EXPECT_DOUBLE_EQ(bs.avg_flow_rate, 0.0);
    EXPECT_DOUBLE_EQ(bs.avg_pressure, 0.0);
    EXPECT_FALSE(bs.respiratory_rate.has_value());
    EXPECT_FALSE(bs.tidal_volume.has_value());
    EXPECT_FALSE(bs.mask_pressure.has_value());
}

// ============================================================================
//  ParsedSession::calculateMetrics tests
// ============================================================================

TEST(ModelsTest, CalculateMetricsWithEvents) {
    ParsedSession session;
    session.duration_seconds = 7200;  // 2 hours

    auto now = std::chrono::system_clock::now();

    // Add 6 events: 2 obstructive, 2 hypopnea, 1 central, 1 RERA
    session.events.push_back(SleepEvent(EventType::OBSTRUCTIVE, now, 15.0));
    session.events.push_back(SleepEvent(EventType::OBSTRUCTIVE, now, 20.0));
    session.events.push_back(SleepEvent(EventType::HYPOPNEA, now, 10.0));
    session.events.push_back(SleepEvent(EventType::HYPOPNEA, now, 12.0));
    session.events.push_back(SleepEvent(EventType::CENTRAL, now, 8.0));
    session.events.push_back(SleepEvent(EventType::RERA, now, 5.0));

    session.calculateMetrics();
    ASSERT_TRUE(session.metrics.has_value());

    auto& m = session.metrics.value();

    // Event counts
    EXPECT_EQ(m.total_events, 6);
    EXPECT_EQ(m.obstructive_apneas, 2);
    EXPECT_EQ(m.hypopneas, 2);
    EXPECT_EQ(m.central_apneas, 1);
    EXPECT_EQ(m.reras, 1);
    EXPECT_EQ(m.clear_airway_apneas, 0);

    // AHI counts apneas + hypopneas only (2 OA + 1 CA + 2 H = 5), NOT the RERA.
    // 5 / 2 hours = 2.5
    EXPECT_NEAR(m.ahi, 2.5, 0.01);

    // Event duration stats
    EXPECT_TRUE(m.avg_event_duration.has_value());
    EXPECT_NEAR(m.avg_event_duration.value(), (15 + 20 + 10 + 12 + 8 + 5) / 6.0, 0.01);
    EXPECT_NEAR(m.max_event_duration.value(), 20.0, 0.01);

    // Usage
    EXPECT_TRUE(m.usage_hours.has_value());
    EXPECT_NEAR(m.usage_hours.value(), 2.0, 0.01);
    EXPECT_NEAR(m.usage_percent.value(), 25.0, 0.01);  // 2/8 * 100
}

TEST(ModelsTest, CalculateMetricsWithBreathingSummaries) {
    ParsedSession session;
    session.duration_seconds = 300;  // 5 minutes

    auto now = std::chrono::system_clock::now();

    // Create 3 breathing summaries with known values
    for (int i = 0; i < 3; ++i) {
        BreathingSummary bs(now + std::chrono::minutes(i));
        bs.avg_pressure = 10.0 + i;      // 10, 11, 12
        bs.avg_flow_rate = 5.0 + i;      // 5, 6, 7
        bs.respiratory_rate = 14.0 + i;  // 14, 15, 16
        bs.tidal_volume = 400.0 + i * 50; // 400, 450, 500
        bs.leak_rate = 2.0 + i;          // 2, 3, 4
        session.breathing_summary.push_back(bs);
    }

    session.calculateMetrics();
    ASSERT_TRUE(session.metrics.has_value());

    auto& m = session.metrics.value();

    // Pressure: avg of 10, 11, 12 = 11.0
    EXPECT_TRUE(m.avg_pressure.has_value());
    EXPECT_NEAR(m.avg_pressure.value(), 11.0, 0.01);
    EXPECT_NEAR(m.min_pressure.value(), 10.0, 0.01);
    EXPECT_NEAR(m.max_pressure.value(), 12.0, 0.01);

    // Flow: avg of 5, 6, 7 = 6.0
    EXPECT_TRUE(m.avg_flow_rate.has_value());
    EXPECT_NEAR(m.avg_flow_rate.value(), 6.0, 0.01);

    // Respiratory rate: avg of 14, 15, 16 = 15.0
    EXPECT_TRUE(m.avg_respiratory_rate.has_value());
    EXPECT_NEAR(m.avg_respiratory_rate.value(), 15.0, 0.01);

    // Tidal volume: avg of 400, 450, 500 = 450.0
    EXPECT_TRUE(m.avg_tidal_volume.has_value());
    EXPECT_NEAR(m.avg_tidal_volume.value(), 450.0, 0.01);

    // Leak: avg of 2, 3, 4 = 3.0
    EXPECT_TRUE(m.avg_leak_rate.has_value());
    EXPECT_NEAR(m.avg_leak_rate.value(), 3.0, 0.01);
}

// nights SDD-006 D2: the machine's statistics samples give the therapy pressure
// and the total leak only when the minute rows give none.
TEST(ModelsTest, MachineStatsFillWhatTheRowsDoNotGive) {
    ParsedSession session;
    session.duration_seconds = 360;
    const auto now = std::chrono::system_clock::now();
    session.machine_stats = {{now, 20.0, 6.0, 0.0},
                             {now + std::chrono::minutes(2), 30.0, 8.0, 1.0},
                             {now + std::chrono::minutes(4), std::nullopt, std::nullopt, 0.0}};
    session.calculateMetrics();
    const auto& m = *session.metrics;
    EXPECT_NEAR(*m.avg_therapy_pressure, 7.0, 0.01);
    EXPECT_NEAR(*m.min_therapy_pressure, 6.0, 0.01);
    EXPECT_NEAR(*m.max_therapy_pressure, 8.0, 0.01);
    EXPECT_NEAR(*m.avg_total_leak, 25.0, 0.01);
    EXPECT_NEAR(*m.max_total_leak, 30.0, 0.01);
    EXPECT_FALSE(m.avg_leak_rate.has_value());
    EXPECT_FALSE(m.avg_pressure.has_value());
}

TEST(ModelsTest, MinuteRowsWinOverMachineStats) {
    ParsedSession session;
    session.duration_seconds = 180;
    const auto now = std::chrono::system_clock::now();
    for (int i = 0; i < 3; ++i) {
        BreathingSummary bs(now + std::chrono::minutes(i));
        bs.therapy_pressure = 10.0;
        bs.total_leak = 40.0;
        session.breathing_summary.push_back(bs);
    }
    session.machine_stats = {{now, 20.0, 6.0, 0.0}};
    session.calculateMetrics();
    const auto& m = *session.metrics;
    EXPECT_NEAR(*m.avg_therapy_pressure, 10.0, 0.01);
    EXPECT_NEAR(*m.avg_total_leak, 40.0, 0.01);
}

TEST(ModelsTest, NoStatsNoRowsNoPressureOrTotalLeak) {
    ParsedSession session;
    session.duration_seconds = 60;
    session.calculateMetrics();
    EXPECT_FALSE(session.metrics->avg_therapy_pressure.has_value());
    EXPECT_FALSE(session.metrics->avg_total_leak.has_value());
}

TEST(ModelsTest, CalculateMetricsWithVitals) {
    ParsedSession session;
    session.duration_seconds = 60;

    auto now = std::chrono::system_clock::now();

    // Add vitals: SpO2 and HR
    for (int i = 0; i < 5; ++i) {
        VitalSample v(now + std::chrono::seconds(i));
        v.spo2 = 94.0 + i;      // 94, 95, 96, 97, 98
        v.heart_rate = 70 + i;   // 70, 71, 72, 73, 74
        session.vitals.push_back(v);
    }

    session.calculateMetrics();
    ASSERT_TRUE(session.metrics.has_value());

    auto& m = session.metrics.value();

    // SpO2: avg=96, min=94, max=98
    EXPECT_TRUE(m.avg_spo2.has_value());
    EXPECT_NEAR(m.avg_spo2.value(), 96.0, 0.01);
    EXPECT_NEAR(m.min_spo2.value(), 94.0, 0.01);
    EXPECT_NEAR(m.max_spo2.value(), 98.0, 0.01);

    // HR: avg=72, min=70, max=74
    EXPECT_TRUE(m.avg_heart_rate.has_value());
    EXPECT_EQ(m.avg_heart_rate.value(), 72);
    EXPECT_EQ(m.min_heart_rate.value(), 70);
    EXPECT_EQ(m.max_heart_rate.value(), 74);
}

TEST(ModelsTest, CalculateMetricsWithDesaturationDrop) {
    ParsedSession session;
    session.duration_seconds = 90;

    auto now = std::chrono::system_clock::now();

    // Sustained desaturation: 30s baseline at 97, then a 5% drop to 92 held
    // for 12s (>= the 8s minimum), then recovery. The rolling-baseline detector
    // (DesatDetector) reports exactly one event. (A single-sample blip, as the
    // old naive diff counted, is correctly ignored now.)
    auto push = [&](int sec, double spo2) {
        VitalSample v(now + std::chrono::seconds(sec));
        v.spo2 = spo2;
        session.vitals.push_back(v);
    };
    for (int s = 0; s < 30; ++s) push(s, 97.0);
    for (int s = 30; s < 42; ++s) push(s, 92.0);
    for (int s = 42; s < 72; ++s) push(s, 97.0);

    session.calculateMetrics();
    ASSERT_TRUE(session.metrics.has_value());

    EXPECT_TRUE(session.metrics->spo2_drops.has_value());
    EXPECT_EQ(session.metrics->spo2_drops.value(), 1);
    EXPECT_EQ(session.desaturations.size(), 1u);
}

TEST(ModelsTest, CalculateMetricsEmptySession) {
    ParsedSession session;
    session.calculateMetrics();

    ASSERT_TRUE(session.metrics.has_value());

    auto& m = session.metrics.value();
    EXPECT_EQ(m.total_events, 0);
    EXPECT_DOUBLE_EQ(m.ahi, 0.0);
    EXPECT_FALSE(m.avg_pressure.has_value());
    EXPECT_FALSE(m.avg_spo2.has_value());
    EXPECT_FALSE(m.avg_heart_rate.has_value());
    EXPECT_FALSE(m.usage_hours.has_value());
}

TEST(ModelsTest, ParsedSessionToString) {
    ParsedSession session;
    session.device_name = "AirSense 11";
    session.serial_number = "23243570851";
    session.duration_seconds = 25200;  // 7 hours
    session.session_start = std::chrono::system_clock::now();

    session.calculateMetrics();

    std::string str = session.toString();
    EXPECT_NE(str.find("AirSense 11"), std::string::npos);
    EXPECT_NE(str.find("23243570851"), std::string::npos);
    EXPECT_NE(str.find("7h"), std::string::npos);
}

TEST(ModelsTest, STRDailyRecordHasTherapy) {
    STRDailyRecord r;
    EXPECT_FALSE(r.hasTherapy());

    r.duration_minutes = 420.0;
    EXPECT_TRUE(r.hasTherapy());
}
