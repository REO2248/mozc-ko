// Copyright 2026, mozc-ko contributors.
// SPDX-License-Identifier: BSD-3-Clause

#ifndef MOZC_KO_TYPO_CORRECTOR_H_
#define MOZC_KO_TYPO_CORRECTOR_H_

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "absl/functional/function_ref.h"
#include "hangul/keycode.h"
#include "hangul/layout.h"
#include "hangul/layout.pb.h"
#include "ko_typo/keyboard_geometry.h"

namespace mozc::ko_typo {

namespace internal {
struct CorrectorTestPeer;
}

struct Candidate {
  std::string word;
  double score;  // Higher is better.
  uint32_t frequency;
  int edit_cost;  // In quarter bits.
};

struct CorrectorOptions {
  static constexpr double kDefaultOriginalMarginBits = 2.25;
  KeyboardGeometry keyboard = KeyboardGeometry::kAnsi;
  // Applied to originals composed solely of modern Hangul syllables.
  // A nonfinite or negative value falls back to the default.
  double original_margin_bits = kDefaultOriginalMarginBits;
  // Applies the physical touch-typing prior for the ANSI two-set layout.
  bool use_touch_typing_costs = true;
};

struct SearchResult {
  std::vector<Candidate> candidates;
  bool timed_out = false;
};

class Vocabulary {
 public:
  // Loads UTF-8 word<TAB>count records with optional # comment lines.
  // Returns null if the data is invalid. Load once and share across layouts.
  static std::shared_ptr<const Vocabulary> FromTsv(std::string_view tsv);
  ~Vocabulary();

  uint32_t Frequency(std::string_view word) const;

 private:
  struct Impl;
  explicit Vocabulary(std::unique_ptr<Impl> impl);
  std::unique_ptr<Impl> impl_;
};

// Construct off the key path to prepare edits for the layout and settings
// used by the caller's composition engine. Suggest can be called concurrently.
class Corrector {
 public:
  static constexpr size_t kMaxStrokes = 32;
  static constexpr size_t kMaxCandidates = 8;
  static constexpr uint32_t kFrequentCount = 5;

  // layout and vocabulary must be non-null.
  Corrector(std::shared_ptr<const hangul::CompiledLayout> layout,
            std::shared_ptr<const Vocabulary> vocabulary,
            const hangul::Options& options = hangul::Options(),
            CorrectorOptions correction = {});
  ~Corrector();

  // Pass the effective writing-key history of one active eojeol, including
  // its already-composed syllables. Treat controls and mode changes as
  // history boundaries. Exclude actual mixed-script or alphanumeric display
  // text at the host, since an unmapped writing key can lack a known value.
  // Replay also rejects letters outside Hangul and digits it can identify.
  // Search returns at most min(limit, kMaxCandidates) scored candidates.
  // A cooperative 2 ms deadline discards all candidates if exhausted.
  SearchResult Search(std::span<const hangul::KeyStroke> keys,
                      size_t limit = 3) const;
  // For live suggestions, the host's displayed text must match the replay and
  // have no vocabulary entry. The caller may have less time than Search's
  // standalone budget.
  SearchResult SearchUnknown(std::span<const hangul::KeyStroke> keys,
                             std::string_view original,
                             std::chrono::steady_clock::time_point deadline,
                             size_t limit,
                             absl::FunctionRef<std::chrono::steady_clock::time_point()> now =
                                 std::chrono::steady_clock::now) const;
  std::vector<Candidate> Suggest(std::span<const hangul::KeyStroke> keys,
                                 size_t limit = 3) const;

 private:
  friend struct internal::CorrectorTestPeer;
  SearchResult SearchWithClock(
      std::span<const hangul::KeyStroke> keys, size_t limit,
      absl::FunctionRef<std::chrono::steady_clock::time_point()> now,
      std::string_view expected = {},
      std::chrono::steady_clock::time_point outer_deadline =
          std::chrono::steady_clock::time_point::max()) const;

  struct Impl;
  std::unique_ptr<const Impl> impl_;
};

}  // namespace mozc::ko_typo

#endif  // MOZC_KO_TYPO_CORRECTOR_H_
