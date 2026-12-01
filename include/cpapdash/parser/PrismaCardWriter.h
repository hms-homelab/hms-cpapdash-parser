#pragma once
//
// Löwenstein prisma files written as the machine writes them (SDD-015).
//
// Three jobs, one place, so CpapDash and hms-cpap cannot drift apart:
//
//  1. A night read only over Bluetooth (no card) is written as the card tree a
//     prisma SMART max writes, so OSCAR and SleepHQ can take it:
//       config.pscfg, statistic.psstat, Upload_<serial>.pscloud at the root,
//       <10-digit serial>/<sleep day>/<NNNN>/signal_NNN.wmedf + event_NNN.xml.
//     It is REDUCED and says so: the WMEDF holds only what Bluetooth measured
//     (Pressure, LeakFlowBreath, BreathFrequency; no flow), the event file holds
//     the settings and the run's start and end markers (no respiratory event:
//     Bluetooth gives no event times), and one XML comment line names it.
//  2. A night we hold card files for is exported from those bytes, unchanged, at
//     the path the machine wrote. Only what is missing is added.
//  3. A prisma Line's containers: therapy.pdat and config.pcfg are plain ZIPs of
//     the machine's mnt/flash/ tree.
//
// Nothing here opens a socket, a database or a clock: callers hand in data and
// get back paths and bytes. Every tree is checked by reading it back with
// PrismaParser in the tests (the round-trip rule).
//
// Formats are from our own parser, the real files we hold and SleepHQ's public
// pages, never from any other reader's source.
//
#ifdef CPAPDASH_WITH_LOWENSTEIN

#include <cstddef>
#include <cstdint>
#include <map>
#include <optional>
#include <string>
#include <vector>

namespace cpapdash::parser {

/// Card-root-relative path -> file bytes. Paths use '/'.
struct PrismaTree {
    std::map<std::string, std::vector<uint8_t>> files;
    std::vector<std::string> warnings;
    std::string error;   ///< non-empty: nothing usable was made
    bool ok() const { return error.empty(); }
};

/// One second of the live line (`onlinevalues_set`), on the MACHINE's wall clock
/// (SDD-015 W6). `machine_ms` is the machine's local time written as an epoch,
/// the way the machine writes its own epochs. Every field is as sent: `p` is
/// hPa x 100, `bf` breaths/min, `lfm` the raw mean leak.
struct PrismaBleSecond {
    int64_t machine_ms = 0;
    std::optional<int> p, bf, lfm, ml, ssr, ssrt, tbf;
};

/// One therapy run: `therapy_set` "therapy" to "idle", machine wall clock.
struct PrismaBleRun {
    int64_t start_machine_ms = 0;
    int64_t end_machine_ms = 0;          ///< 0 when the stop was not heard
    std::vector<PrismaBleSecond> seconds;
};

/// A night read only over Bluetooth.
struct PrismaBleNight {
    std::string serial;          ///< `device_ident` DSN; padded to 10 digits for the folder
    std::string sleep_day;       ///< YYYYMMDD; empty = from the first run (noon to noon)
    std::vector<PrismaBleRun> runs;
    std::string configuration;   ///< the exact JSON string received (bundle's, else configuration_set)
    std::string statistics;      ///< the exact statistics JSON string from the bundle; may be empty
    std::string bundle;          ///< the sd2cloud text, NUL padding removed; may be empty
    /// W5: the bundle was shown byte-identical to the card's own .pscloud. Only
    /// then is Upload_<serial>.pscloud written.
    bool bundle_matches_card = false;
};

struct PrismaWriteOptions {
    int first_folder = 9000;   ///< W7: <NNNN> of written runs, a range the machine is not seen to use
    int first_run = 900;       ///< W7: NNN of the first written run of the sleep day
    int max_gap_seconds = 10;  ///< W9: a longer gap ends the run's file and starts a new one
    bool mark_reduced = true;  ///< W8: the one XML comment line
};

/// One WMEDF channel, with every header field as the text the machine writes.
struct WmedfChannel {
    std::string label, transducer, unit, phys_min, phys_max;
    int dig_min = 0, dig_max = 255;
    int samples_per_record = 1;
    int width = 1;                 ///< bytes per sample: the "#1" / "#2" marker
    std::vector<int> samples;      ///< digital values, samples_per_record per record
};

/// A file the caller holds, at the path the machine wrote it (card_path).
struct PrismaHeldFile {
    std::string card_path;
    std::vector<uint8_t> bytes;
};

class PrismaCardWriter {
public:
    // ── whole trees ───────────────────────────────────────────────────────────

    /// A Bluetooth-only night as a SMART max card tree (SDD-015 §5.3).
    static PrismaTree smartFromBle(const PrismaBleNight& night,
                                   const PrismaWriteOptions& options = {});

    /// A night from the machine's own files, unchanged at their card paths, plus
    /// any SMART max root file it lacks taken from `ble` (when given). The held
    /// copy always wins (SDD-015 §5.2).
    static PrismaTree fromHeld(const std::vector<PrismaHeldFile>& held,
                               const PrismaBleNight* ble = nullptr);

    /// A prisma Line's containers from its held files (SDD-015 §5.7, W14).
    /// `held` are the files of the mnt/flash/ tree; a held file whose card_path
    /// does not start with mnt/flash/ is placed by `linePath` from its name and
    /// `date`. Gives "therapy.pdat" and, when it can, "config.pcfg" (the held
    /// one, else built from the conf tree, with a warning).
    static PrismaTree lineContainers(const std::vector<PrismaHeldFile>& held,
                                     const std::string& date,
                                     const std::optional<std::vector<uint8_t>>& held_pcfg = {});

    /// Where a Line file sits inside its container, from its name and night;
    /// "" when it cannot be placed.
    static std::string linePath(const std::string& filename, const std::string& date);

    // ── single files ──────────────────────────────────────────────────────────

    /// A WMEDF: the 256-byte header, 256 bytes per channel, then the records.
    /// `start_machine_ms` is the machine's wall clock written as an epoch.
    /// Every channel must hold records x samples_per_record samples.
    static std::vector<uint8_t> wmedf(const std::vector<WmedfChannel>& channels,
                                      int64_t start_machine_ms, std::string* error = nullptr);

    /// The SMART max's own header for one of its 12 labels, empty samples;
    /// nullopt for a label it does not write. "BreathFrequency" is the prisma
    /// Line's header (the SMART max has no breathing-rate channel; SDD-015 W3).
    static std::optional<WmedfChannel> channelLayout(const std::string& label);

    /// The run's event file (SDD-015 §5.5): settings from `configuration`'s cfg,
    /// 1230 at the start, 1231 at `end_tenths`, no respiratory event.
    static std::string eventXml(int64_t start_machine_ms, int end_tenths,
                                const std::string& configuration, bool mark_reduced);

    /// The `cfg` map of a configuration JSON (integers only); empty when absent.
    static std::map<int, long long> configurationCfg(const std::string& configuration_json);

    /// A ZIP of `files` (STORE, CRC-32, UTF-8 names, no comment; SDD-015 W2).
    /// Entries in map order; `stamp_machine_ms` (0 = 1980-01-01) dates every entry.
    static std::vector<uint8_t> zip(const std::map<std::string, std::vector<uint8_t>>& files,
                                    int64_t stamp_machine_ms = 0);

    /// Writes a tree under `card_root`, creating folders. False and `error` on
    /// the first failure.
    static bool write(const PrismaTree& tree, const std::string& card_root,
                      std::string* error = nullptr);

    // ── clocks and names ──────────────────────────────────────────────────────

    /// `base_datetime_set` ("YYYYMMDDhhmmss,<offset s>") read at `reader_utc_ms`:
    /// the milliseconds to ADD to a reader UTC time to get the machine's wall
    /// clock as an epoch (SDD-015 W6). nullopt when the text is not that shape.
    static std::optional<int64_t> machineClockShiftMs(const std::string& base_datetime,
                                                      int64_t reader_utc_ms);

    /// The sleep day (noon to noon) of a machine wall-clock instant, YYYYMMDD.
    static std::string sleepDay(int64_t machine_ms);

    /// The serial folder: digits only, left-padded with zeros to 10.
    static std::string serialFolder(const std::string& serial);

    /// The digits of `serial` without leading zeros (Upload_<serial>.pscloud).
    static std::string shortSerial(const std::string& serial);

    static uint32_t crc32(const uint8_t* data, size_t len);
};

}  // namespace cpapdash::parser

#endif  // CPAPDASH_WITH_LOWENSTEIN
