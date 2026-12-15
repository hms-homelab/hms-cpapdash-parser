#pragma once

#include "cpapdash/parser/Models.h"
#include <string>
#include <memory>
#include <optional>
#include <chrono>
#include <map>
#include <utility>
#include <cstdint>
#include <vector>

namespace cpapdash::parser {

/**
 * ISessionParser - Abstract interface for CPAP session parsing.
 *
 * Implementations:
 *   ResMedParser     - wraps EDFParser (EDF+ files from ResMed AirSense 10/11)
 *   LowensteinParser - Prisma Smart/Line (WMEDF signals + XML events; requires CPAPDASH_WITH_LOWENSTEIN)
 *   PhilipsParser    - PRS1 System One / DreamStation 1 (requires CPAPDASH_WITH_PHILIPS)
 */
class ISessionParser {
public:
    virtual ~ISessionParser() = default;

    /**
     * Parse a session from files on disk.
     *
     * @param session_dir   Directory containing session data files
     * @param device_id     Device identifier for MQTT/DB
     * @param device_name   Human-readable device name
     * @param session_start Optional timestamp hint from filename
     * @return Parsed session, or nullptr on failure
     */
    virtual std::unique_ptr<ParsedSession> parseSession(
        const std::string& session_dir,
        const std::string& device_id,
        const std::string& device_name,
        std::optional<std::chrono::system_clock::time_point> session_start = std::nullopt
    ) = 0;

    /**
     * Parse a session from in-memory buffers.
     *
     * @param buffers       Map of file extension/name -> (data pointer, length)
     * @param device_id     Device identifier
     * @param device_name   Human-readable device name
     * @param session_start Optional session start as string (e.g., "20260206_021037")
     * @return Parsed session, or nullptr on failure
     */
    virtual std::unique_ptr<ParsedSession> parseSessionFromBuffers(
        const std::map<std::string, std::pair<const uint8_t*, size_t>>& buffers,
        const std::string& device_id,
        const std::string& device_name,
        const std::string& session_start_str = ""
    ) = 0;

    /** Which manufacturer this parser handles. */
    virtual DeviceManufacturer manufacturer() const = 0;
};

/**
 * Detect the machine brand from a set of filenames/paths. Filename/path pattern
 * matching ONLY -- no file content is read. Ordered unambiguous-first, first match
 * wins:
 *   1. LOWENSTEIN -- any filename ends ".wmedf"
 *   2. SEFAM      -- a session folder's own manifest, "DATA_<n>/DATA_<n>.ini"
 *                    (the folder and the file share a name, which is what makes
 *                    a bare ".ini" specific enough to gate on)
 *   3. BMC        -- any filename is the serial-named identity file: an
 *                    eight-character alphanumeric base name with at least six
 *                    digits, ".usr" ("16C01034.usr" on a RESmart GII,
 *                    eight digits on a G2S / React Health Luna)
 *   4. PHILIPS    -- any filename is the identity manifest: "properties.txt"
 *                    (format v2), "prop.txt" or "prop.bin" (format v3,
 *                    DreamStation 2); gated on this, not on .001/.002, which
 *                    collide with BMC's raw-data numbering
 *   4b. BMC       -- a Luna G3 card in the newer (G3X) layout, which has no
 *                    .usr: a stem of 8 to 12 alphanumerics with at least six
 *                    digits that names both a ".000".."999" file and a
 *                    ".evt", ".idx" or ".set"
 *   5. RESMED     -- "STR.edf" present, or a DATALOG subdir, or any .edf file
 *   6. else UNKNOWN
 *
 * Detection is broader than parse support: PHILIPS resolves to PhilipsParser
 * only when built with CPAPDASH_WITH_PHILIPS, and BMC has a parser only when
 * built with CPAPDASH_WITH_BMC (otherwise nullptr for either).
 */
DeviceManufacturer detectManufacturer(const std::vector<std::string>& filenames);

/** Directory-walk overload: collects filenames under data_dir, then detects. */
DeviceManufacturer detectManufacturer(const std::string& data_dir);

/**
 * Create a parser by auto-detecting the device type from directory contents
 * (via detectManufacturer(data_dir), then createParser(DeviceManufacturer)).
 *
 * @param data_dir  Root of SD card or data directory
 * @return Parser instance, or nullptr if unrecognized or not parse-supported
 */
std::unique_ptr<ISessionParser> createParser(const std::string& data_dir);

/**
 * Create a parser for a known manufacturer.
 *
 * @return Parser instance, or nullptr if the manufacturer is not compiled in
 *         (LOWENSTEIN, SEFAM, BMC, PHILIPS without their build flags) or has
 *         no parser (UNKNOWN)
 */
std::unique_ptr<ISessionParser> createParser(DeviceManufacturer manufacturer);

} // namespace cpapdash::parser
