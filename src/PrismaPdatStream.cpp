// A prisma LINE's therapy.pdat read while it is still being written
// (ingest SDD-068 D8). See PrismaPdatStream.h for the contract.
#include "cpapdash/parser/PrismaPdatStream.h"

#include <zlib.h>

#include <cstring>

namespace cpapdash::parser {

namespace {

constexpr uint32_t kLocalHeader   = 0x04034b50;  // PK\3\4
constexpr uint32_t kCentralHeader = 0x02014b50;  // PK\1\2
constexpr uint32_t kEndOfCentral  = 0x06054b50;  // PK\5\6
constexpr uint32_t kZip64End      = 0x06064b50;  // PK\6\6
constexpr uint32_t kDescriptor    = 0x08074b50;  // PK\7\8, optional before a data descriptor
constexpr std::size_t kLocalFixed = 30;
constexpr uint16_t kFlagDescriptor = 0x0008;     // bit 3: CRC and sizes come after the data
constexpr uint16_t kStored  = 0;
constexpr uint16_t kDeflate = 8;

uint16_t le16(const uint8_t* p) { return static_cast<uint16_t>(p[0] | (p[1] << 8)); }
uint32_t le32(const uint8_t* p) {
    return static_cast<uint32_t>(p[0]) | (static_cast<uint32_t>(p[1]) << 8) |
           (static_cast<uint32_t>(p[2]) << 16) | (static_cast<uint32_t>(p[3]) << 24);
}

uint32_t crcOf(const std::string& s) {
    return static_cast<uint32_t>(
        ::crc32(0L, reinterpret_cast<const Bytef*>(s.data()), static_cast<uInt>(s.size())));
}

/// What inflating one entry's raw deflate stream came to.
struct Inflated {
    bool        ended = false;   ///< Z_STREAM_END reached
    std::size_t consumed = 0;    ///< compressed bytes the stream took (meaningful when ended)
    std::string error;           ///< corrupt, not merely short
};

/// Inflate raw deflate from `in[0, avail)` into `out`, as far as it goes.
Inflated inflateSoFar(const uint8_t* in, std::size_t avail, std::string& out) {
    Inflated r;
    z_stream zs;
    std::memset(&zs, 0, sizeof zs);
    if (inflateInit2(&zs, -MAX_WBITS) != Z_OK) {
        r.error = "inflate init failed";
        return r;
    }
    zs.next_in  = const_cast<Bytef*>(in);
    zs.avail_in = static_cast<uInt>(avail);
    unsigned char buf[16384];
    for (;;) {
        zs.next_out  = buf;
        zs.avail_out = sizeof buf;
        const int rc = inflate(&zs, Z_NO_FLUSH);
        out.append(reinterpret_cast<const char*>(buf), sizeof buf - zs.avail_out);
        if (rc == Z_STREAM_END) {
            r.ended = true;
            r.consumed = static_cast<std::size_t>(zs.total_in);
            break;
        }
        if (rc == Z_OK) {
            if (zs.avail_in == 0 && zs.avail_out != 0) break;   // every byte used: so far
            continue;                                           // more output pending
        }
        if (rc == Z_BUF_ERROR) break;                           // needs bytes not yet here
        r.error = std::string("corrupt deflate stream: ") + (zs.msg ? zs.msg : "inflate failed");
        break;
    }
    inflateEnd(&zs);
    return r;
}

}  // namespace

PdatSoFar readPdatSoFar(const uint8_t* data, std::size_t size) {
    PdatSoFar out;
    if (!data) return out;
    std::size_t at = 0;
    while (at + 4 <= size) {
        const uint32_t sig = le32(data + at);
        if (sig == kCentralHeader || sig == kEndOfCentral || sig == kZip64End) {
            out.central_directory = true;
            return out;
        }
        if (sig != kLocalHeader) {
            out.error = "not a local file header at offset " + std::to_string(at);
            return out;
        }
        if (at + kLocalFixed > size) return out;             // header not whole yet
        const uint8_t* h = data + at;
        const uint16_t flags  = le16(h + 6);
        const uint16_t method = le16(h + 8);
        const uint32_t crc    = le32(h + 14);
        const uint32_t csize  = le32(h + 18);
        const uint32_t usize  = le32(h + 22);
        const uint16_t nlen   = le16(h + 26);
        const uint16_t xlen   = le16(h + 28);
        const std::size_t data_at = at + kLocalFixed + nlen + xlen;
        if (data_at > size) return out;                      // name or extra not whole yet

        const bool descriptor = (flags & kFlagDescriptor) != 0;
        if (!descriptor && (csize == 0xFFFFFFFFu || usize == 0xFFFFFFFFu)) {
            out.error = "zip64 entry at offset " + std::to_string(at) + " is not supported";
            return out;
        }
        PdatEntrySoFar e;
        e.name.assign(reinterpret_cast<const char*>(h + kLocalFixed), nlen);
        const std::size_t have = size - data_at;

        std::size_t used = 0;   // compressed bytes of this entry, once it ended
        if (method == kStored) {
            if (descriptor) {
                out.error = "stored entry with a data descriptor at offset " + std::to_string(at) +
                            " is not supported";
                return out;
            }
            const std::size_t take = have < csize ? have : csize;
            e.data.assign(reinterpret_cast<const char*>(data + data_at), take);
            e.complete = take == csize;
            used = csize;
        } else if (method == kDeflate) {
            const std::size_t avail = descriptor ? have : (have < csize ? have : csize);
            const Inflated r = inflateSoFar(data + data_at, avail, e.data);
            if (!r.error.empty()) {
                out.error = e.name + ": " + r.error;
                return out;
            }
            if (!r.ended && !descriptor && have >= csize) {
                out.error = e.name + ": its compressed size ended before its deflate stream";
                return out;
            }
            e.complete = r.ended;
            used = r.consumed;
        } else {
            out.error = e.name + ": compression method " + std::to_string(method) +
                        " is not supported";
            return out;
        }

        if (!e.complete) {                                    // the bytes stop in this entry
            out.entries.push_back(std::move(e));
            return out;
        }
        std::size_t next = data_at + used;
        if (descriptor) {
            // CRC-32, then the two sizes, after an optional PK\7\8.
            const bool signed_dd = next + 4 <= size && le32(data + next) == kDescriptor;
            const std::size_t dd_len = signed_dd ? 16 : 12;
            if (next + dd_len > size) {                       // the descriptor not here yet
                out.entries.push_back(std::move(e));
                return out;
            }
            const uint8_t* dd = data + next + (signed_dd ? 4 : 0);
            e.crc_known = true;
            e.crc_ok    = crcOf(e.data) == le32(dd);
            next += dd_len;
        } else {
            e.crc_known = true;
            e.crc_ok    = crcOf(e.data) == crc;
        }
        out.entries.push_back(std::move(e));
        at = next;
    }
    return out;
}

}  // namespace cpapdash::parser
