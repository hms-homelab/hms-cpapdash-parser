#pragma once

#include <string>
#include <vector>
#include <chrono>
#include <cstdint>

namespace cpapdash::parser {

/**
 * Raw EDF signal descriptor (parsed from header)
 */
struct EDFSignal {
    std::string label;
    std::string transducer;
    std::string phys_dim;
    double phys_min = 0;
    double phys_max = 0;
    int dig_min = 0;
    int dig_max = 0;
    int samples_per_record = 0;
    std::string reserved;
    int bytes_per_sample = 2;  // 2 = standard EDF (16-bit), 1 = WMEDF (8-bit)
    // Computed scaling: physical = digital * scale + offset
    double scale = 1.0;
    double offset = 0.0;
};

/**
 * EDF+ annotation entry
 */
struct EDFAnnotation {
    double onset_sec;       // Seconds from recording start
    double duration_sec;    // Duration in seconds (-1 if unused)
    std::string description;
};

/**
 * Raw EDF file reader -- tolerant of ResMed non-standard files.
 *
 * edflib 1.27 rejects ResMed CPAP files (empty phys_dim on Crc16 signal,
 * EDF+D with 0-second datarecords). This reader handles those quirks and
 * also handles incomplete/growing files (partial last data record).
 *
 * Supports both file-based and memory-buffer-based opening.
 */
class EDFFile {
public:
    // Header fields
    std::string patient;
    std::string recording;
    int start_year = 0, start_month = 0, start_day = 0;
    int start_hour = 0, start_minute = 0, start_second = 0;
    int header_bytes = 0;
    std::string reserved;       // "EDF+C", "EDF+D", or empty for plain EDF
    int num_records_header = 0; // From header (-1 means unknown/recording)
    double record_duration = 0; // Seconds per data record
    int num_signals = 0;
    std::vector<EDFSignal> signals;

    // Computed
    int record_size_bytes = 0;  // Bytes per data record (all signals)
    int actual_records = 0;     // Records actually present in file
    int extra_records = 0;      // Records beyond header declaration
    bool complete = false;      // true if actual_records == num_records_header
    bool growing = false;       // true if actual_records > num_records_header

    /** Open from file path. */
    bool open(const std::string& filepath);

    /** Open from memory buffer. Copies data internally. */
    bool open(const uint8_t* data, size_t len);

    /** Read all physical samples for one signal. Returns sample count. */
    int readSignal(int signal_idx, std::vector<double>& out);

    /** Read EDF+ annotations from annotation signal(s). */
    std::vector<EDFAnnotation> readAnnotations();

    /** Get recording start as system_clock time_point. */
    std::chrono::system_clock::time_point getStartTime() const;

    /** Find signal index whose label contains partial_label (-1 if not found). */
    int findSignal(const std::string& partial_label) const;

    /** Find signal index whose label matches exactly (after trimming). -1 if not found. */
    int findSignalExact(const std::string& label) const;

    /**
     * Find signal index whose label STARTS WITH prefix (-1 if not found).
     *
     * findSignal() is a substring match that returns the first hit in signal
     * order, which makes it unusable for a label that is a suffix of another
     * one on the same file. A ResMed PLD carries MaskPress.2s, Press.2s and
     * EprPress.2s in that order, so findSignal("Press") hands back the MASK
     * pressure and looks like it worked. Anchoring at the start separates them:
     * only Press.2s begins with "Press".
     */
    int findSignalPrefix(const std::string& prefix) const;

    bool isEDFPlus() const { return reserved.find("EDF+") != std::string::npos; }

    /**
     * Path this file was opened from, empty when it came from a buffer.
     *
     * Exposed because a ResMed checkpoint's NAME is a more reliable clock than
     * its header: an AirSense 10 was observed writing header date 29.06.26 into
     * 20260706_195339_BRP.edf, a full week behind. Anything that needs to place
     * a file on a timeline should prefer the name and keep the header as the
     * fallback for buffer-mode reads, which have no name to read.
     */
    const std::string& filepath() const { return filepath_; }

    // ── records that carry no data ──────────────────────────────────────────
    //
    // A file put together from a card's captured sectors can have a record
    // whose bytes were never read correctly. Whoever builds the file keeps it
    // ONE file and writes that record as the no-data marker: every 16-bit
    // word of the record, its checksum included, is 0x8000. No machine writes
    // such a record. It keeps its place in time and holds nothing: the
    // records before it and after it are read as two stretches with a break
    // between them, exactly as two checkpoint files are.

    //
    // The marker can also stand for single samples inside a real record: a
    // writer that had a last record's worth of samples short (EDFWriter) pads
    // each signal's missing samples with 0x8000. A sample is that marker only
    // where 0x8000 (int16 -32768) lies below the signal's digital minimum, so
    // it can never be a value the signal carries (a Crc16, whose range is the
    // whole int16, is never read as one). Such a record ends its stretch, and
    // dataSamples() reads each signal up to its first marker sample in it:
    // the samples before it are the record's data, and nothing after it in
    // that record is read. No machine writes such a sample either.

    /// Each stretch of records that carry data, as {first record, count}, in
    /// order. One stretch covering the file when no record is a marker; none
    /// when the file has no record or every record is one. A record with
    /// marker samples among real ones is the last record of its stretch.
    std::vector<std::pair<int, int>> dataRuns() const;

    /// How many of signal `signal_idx`'s samples in the window carry data:
    /// all of them (actual_records * samples_per_record), less those of the
    /// window's last record from the signal's first marker sample on. A last
    /// record that is a marker entirely is counted whole, as readSignal()
    /// reads it.
    int dataSamples(int signal_idx) const;

    /// Limits every read to `count` records from `first_record`: readSignal
    /// returns those, actual_records is `count`, and getStartTime() and
    /// windowShift() move on by the records before. setWindow(0, n) with the
    /// file's own record count undoes it.
    void setWindow(int first_record, int count);

    /// How far into the file the window starts.
    std::chrono::seconds windowShift() const;

private:
    int first_record_ = 0;
    std::string filepath_;
    std::vector<uint8_t> buffer_;  // For memory-buffer mode
    bool from_buffer_ = false;

    static std::string trimField(const char* data, int len);

    /** Parse header from raw bytes. file_size is total available bytes. */
    bool parseHeader(const char* raw, long long file_size);

    /** Read bytes from the backing store (file or buffer). */
    bool readBytes(long long offset, char* dest, size_t count) const;

    /** Every 16-bit word of the record 0x8000 (the no-data record). */
    static bool wholeMarker(const std::vector<char>& rec);

    /** Index within the record of signal `s`'s first marker sample, -1 for none. */
    int firstMarkerSample(const std::vector<char>& rec, int s) const;
};

} // namespace cpapdash::parser
