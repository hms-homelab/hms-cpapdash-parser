#pragma once

#include "cpapdash/parser/ISessionParser.h"
#include "cpapdash/parser/Models.h"
#include "cpapdash/parser/WallClock.h"

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace cpapdash::parser {

// Resvent iBreeze (SDD-016). The format is written up in
// docs/RESVENT_FORMAT.md, with what is measured and what is still open; this
// header names the pieces and nothing more.

/** The machine stamps secStart and an event's DT as its local clock read as if
 *  it were UTC+8. */
constexpr long long kResventStampOffsetSeconds = 8 * 3600;

/** Samples per second of the waveform channels. */
constexpr int kResventWaveHz = 25;

/** `VentMode` as the machine writes it. */
namespace resvent_mode {
constexpr int kCpap = 1;
constexpr int kApap = 3;
}  // namespace resvent_mode

/** An event's `ID` as the machine writes it. */
namespace resvent_event {
constexpr int kObstructiveApnea = 17;
}  // namespace resvent_event

// ── The check ───────────────────────────────────────────────────────────────

/** The CRC of a file's body (the bytes after its first four). */
uint32_t resventCheck(const uint8_t* body, size_t size);

/** True when the bytes start with the check of the rest. Shorter than four
 *  bytes never verifies. The card's log files carry no check. */
bool resventVerify(const uint8_t* file, size_t size);

// ── W and P files: sampled channels ─────────────────────────────────────────

struct ResventChannel {
    std::string name;   ///< "Pressure", "Flow", "Press", "IPAP", "Leak", "Vt", ...
    std::string unit;   ///< "cmH2O", "L/min", "ml", ... ("" when the file says none)
    float physical_min = 0, physical_max = 0;
    int16_t digital_min = 0, digital_max = 0;
    uint16_t samples_per_record = 0;
    double rate_hz = 0;
    std::vector<double> values;   ///< in `unit`, the whole file, oldest first
};

struct ResventSignalFile {
    WallClock start;                 ///< as the machine's own clock read it
    uint16_t records = 0;
    uint16_t seconds_per_record = 0;
    std::vector<ResventChannel> channels;

    int durationSeconds() const { return records * seconds_per_record; }
    const ResventChannel* channel(const std::string& name) const;
};

/** A W (waveforms) or P (trends) file. Empty, with `why` set, when the check
 *  fails or the layout is not the one the format document describes. */
std::optional<ResventSignalFile> parseResventSignals(const uint8_t* file, size_t size,
                                                     std::string* why = nullptr);

// ── STAT and CONFIG files: key=value text ───────────────────────────────────

struct ResventKeyValues {
    std::vector<std::pair<std::string, std::string>> items;   ///< in file order

    bool has(const std::string& key) const;
    std::string text(const std::string& key, const std::string& fallback = "") const;
    long long integer(const std::string& key, long long fallback = 0) const;
    double number(const std::string& key, double fallback = 0) const;
};

/** `verify` false reads a file that has no check (the card's SYSCFG has one;
 *  this exists for text handed over without its first four bytes). */
std::optional<ResventKeyValues> parseResventKeyValues(const uint8_t* file, size_t size,
                                                      std::string* why = nullptr);

// ── EV files ────────────────────────────────────────────────────────────────

struct ResventEvent {
    int id = 0;            ///< resvent_event; others not measured yet
    long long start = 0;   ///< the machine's stamp (kResventStampOffsetSeconds)
    int duration_s = 0;
    int gd = 0;            ///< meaning not known
};

std::optional<std::vector<ResventEvent>> parseResventEvents(const uint8_t* file, size_t size,
                                                            std::string* why = nullptr);

/** A machine stamp as a label on the machine's own clock (SDD-013). */
std::chrono::system_clock::time_point resventStampLabel(long long machine_stamp);

// ── The parser ──────────────────────────────────────────────────────────────

/** The files of one machine session, by name, as bytes. */
struct ResventSessionFiles {
    int number = 0;                        ///< the ss of W<ss>_<pp>
    std::vector<std::string> waveforms;    ///< W<ss>_<pp>, by part
    std::vector<std::string> trends;       ///< P<ss>_<pp>, by part
    std::string stat;                      ///< STAT<ss>, "" when absent
    std::string events;                    ///< EV<ss>, "" when absent
    std::string alarms;                    ///< ALM<ss>, "" when absent
};

/** The settings files of a card, as bytes ("" when absent). */
struct ResventConfigFiles {
    std::string tctrl;     ///< CONFIG/TCTRL: VentMode
    std::string comfort;   ///< CONFIG/COMFORT
    std::string cpap;      ///< CONFIG/N_CPAP
    std::string apap;      ///< CONFIG/N_APAP
    std::string syscfg;    ///< CONFIG/SYSCFG: models, sn, hw
};

class ResventParser : public ISessionParser {
public:
    /**
     * `session_dir` is a day folder, THERAPY/RECORD/<yyyymm>/<dd>. Returns the
     * session that starts at `session_start`, or the folder's first when no
     * start is given or none matches.
     */
    std::unique_ptr<ParsedSession> parseSession(
        const std::string& session_dir,
        const std::string& device_id,
        const std::string& device_name,
        std::optional<std::chrono::system_clock::time_point> session_start = std::nullopt) override;

    /**
     * Buffers keyed by the card's file names ("W01_01", "P01_01", "STAT01",
     * "EV01", and optionally "TCTRL", "COMFORT", "N_CPAP", "N_APAP",
     * "SYSCFG"). Returns the lowest-numbered session among them.
     */
    std::unique_ptr<ParsedSession> parseSessionFromBuffers(
        const std::map<std::string, std::pair<const uint8_t*, size_t>>& buffers,
        const std::string& device_id,
        const std::string& device_name,
        const std::string& session_start_str = "") override;

    DeviceManufacturer manufacturer() const override { return DeviceManufacturer::RESVENT; }

    /**
     * Every session of a day folder, by session number: the folder is the
     * night. The card's CONFIG, three folders up, is read for the settings
     * when it is there. A file that cannot be used is named in `problems`.
     */
    static std::vector<std::unique_ptr<ParsedSession>> parseDay(
        const std::string& day_dir, const std::string& device_id, const std::string& device_name,
        std::vector<std::string>* problems = nullptr);

    /** The day folders under a card's root (the folder that holds THERAPY),
     *  oldest first. */
    static std::vector<std::string> listDays(const std::string& card_root);

    /** One session from its files. Null when its waveform is missing or
     *  refused; any other file that fails is named in `problems` and left out. */
    static std::unique_ptr<ParsedSession> sessionFromFiles(
        const ResventSessionFiles& files, const ResventConfigFiles& config,
        const std::string& device_id, const std::string& device_name,
        std::vector<std::string>* problems = nullptr);

    /** The settings a card's CONFIG states now. `vent_mode` is the session's
     *  own (STAT<ss>) when known; otherwise CONFIG/TCTRL's. Empty when
     *  nothing readable was given. */
    static std::optional<DeviceSettings> settingsFrom(const ResventConfigFiles& config,
                                                      std::optional<int> vent_mode = std::nullopt);
};

/** True for a path that names a file of a Resvent day folder:
 *  .../THERAPY/RECORD/<6 digits>/<2 digits>/STAT or W<dd>_<dd>. */
bool isResventRecordPath(const std::string& path);

}  // namespace cpapdash::parser
