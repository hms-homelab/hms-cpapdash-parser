#pragma once
//
// A prisma LINE's `therapy.pdat`, read while the machine is still writing it
// (ingest SDD-068 D8).
//
// `therapy.pdat` is a plain ZIP the 20A writes to the card root, every entry
// deflate-compressed. A part-written one has no central directory yet, so a
// normal unzip cannot open it. This walks the LOCAL file headers from offset 0
// (`PK\3\4`, name, method, flags) and runs each entry's raw deflate stream
// through a streaming inflater for as many bytes as have arrived. What comes
// out is each entry's content SO FAR:
//
//   - an entry whose deflate stream ended is `complete`, and its CRC-32 is
//     checked against the local header's, or the data descriptor's when the
//     entry has one (flag bit 3: sizes and CRC come AFTER the data);
//   - the entry the bytes stop in is returned with what inflated so far and
//     `complete = false`; that is never an error, it is "so far";
//   - the walk ends at the central directory (`central_directory = true`:
//     the zip is whole, and the ordinary unwrap is the night of record).
//
// Every pass starts again from offset 0 of the newest bytes, so it is right
// whether the machine appends to the file or rewrites it from the start.
// Records and events inside an entry are the caller's: a signal_*.wmedf's
// whole records and an event_*.xml's complete elements come from
// PrismaParser::parseSignalTail / parseEventTail, which hold a partial tail
// for the next pass.
//
// Built only with CPAPDASH_PARSER_WITH_PDAT_STREAM (it needs zlib), so the
// WebAssembly and hms-cpap builds are untouched until they turn it on.

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace cpapdash::parser {

struct PdatEntrySoFar {
    std::string name;          ///< the path inside the zip, as the header names it
    std::string data;          ///< the entry's content inflated so far
    bool        complete = false;   ///< its deflate (or stored) stream ended in the bytes
    bool        crc_known = false;  ///< the expected CRC-32 has arrived (header or descriptor)
    bool        crc_ok    = false;  ///< complete, known, and equal to the content's CRC-32
};

struct PdatSoFar {
    std::vector<PdatEntrySoFar> entries;   ///< in file order
    bool        central_directory = false; ///< the walk reached the central directory
    /// A real format problem (an unknown signature, an unsupported method, a
    /// deflate stream that is corrupt rather than cut short). Empty when the
    /// bytes are only short: running out of bytes is never an error.
    std::string error;
};

/// Read a `therapy.pdat` as far as its bytes go. Never throws; never reads
/// past `size`.
PdatSoFar readPdatSoFar(const uint8_t* data, std::size_t size);

inline PdatSoFar readPdatSoFar(const std::string& bytes) {
    return readPdatSoFar(reinterpret_cast<const uint8_t*>(bytes.data()), bytes.size());
}

}  // namespace cpapdash::parser
