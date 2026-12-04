// SPDX-License-Identifier: BSD-3-Clause
#ifndef MOZC_KO_REWRITER_MODE_REPAIR_H_
#define MOZC_KO_REWRITER_MODE_REPAIR_H_

#include <cstddef>
#include <string>
#include <string_view>

namespace mozc::ko_rewriter {

inline constexpr size_t kMaxRepairInputBytes = 256;

// Prepare the shared two-set layout before a time-limited repair.
void PrepareModeRepair();

// Replays ASCII letter keys as standard 두벌식. Preserves all other bytes,
// which also end the active composition. No implicit ㅇ is inserted.
// Returns inputs over kMaxRepairInputBytes unchanged.
std::string QwertyToHangul(std::string_view keys);

// Decomposes modern syllables and jamo into canonical 두벌식 key sequences.
// Hangul characters outside that repertoire and non-Hangul bytes pass through.
// Returns inputs over kMaxRepairInputBytes unchanged.
std::string HangulToQwerty(std::string_view text);

}  // namespace mozc::ko_rewriter

#endif  // MOZC_KO_REWRITER_MODE_REPAIR_H_
