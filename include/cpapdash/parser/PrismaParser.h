#pragma once

#ifdef CPAPDASH_WITH_LOWENSTEIN

#include "cpapdash/parser/ISessionParser.h"
#include "cpapdash/parser/Models.h"
#include <string>
#include <memory>
#include <optional>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <map>
#include <vector>

namespace cpapdash::parser {

struct PrismaDeviceInfo {
    std::string serial_number;
    int device_type = 0;
    std::string fw_version;
    std::string fw_build;
    int hw_version = 0;
};

/**
 * A growing signal_NNN.wmedf read from where the last read stopped (ingest
 * SDD-064 §3.2). A prisma appends whole records to the open run's signal file
 * while it records; the caller keeps `records` and hands it back as
 * `from_record` with the next, longer copy of the file.
 *
 * The record size comes from the file's own header (the sum of every
 * channel's samples per record times its sample width), never from a constant.
 *
 * Minutes are aligned to the recording start, as the whole-file parse aligns
 * them, so a minute read in two halves comes out the same as read at once: the
 * read starts at the first record of the minute `from_record` falls in. The
 * last minute is partial until its 60th record lands.
 */
struct PrismaSignalTail {
    int header_bytes = 0;
    int record_bytes = 0;            ///< one data record, every channel
    double record_seconds = 0;       ///< the header's record duration
    long long first_record = 0;      ///< the first record this read covers (minute-aligned)
    long long records = 0;           ///< whole records in the file now: the next `from_record`
    /// The file is shorter than `from_record` said: a new file under the same
    /// name, read from its first record.
    bool restarted = false;
    std::chrono::system_clock::time_point start;   ///< the header's recording start
    /// Every minute the read covers, in order (minute-aligned, see above).
    std::vector<BreathingSummary> minutes;
    /// How many of `minutes`, from the front, hold all 60 records.
    int complete_minutes = 0;
    /// One per record from `from_record` on that carries SpO2 or a pulse.
    std::vector<VitalSample> vitals;
};

/**
 * A growing event_NNN.xml read from its last complete element (ingest SDD-064
 * §3.2). `consumed` is the byte offset just past the last complete element read
 * (the next `from_offset`). A closing tag is never consumed: a machine that
 * appends its next element where `</desc>` stood is still read from there.
 */
struct PrismaEventTail {
    std::size_t consumed = 0;
    /// The text is shorter than `from_offset` said: a new file, read from 0.
    bool restarted = false;
    /// Every RespEvent completed since `from_offset` that is kept: the mapped
    /// ones and the known-but-unnamed ones (EventType::OTHER, see
    /// isKnownUnnamedRespEventId), in file order.
    std::vector<SleepEvent> events;
    /// The raw RespEventID of each of `events`, in the same order.
    std::vector<int> resp_event_ids;
    /// RespEvents completed since `from_offset` whose id the parser does not
    /// know at all (dropped, as before).
    std::vector<int> unknown_resp_event_ids;
    /// Settings from the DeviceEvents completed since `from_offset`; unset when none.
    std::optional<DeviceSettings> settings;
};

class PrismaParser : public ISessionParser {
public:
    std::unique_ptr<ParsedSession> parseSession(
        const std::string& session_dir,
        const std::string& device_id,
        const std::string& device_name,
        std::optional<std::chrono::system_clock::time_point> session_start = std::nullopt
    ) override;

    std::unique_ptr<ParsedSession> parseSessionFromBuffers(
        const std::map<std::string, std::pair<const uint8_t*, size_t>>& buffers,
        const std::string& device_id,
        const std::string& device_name,
        const std::string& session_start_str = ""
    ) override;

    DeviceManufacturer manufacturer() const override {
        return DeviceManufacturer::LOWENSTEIN;
    }

    static PrismaDeviceInfo parseDeviceXml(const std::string& filepath);
    static bool parseEventXml(const std::string& filepath, ParsedSession& session,
                              std::chrono::system_clock::time_point session_start);
    static bool parseSignalWmedf(const std::string& filepath, ParsedSession& session);

    /// The records of a growing WMEDF from `from_record` on (PrismaSignalTail).
    /// nullopt when the bytes are not a readable WMEDF header.
    static std::optional<PrismaSignalTail> parseSignalTail(const uint8_t* data, size_t size,
                                                           long long from_record);

    /// The elements of a growing event XML from `from_offset` on (PrismaEventTail).
    /// Event times are tenths of a second after `session_start`, as in parseEventXml.
    static PrismaEventTail parseEventTail(const std::string& xml, std::size_t from_offset,
                                          std::chrono::system_clock::time_point session_start);

    /// The EventType of a RespEventID; nullopt for an id the parser does not
    /// know. A known-but-unnamed id (isKnownUnnamedRespEventId) maps to
    /// EventType::OTHER: kept, in no index, never in the AHI.
    static std::optional<EventType> mapRespEventId(int id);

    /// RespEventIDs seen on a real SMART max card whose meaning is not
    /// established (ingest SDD-064 D4): 231, 330, 1008, 1240, 1241, and (SDD-015
    /// W16) 1, 2, 3, 1007, 1101, 1111, 1118, 1126, 1129. They are kept
    /// as EventType::OTHER with the raw id in `details`, out of every index.
    static bool isKnownUnnamedRespEventId(int id);

    /// hms-cpap SDD-085 amendment A: the RespEventIDs named, still OTHER and
    /// out of every index: 1230 "therapy start", 1231 "therapy end".
    /// nullptr for every other id.
    static const char* respEventName(int id);
    static std::optional<int> mapTherapyMode(int prisma_mode);
};

std::unique_ptr<ISessionParser> createLowensteinParser();

} // namespace cpapdash::parser

#endif // CPAPDASH_WITH_LOWENSTEIN
