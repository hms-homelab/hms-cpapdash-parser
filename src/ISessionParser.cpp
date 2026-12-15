#include "cpapdash/parser/ISessionParser.h"
#include "cpapdash/parser/EDFParser.h"
#include "cpapdash/parser/ResventParser.h"

#include <algorithm>
#include <cctype>

// Cross-platform directory scanning via std::filesystem (C++17)
#include <filesystem>
#include <map>

namespace cpapdash::parser {

namespace {

namespace fs = std::filesystem;

bool hasSubdirCaseInsensitive(const std::string& parent, const std::string& target) {
    std::error_code ec;
    if (!fs::is_directory(parent, ec)) return false;

    std::string target_lower = target;
    std::transform(target_lower.begin(), target_lower.end(), target_lower.begin(),
                   [](unsigned char c) { return std::tolower(c); });

    for (const auto& entry : fs::directory_iterator(parent, ec)) {
        if (!entry.is_directory(ec)) continue;
        std::string name = entry.path().filename().string();
        std::string name_lower = name;
        std::transform(name_lower.begin(), name_lower.end(), name_lower.begin(),
                       [](unsigned char c) { return std::tolower(c); });
        if (name_lower == target_lower) return true;
    }
    return false;
}

bool hasFileWithExtension(const std::string& dir_path, const std::string& ext) {
    std::error_code ec;
    if (!fs::is_directory(dir_path, ec)) return false;

    for (const auto& entry : fs::directory_iterator(dir_path, ec)) {
        if (!entry.is_regular_file(ec)) continue;
        std::string name = entry.path().filename().string();
        if (name.size() > ext.size() &&
            name.compare(name.size() - ext.size(), ext.size(), ext) == 0) {
            return true;
        }
    }
    return false;
}

std::string toLower(const std::string& s) {
    std::string out = s;
    std::transform(out.begin(), out.end(), out.begin(),
                   [](unsigned char c) { return std::tolower(c); });
    return out;
}

std::string basenameOf(const std::string& path) {
    auto slash = path.find_last_of("/\\");
    return slash == std::string::npos ? path : path.substr(slash + 1);
}

bool endsWithCI(const std::string& s, const std::string& suffix_lower) {
    if (s.size() < suffix_lower.size()) return false;
    return toLower(s.substr(s.size() - suffix_lower.size())) == suffix_lower;
}

// BMC / React Health-3B Luna identity file: the serial number as an eight-
// character base name, ".usr" (docs/BMC_FORMAT.md). The RESmart GII serial has
// the shape "16C01034"; a G2S writes eight digits ("12345678"), which the old
// \d\dC\d{5} rule refused, so a real G2S card was detected as nothing. At least
// six digits keeps an unrelated eight-letter ".usr" from naming the brand.
bool isBmcUsrFilename(const std::string& filename) {
    std::string base = basenameOf(filename);
    if (base.size() != 12 || base[8] != '.') return false;
    if (toLower(base.substr(9)) != "usr") return false;
    int digits = 0;
    for (int i = 0; i < 8; ++i) {
        const auto c = static_cast<unsigned char>(base[i]);
        if (!std::isalnum(c)) return false;
        if (std::isdigit(c)) ++digits;
    }
    return digits >= 6;
}

// A BMC / React Health Luna G3 card in the newer layout (G3X, docs/BMC_FORMAT.md)
// has no .USR, and its serial is eleven characters. It is named by its files: a
// serial-shaped stem (8 to 12 alphanumerics, at least six digits) with a
// numbered data file AND its .evt, .idx or .set beside it.
bool hasBmcG3xCardFiles(const std::vector<std::string>& filenames) {
    std::map<std::string, int> seen;  // stem -> bit 1: numbered file, bit 2: .evt/.idx/.set
    for (const auto& f : filenames) {
        const std::string base = basenameOf(f);
        const auto dot = base.find_last_of('.');
        if (dot == std::string::npos || dot < 8 || dot > 12) continue;
        const std::string ext = toLower(base.substr(dot + 1));
        int digits = 0;
        bool alnum = true;
        for (size_t i = 0; i < dot; ++i) {
            const auto c = static_cast<unsigned char>(base[i]);
            if (!std::isalnum(c)) alnum = false;
            if (std::isdigit(c)) ++digits;
        }
        if (!alnum || digits < 6) continue;
        const bool numbered = ext.size() == 3 && std::isdigit(static_cast<unsigned char>(ext[0])) &&
                              std::isdigit(static_cast<unsigned char>(ext[1])) &&
                              std::isdigit(static_cast<unsigned char>(ext[2]));
        const bool beside = ext == "evt" || ext == "idx" || ext == "set";
        if (!numbered && !beside) continue;
        int& bits = seen[base.substr(0, dot)];
        bits |= numbered ? 1 : 2;
        if (bits == 3) return true;
    }
    return false;
}

// Philips Respironics identity manifest: Properties.txt (format v2), PROP.TXT
// (DreamStation 1 on v3 firmware) or PROP.BIN (DreamStation 2, encrypted or not).
// docs/PHILIPS_FORMAT.md sections 2 and 9.1.
bool isPropertiesTxtFilename(const std::string& filename) {
    const std::string name = toLower(basenameOf(filename));
    return name == "properties.txt" || name == "prop.txt" || name == "prop.bin";
}

// "DATA_7" and the like -- a Sefam session folder.
bool isSefamSessionFolderName(const std::string& name) {
    const std::string n = toLower(name);
    if (n.rfind("data_", 0) != 0 || n.size() <= 5) return false;
    for (size_t i = 5; i < n.size(); ++i)
        if (!std::isdigit(static_cast<unsigned char>(n[i]))) return false;
    return true;
}

// Sefam S.Box session manifest: "DATA_<n>/DATA_<n>.INI".
//
// A bare ".ini" is far too common a name to gate a brand on. What makes this one
// safe is that the file is named after the folder holding it, so the pair is the
// signature rather than the extension. Where the caller passed a bare filename
// with no directory component there is nothing to cross-check against, and the
// "DATA_<digits>" stem alone carries it.
bool isSefamSessionIniPath(const std::string& path) {
    const std::string base = basenameOf(path);
    if (!endsWithCI(base, ".ini")) return false;

    const std::string stem = base.substr(0, base.size() - 4);
    if (!isSefamSessionFolderName(stem)) return false;

    auto slash = path.find_last_of("/\\");
    if (slash == std::string::npos) return true;  // no parent to check

    std::string parent = path.substr(0, slash);
    auto up = parent.find_last_of("/\\");
    if (up != std::string::npos) parent = parent.substr(up + 1);

    return toLower(parent) == toLower(stem);
}

// Directory-scoped version of a per-filename predicate (shallow, non-recursive --
// matches the existing hasFileWithExtension/hasSubdirCaseInsensitive scope).
bool hasMatchingFilename(const std::string& dir_path, bool (*pred)(const std::string&)) {
    std::error_code ec;
    if (!fs::is_directory(dir_path, ec)) return false;
    for (const auto& entry : fs::directory_iterator(dir_path, ec)) {
        if (!entry.is_regular_file(ec)) continue;
        if (pred(entry.path().filename().string())) return true;
    }
    return false;
}

// A Sefam session folder sits two levels down from the card root
// (<model>/<serial>/DATA_<n>/), so unlike every other brand here it cannot be
// found by looking in one directory. Three levels reaches it from the card root,
// from the serial folder, and from the session folder itself, which are the three
// places a caller plausibly points at.
constexpr int kSefamSearchDepth = 3;

bool hasSefamSessionFolder(const std::string& dir_path, int depth) {
    std::error_code ec;
    if (depth < 0 || !fs::is_directory(dir_path, ec)) return false;

    // The folder we were handed may be the session folder.
    const std::string self = fs::path(dir_path).filename().string();
    if (isSefamSessionFolderName(self) &&
        fs::is_regular_file(fs::path(dir_path) / (self + ".INI"), ec)) return true;
    if (isSefamSessionFolderName(self) &&
        fs::is_regular_file(fs::path(dir_path) / (self + ".ini"), ec)) return true;

    for (const auto& entry : fs::directory_iterator(dir_path, ec)) {
        if (!entry.is_directory(ec)) continue;
        if (hasSefamSessionFolder(entry.path().string(), depth - 1)) return true;
    }
    return false;
}

} // anonymous namespace

DeviceManufacturer detectManufacturer(const std::vector<std::string>& filenames) {
    bool has_wmedf = false, has_sefam_ini = false, has_bmc_usr = false;
    bool has_properties = false, has_edf = false, has_resvent = false;
    for (const auto& f : filenames) {
        if (!has_resvent && isResventRecordPath(f)) has_resvent = true;
        if (!has_wmedf && endsWithCI(f, ".wmedf")) has_wmedf = true;
        if (!has_sefam_ini && isSefamSessionIniPath(f)) has_sefam_ini = true;
        if (!has_bmc_usr && isBmcUsrFilename(f)) has_bmc_usr = true;
        if (!has_properties && isPropertiesTxtFilename(f)) has_properties = true;
        if (!has_edf && endsWithCI(basenameOf(f), ".edf")) has_edf = true;
    }
    if (has_wmedf) return DeviceManufacturer::LOWENSTEIN;
    if (has_sefam_ini) return DeviceManufacturer::SEFAM;
    if (has_bmc_usr) return DeviceManufacturer::BMC;
    if (has_properties) return DeviceManufacturer::PHILIPS;
    if (hasBmcG3xCardFiles(filenames)) return DeviceManufacturer::BMC;
    if (has_resvent) return DeviceManufacturer::RESVENT;
    if (has_edf) return DeviceManufacturer::RESMED;
    return DeviceManufacturer::UNKNOWN;
}

namespace {

// A card root, or its THERAPY folder, or one of its day folders.
bool hasResventRecord(const std::string& data_dir) {
    std::error_code ec;
    for (const fs::path& root : {fs::path(data_dir), fs::path(data_dir) / ".."}) {
        const fs::path record = root / "THERAPY" / "RECORD";
        for (const auto& month : fs::directory_iterator(record, ec)) {
            if (!month.is_directory(ec)) continue;
            std::error_code ec2;
            for (const auto& day : fs::directory_iterator(month.path(), ec2)) {
                if (!day.is_directory(ec2)) continue;
                std::error_code ec3;
                for (const auto& file : fs::directory_iterator(day.path(), ec3))
                    if (isResventRecordPath(file.path().generic_string())) return true;
            }
        }
    }
    // A day folder handed on its own: THERAPY/RECORD/<yyyymm>/<dd>.
    for (const auto& file : fs::directory_iterator(data_dir, ec))
        if (isResventRecordPath(fs::absolute(file.path(), ec).generic_string())) return true;
    return false;
}

}  // namespace

DeviceManufacturer detectManufacturer(const std::string& data_dir) {
    if (hasFileWithExtension(data_dir, ".wmedf")) return DeviceManufacturer::LOWENSTEIN;
    if (hasSefamSessionFolder(data_dir, kSefamSearchDepth)) return DeviceManufacturer::SEFAM;
    if (hasMatchingFilename(data_dir, isBmcUsrFilename)) return DeviceManufacturer::BMC;
    if (hasMatchingFilename(data_dir, isPropertiesTxtFilename)) return DeviceManufacturer::PHILIPS;
    {
        std::vector<std::string> names;
        std::error_code ec;
        if (fs::is_directory(data_dir, ec))
            for (const auto& entry : fs::directory_iterator(data_dir, ec))
                if (entry.is_regular_file(ec)) names.push_back(entry.path().filename().string());
        if (hasBmcG3xCardFiles(names)) return DeviceManufacturer::BMC;
    }
    if (hasResventRecord(data_dir)) return DeviceManufacturer::RESVENT;
    if (hasSubdirCaseInsensitive(data_dir, "DATALOG") || hasFileWithExtension(data_dir, ".edf"))
        return DeviceManufacturer::RESMED;
    return DeviceManufacturer::UNKNOWN;
}

/**
 * ResMedParser - Wraps the static EDFParser API behind ISessionParser.
 */
class ResMedParser : public ISessionParser {
public:
    std::unique_ptr<ParsedSession> parseSession(
        const std::string& session_dir,
        const std::string& device_id,
        const std::string& device_name,
        std::optional<std::chrono::system_clock::time_point> session_start) override
    {
        auto session = EDFParser::parseSession(session_dir, device_id, device_name, session_start);
        if (session) {
            session->manufacturer = DeviceManufacturer::RESMED;
        }
        return session;
    }

    std::unique_ptr<ParsedSession> parseSessionFromBuffers(
        const std::map<std::string, std::pair<const uint8_t*, size_t>>& buffers,
        const std::string& device_id,
        const std::string& device_name,
        const std::string& session_start_str) override
    {
        // Map from generic buffer map to EDFParser's positional buffer API
        const uint8_t* brp = nullptr; size_t brp_len = 0;
        const uint8_t* pld = nullptr; size_t pld_len = 0;
        const uint8_t* sad = nullptr; size_t sad_len = 0;
        const uint8_t* eve = nullptr; size_t eve_len = 0;

        for (const auto& [key, buf] : buffers) {
            std::string k = key;
            std::transform(k.begin(), k.end(), k.begin(),
                           [](unsigned char c) { return std::toupper(c); });
            if (k.find("BRP") != std::string::npos) { brp = buf.first; brp_len = buf.second; }
            else if (k.find("PLD") != std::string::npos) { pld = buf.first; pld_len = buf.second; }
            else if (k.find("SAD") != std::string::npos) { sad = buf.first; sad_len = buf.second; }
            else if (k.find("EVE") != std::string::npos) { eve = buf.first; eve_len = buf.second; }
        }

        auto session = EDFParser::parseSessionFromBuffers(
            brp, brp_len, pld, pld_len, sad, sad_len, eve, eve_len,
            device_id, device_name, session_start_str);

        if (session) {
            session->manufacturer = DeviceManufacturer::RESMED;
        }
        return session;
    }

    DeviceManufacturer manufacturer() const override {
        return DeviceManufacturer::RESMED;
    }
};

// ── Factory functions ────────────────────────────────────────────────────────

std::unique_ptr<ISessionParser> createParser(const std::string& data_dir) {
    return createParser(detectManufacturer(data_dir));
}

std::unique_ptr<ISessionParser> createParser(DeviceManufacturer manufacturer) {
    switch (manufacturer) {
        case DeviceManufacturer::RESMED:
            return std::make_unique<ResMedParser>();

        case DeviceManufacturer::LOWENSTEIN:
#ifdef CPAPDASH_WITH_LOWENSTEIN
        {
            extern std::unique_ptr<ISessionParser> createLowensteinParser();
            return createLowensteinParser();
        }
#else
            return nullptr;
#endif

        case DeviceManufacturer::SEFAM:
#ifdef CPAPDASH_WITH_SEFAM
        {
            extern std::unique_ptr<ISessionParser> createSefamParser();
            return createSefamParser();
        }
#else
            return nullptr;
#endif

        case DeviceManufacturer::BMC:
#ifdef CPAPDASH_WITH_BMC
        {
            extern std::unique_ptr<ISessionParser> createBmcParser();
            return createBmcParser();
        }
#else
            return nullptr;
#endif

        case DeviceManufacturer::PHILIPS:
#ifdef CPAPDASH_WITH_PHILIPS
        {
            extern std::unique_ptr<ISessionParser> createPhilipsParser();
            return createPhilipsParser();
        }
#else
            return nullptr;
#endif

        case DeviceManufacturer::RESVENT:
        {
            extern std::unique_ptr<ISessionParser> createResventParser();
            return createResventParser();
        }

        default:
            return nullptr;
    }
}

} // namespace cpapdash::parser
