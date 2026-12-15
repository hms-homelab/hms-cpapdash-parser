#pragma once

#ifdef CPAPDASH_WITH_BMC

#include "cpapdash/parser/FlowEvents.h"
#include "cpapdash/parser/ISessionParser.h"
#include "cpapdash/parser/Models.h"

#include <array>
#include <chrono>
#include <cstdint>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace cpapdash::parser {

// BMC / React Health Luna (G2S and G3 families). The format is written up in
// docs/BMC_FORMAT.md, with where every fact comes from; this header names the
// pieces and nothing more.

/** One raw packet is one second. */
constexpr size_t kBmcPacketBytes = 256;
/** Words before the timestamp. */
constexpr size_t kBmcPacketWords = 124;
constexpr uint16_t kBmcSync = 0xAAAA;
/** A word holding this is "not valid" for that second. */
constexpr uint16_t kBmcInvalid = 0xFFFF;

/** Events start after this region (header + fill) of the .evt file. */
constexpr size_t kBmcEventRegionBytes = 2048;
constexpr size_t kBmcEventRecordBytes = 32;

/** More than this between consecutive stamps starts a new session. */
constexpr int kBmcSessionGapSeconds = 60;

/** Word positions this parser reads (docs/BMC_FORMAT.md, "Words"). */
namespace bmc_word {
constexpr size_t kSync          = 0;
constexpr size_t kSessionNumber = 1;
constexpr size_t kEpap          = 2;    // 0.5 cmH2O per unit
constexpr size_t kIpap          = 3;    // 0.5 cmH2O per unit
constexpr size_t kPressure      = 4;    // 25 samples (4-28), signed, scale per model
constexpr size_t kFlow          = 54;   // 25 samples (54-78), signed, total flow
constexpr size_t kLeak          = 98;   // 0.1 L/min per unit
constexpr size_t kTidalVolume   = 99;   // mL, the last breath's
constexpr size_t kMinuteVent    = 101;  // 0.1 L/min per unit
constexpr size_t kRespRate      = 104;  // breaths/min
constexpr size_t kIeRatio       = 105;  // Te/Ti x10
}  // namespace bmc_word

/** Samples per second, and so per packet, of each 25 Hz channel. */
constexpr int kBmcWaveHz = 25;

/** Word 98 at or above this is the machine's leak cap (mask off). */
constexpr uint16_t kBmcLeakCap = 1000;

/**
 * Total flow, L/min = (signed code - kBmcFlowZero) x kBmcFlowLpmPerCode,
 * measured against the machine's own flow display (docs/BMC_FORMAT.md, "Flow").
 * Patient flow subtracts the leak level instead and never uses the zero.
 */
constexpr double kBmcFlowZero = 383.0;
constexpr double kBmcFlowLpmPerCode = 0.1;

/** The model string in the .USR: offset and the most bytes it can take. */
constexpr size_t kBmcUsrModelOffset = 8854;
constexpr size_t kBmcUsrModelBytes = 12;

/** cmH2O = (code - zero) / codes_per_cmh2o, for the pressure channel (words 4-28). */
struct BmcPressureScale {
    double zero = 0;
    double codes_per_cmh2o = 10;
};

/**
 * The pressure channel's scale for a model string, or nullopt when the model
 * has not been measured: then no pressure waveform is reported at all, since
 * the scale differs between models and a guessed one would be a wrong number.
 */
std::optional<BmcPressureScale> bmcPressureScale(const std::string& model);

/**
 * The model string of a .USR file ("G3 A20", "G2S B20A"), from its first
 * kBmcUsrModelOffset + kBmcUsrModelBytes bytes; empty when absent or not
 * printable. Nothing else in the file is read: it holds patient details.
 */
std::string bmcModelFromUsr(const uint8_t* data, size_t len);

/** .evt record types whose meaning is confirmed. Everything else is a span of
 *  state, counted in the notes and never emitted as an event. */
namespace bmc_event {
constexpr int kClearAirway = 1;
constexpr int kObstructive = 2;
}  // namespace bmc_event

/**
 * A packet's stamp as plain civil seconds: days since 1970-01-01 times 86400
 * plus the time of day, with NO time zone. Sorting, gap detection and the noon
 * anchor all work on this, so a daylight-saving change cannot fake a gap or
 * reorder two seconds. Only the output is converted to a time_point.
 */
using BmcCivilSeconds = int64_t;

struct BmcPacket {
    BmcCivilSeconds stamp = 0;
    std::array<uint16_t, kBmcPacketWords> words{};
};

/** nullopt when the sync is wrong or the stamp is not a real date and time. */
std::optional<BmcPacket> decodeBmcPacket(const uint8_t* packet);

/** Civil seconds for a date and time; nullopt when it is not one. */
std::optional<BmcCivilSeconds> bmcCivilSeconds(int year, int month, int day, int hour,
                                               int minute, int second);

/** The device's local wall clock for a civil stamp, as every parser here reads one. */
std::chrono::system_clock::time_point bmcToTimePoint(BmcCivilSeconds s);

struct BmcEventRecord {
    int session_number = 0;
    int type = 0;
    uint32_t onset_seconds = 0;     // since noon of the session's sleep day
    uint32_t duration_seconds = 0;
};

/** Every 0xAAAA record after the header region; `refused` counts the rest. */
std::vector<BmcEventRecord> decodeBmcEvents(const uint8_t* data, size_t len,
                                            int* refused = nullptr);

/** Noon of the sleep day a stamp belongs to (the day before when it is before noon). */
BmcCivilSeconds bmcSleepDayNoon(BmcCivilSeconds stamp);

/** One session: consecutive seconds with no gap over kBmcSessionGapSeconds. */
struct BmcSessionSpan {
    BmcCivilSeconds start = 0;
    BmcCivilSeconds end = 0;    // the last packet's second
    int seconds = 0;            // packets in it
    int session_number = 0;     // word 1 of its first packet
    /** G3X only: seconds of this span the machine counted as mask off (its .idx
     *  says how many for the whole therapy day; see applyBmcIndex). Therapy time
     *  is `seconds` minus these. Always 0 on a legacy card. */
    int mask_off_seconds = 0;
};

// ---------------------------------------------------------------------------
// The newer layout, "G3X" (Luna G3 firmware G3-2.11.x). docs/BMC_FORMAT.md,
// "The G3X layout", has every fact and how it was measured. A card is one or
// the other, told apart by the first record's sync.
// ---------------------------------------------------------------------------

enum class BmcLayout {
    Legacy,  ///< 256-byte packets, sync 0xAAAA (G2S, G3 before 2.11)
    G3X      ///< 2048-byte records, sync 0xAAAD; .evt records sync 0xAAAE
};

constexpr size_t kBmcG3xRecordBytes = 2048;
constexpr uint16_t kBmcG3xSync = 0xAAAD;
constexpr uint16_t kBmcG3xEventSync = 0xAAAE;
constexpr size_t kBmcG3xEventRecordBytes = 32;
/** The .idx: a 2048-byte header, then one 2048-byte block per session number. */
constexpr size_t kBmcG3xIndexBlockBytes = 2048;
/** Waveform samples per record, one record per second. */
constexpr int kBmcG3xWaveHz = 50;

/** Byte offsets inside a G3X record (docs/BMC_FORMAT.md, "G3X record"). */
namespace bmc_g3x_byte {
constexpr size_t kSync          = 0;
constexpr size_t kSessionNumber = 2;     // uint16, a therapy-day counter
constexpr size_t kStamp         = 4;     // year-1900, month, day, hour, minute, second
constexpr size_t kMillis        = 10;    // uint16, 0..999
constexpr size_t kTotalFlow     = 386;   // 100 int16, each sample twice: 50 Hz, 0.1 L/min
constexpr size_t kPressure      = 586;   // 100 int16, each sample twice: 50 Hz, 0.01 cmH2O
constexpr size_t kLeak          = 1322;  // uint16, 0.1 L/min, vent excluded
constexpr size_t kTidalVolume   = 1324;  // uint16, mL
constexpr size_t kMinuteVent    = 1326;  // uint16, 0.1 L/min
constexpr size_t kRespRate      = 1328;  // uint16, breaths/min
constexpr size_t kPatientFlow   = 1390;  // 100 int16, each sample twice: 50 Hz, 0.1 L/min
constexpr size_t kSetAboveMin   = 1674;  // uint16, set pressure minus the minimum setting
constexpr size_t kSetPressure   = 1900;  // uint16, 0.01 cmH2O
}  // namespace bmc_g3x_byte

/** One G3X record, reduced to what the parser reads. */
struct BmcG3xSecond {
    BmcCivilSeconds stamp = 0;
    uint16_t millis = 0;
    uint16_t session_number = 0;
    std::array<int16_t, kBmcG3xWaveHz> patient_flow{};  // 0.1 L/min, + inspiration
    std::array<int16_t, kBmcG3xWaveHz> pressure{};      // 0.01 cmH2O
    int32_t total_flow_sum = 0;   // the second's 50 total-flow samples summed, 0.1 L/min
    uint16_t leak = 0;            // 0.1 L/min
    uint16_t tidal_volume = 0;    // mL; 0 = no reading
    uint16_t minute_vent = 0;     // 0.1 L/min; 0 = no reading
    uint16_t resp_rate = 0;       // breaths/min; 0 = no reading
    uint16_t set_pressure = 0;    // 0.01 cmH2O; 0 = no reading
    uint16_t set_above_min = 0;   // 0.01 cmH2O
};

/** nullopt when the sync is not 0xAAAD or the stamp is not a real date and time. */
std::optional<BmcG3xSecond> decodeBmcG3xRecord(const uint8_t* record);

/** One G3X .evt record. The onset is wall-clock time, not seconds since noon. */
struct BmcG3xEventRecord {
    int session_number = 0;
    int type = 0;
    BmcCivilSeconds onset = 0;
    int onset_millis = 0;
    uint32_t duration_ms = 0;   // for type 66 (a setting change) two values, not a duration
    /** Index into BmcCard::sessions of the session it belongs to, -1 for none:
     *  the one its onset falls in (within kBmcG3xEventSlackSeconds), the one of
     *  its own session number first where a noon turnover puts two together. */
    int session_index = -1;
};

/** How far outside a session's records an event's onset may fall and still be
 *  its own: a record is stamped at the start of its second. */
constexpr int kBmcG3xEventSlackSeconds = 2;

/** G3X .evt record types the parser reads (docs/BMC_FORMAT.md, "G3X events"). */
namespace bmc_g3x_event {
constexpr int kApnea              = 2;  // in the machine's apnea index, not classified
constexpr int kObstructiveApnea   = 3;
constexpr int kClearAirwayApnea   = 4;
constexpr int kObstructiveHypopnea = 7;
constexpr int kCentralHypopnea    = 8;
}  // namespace bmc_g3x_event

/** Every 0xAAAE record, sorted by onset; `refused` counts the rest (0xFF fill excepted). */
std::vector<BmcG3xEventRecord> decodeBmcG3xEvents(const uint8_t* data, size_t len,
                                                  int* refused = nullptr);

/** One therapy day as the machine summarised it in its .idx. */
struct BmcDaySummary {
    int session_number = 0;
    BmcCivilSeconds sleep_day_noon = 0;
    int blower_seconds = 0;     // usage with the blower on
    int mask_seconds = 0;       // usage with the mask on: what its index divides by
    int runs = 0;               // blower runs
    int ahi_x10 = 0;            // the machine's AHI x 10, per mask-on hour
    int data_seconds = 0;       // records of this session number on the card
    /** The machine summarised the day but the card holds under half of its
     *  blower time as data: reported in the notes, never turned into therapy. */
    bool summary_only = false;
};

/** The .idx's day blocks with any usage, oldest session first. */
std::vector<BmcDaySummary> decodeBmcG3xIndex(const uint8_t* data, size_t len);

/** 2048 for a G3X data file (its first record's sync), else kBmcPacketBytes. */
size_t bmcRecordBytes(const uint8_t* data, size_t len);

/** A record's stamp, for either layout (`record_bytes` from bmcRecordBytes);
 *  nullopt when it is not a record of that layout. */
std::optional<BmcCivilSeconds> bmcRecordStamp(const uint8_t* record, size_t record_bytes);

/** What the last parse found out about the card. */
struct BmcNotes {
    std::string serial;
    int packets = 0;
    int refused_packets = 0;      // wrong sync or no real stamp
    int duplicate_seconds = 0;    // a second already seen; the first is kept
    bool out_of_order = false;    // file order disagreed with time order
    int sessions = 0;
    int refused_event_records = 0;
    int events_emitted = 0;
    int events_outside_session = 0;
    std::map<int, int> span_types;  // type -> records not emitted as events
    BmcLayout layout = BmcLayout::Legacy;
    /** G3X: therapy days the .idx summarises with (almost) no data on the card. */
    int summary_only_days = 0;
};

/** A whole card read into memory: packets sorted by time, and its events. */
struct BmcCard {
    std::string serial;
    std::string model;                  // from the .USR; empty when not read
    BmcLayout layout = BmcLayout::Legacy;
    std::vector<BmcPacket> packets;     // legacy: sorted, one per second
    std::vector<BmcEventRecord> events; // legacy
    std::vector<BmcG3xSecond> g3x;      // G3X: sorted by stamp and millis
    std::vector<BmcG3xEventRecord> g3x_events;  // G3X: sorted by onset
    std::vector<BmcDaySummary> days;    // G3X: the .idx summaries; empty without one
    std::vector<BmcSessionSpan> sessions;
    BmcNotes notes;
};

/**
 * Build a card from its raw files (in their numbered order) and its .evt.
 * Sorts, drops duplicate seconds, splits sessions. The layout (legacy or G3X)
 * is told by the first raw file's sync.
 */
BmcCard buildBmcCard(const std::string& serial,
                     const std::vector<std::vector<uint8_t>>& raw_files,
                     const std::vector<uint8_t>& evt_file);

/** The same, and a G3X card's .idx applied (applyBmcIndex). */
BmcCard buildBmcCard(const std::string& serial,
                     const std::vector<std::vector<uint8_t>>& raw_files,
                     const std::vector<uint8_t>& evt_file,
                     const std::vector<uint8_t>& idx_file);

/**
 * G3X: read the card's .idx into `card.days` and give each session its share of
 * the day's mask-off time (the machine's blower-on minus mask-on seconds),
 * placed on the seconds with no breathing in the flow. Nothing on a legacy
 * card, or with an empty .idx.
 */
void applyBmcIndex(BmcCard& card, const uint8_t* idx, size_t len);

/**
 * The 25 Hz samples of a stretch of a card, calibrated, one entry per sample
 * from `start` on. NaN marks a sample with no reading: a second with no packet,
 * a second outside every session, a flow second with the leak at the cap, a
 * pressure second the machine left at zero.
 */
struct BmcWaveform {
    BmcCivilSeconds start = 0;
    double sample_rate = kBmcWaveHz;   // kBmcG3xWaveHz on a G3X card
    std::vector<double> flow;      // patient flow, L/min, leak removed (+ inspiration)
    std::vector<double> pressure;  // cmH2O; empty when the model is not measured
};
class BmcParser : public ISessionParser {
public:
    /**
     * One session of the card in `session_dir`: the one whose span contains
     * `session_start`, else the one starting nearest it, else (no hint) the
     * latest. A card holds every session in the same files, so the hint is how
     * a caller names the night it wants; listSessions() says which there are.
     */
    std::unique_ptr<ParsedSession> parseSession(
        const std::string& session_dir,
        const std::string& device_id,
        const std::string& device_name,
        std::optional<std::chrono::system_clock::time_point> session_start = std::nullopt
    ) override;

    /** Keys ending in a three-digit extension are raw files, in key order; the
     *  key ending ".evt" is the events, ".usr" the model, ".idx" a G3X card's
     *  index (applyBmcIndex). `session_start_str` is "YYYYMMDD_HHMMSS", or
     *  empty for the latest session. */
    std::unique_ptr<ParsedSession> parseSessionFromBuffers(
        const std::map<std::string, std::pair<const uint8_t*, size_t>>& buffers,
        const std::string& device_id,
        const std::string& device_name,
        const std::string& session_start_str = ""
    ) override;

    DeviceManufacturer manufacturer() const override { return DeviceManufacturer::BMC; }

    const BmcNotes& lastNotes() const { return notes_; }

    /** Read a card folder: its serial-named raw files and .evt (and .usr). A
     *  G3X card needs its raw files and any of .evt, .idx, .set; its .idx is
     *  applied when there is one. */
    static std::optional<BmcCard> readCard(const std::string& dir);

    /** The sessions on the card in `dir`, oldest first. */
    static std::vector<BmcSessionSpan> listSessions(const std::string& dir);

    /**
     * Turn one session of a card into a ParsedSession. `flow_apneas` also fills
     * its computed_events (SDD-014); off, the session is what it always was.
     */
    static std::unique_ptr<ParsedSession> sessionFromCard(const BmcCard& card,
                                                          const BmcSessionSpan& span,
                                                          const std::string& device_id,
                                                          const std::string& device_name,
                                                          BmcNotes* notes = nullptr,
                                                          bool flow_apneas = false);

    /**
     * SDD-014: the apneas this library finds in one session's patient flow
     * (detectFlowApneas: a drop of about 70% for >=10 s, the machines' rule), EventType::APNEA with
     * EventSource::Computed, on the same clock as the session's other times.
     * Word 98's leak is the large-leak exclusion, and an apnea that touches a
     * second with no flow reading (no packet, or the leak cap) is not returned.
     * The machine's own .evt apneas are not here and are never merged in.
     */
    static std::vector<SleepEvent> flowApneas(const BmcCard& card, const BmcSessionSpan& span,
                                              FlowEventStats* stats = nullptr);

    /** Off by default. On, parseSession and parseSessionFromBuffers fill each
     *  session's computed_events with flowApneas (SDD-014). */
    void setFlowApneas(bool on) { flow_apneas_ = on; }

    /**
     * The calibrated 25 Hz flow and pressure of [from, to) (civil seconds), for
     * a view zoomed into part of a night. The leak level is taken over each
     * whole session the window touches, so a sample reads the same here as in
     * the per-minute figures of sessionFromCard.
     */
    static BmcWaveform waveform(const BmcCard& card, BmcCivilSeconds from, BmcCivilSeconds to);

private:
    std::unique_ptr<ParsedSession> pick(BmcCard card, std::optional<BmcCivilSeconds> hint,
                                        const std::string& device_id,
                                        const std::string& device_name);
    BmcNotes notes_;
    bool flow_apneas_ = false;
};

std::unique_ptr<ISessionParser> createBmcParser();

}  // namespace cpapdash::parser

#endif  // CPAPDASH_WITH_BMC
