#pragma once

#ifdef CPAPDASH_WITH_BMC

// The G3X layout's reading, behind BmcParser's public functions. Internal: the
// public API is BmcParser.h, which dispatches on BmcCard::layout.

#include "cpapdash/parser/BmcParser.h"

namespace cpapdash::parser::bmc_g3x {

/** Decode one data file's records onto `card.g3x`, in file order. */
void appendFile(BmcCard& card, const uint8_t* data, size_t len);

/** Sort, drop duplicates, split sessions, read the events. */
void finishCard(BmcCard& card, const std::vector<uint8_t>& evt_file);

std::unique_ptr<ParsedSession> sessionFromCard(const BmcCard& card, const BmcSessionSpan& span,
                                               const std::string& device_id,
                                               const std::string& device_name, BmcNotes* notes,
                                               bool flow_apneas);

std::vector<SleepEvent> flowApneas(const BmcCard& card, const BmcSessionSpan& span,
                                   FlowEventStats* stats);

BmcWaveform waveform(const BmcCard& card, BmcCivilSeconds from, BmcCivilSeconds to);

}  // namespace cpapdash::parser::bmc_g3x

#endif  // CPAPDASH_WITH_BMC
