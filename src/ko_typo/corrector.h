// Copyright 2026, mozc-ko contributors.
// SPDX-License-Identifier: BSD-3-Clause

#ifndef MOZC_KO_TYPO_CORRECTOR_H_
#define MOZC_KO_TYPO_CORRECTOR_H_

#include <cstddef>
#include <cstdint>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "hangul/keycode.h"
#include "hangul/layout.h"
#include "hangul/layout.pb.h"

namespace mozc::ko_typo {

struct Candidate {
  std::string word;
  double score;  // Higher is better.
  uint32_t frequency;
  int edit_cost;  // In quarter bits.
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
  static constexpr uint32_t kFrequentCount = 5;

  // layout and vocabulary must be non-null.
  Corrector(std::shared_ptr<const hangul::CompiledLayout> layout,
            std::shared_ptr<const Vocabulary> vocabulary,
            const hangul::Options& options = hangul::Options());
  ~Corrector();

  // Pass one active eojeol's physical typing events, in order, including the
  // events for any of its already-composed syllables. Replay starts empty.
  // Returns at most limit scored candidates. Suppresses results on frequent
  // original text, missing replay, or exhaustion of the 2 ms search budget.
  std::vector<Candidate> Suggest(std::span<const hangul::KeyStroke> keys,
                                 size_t limit = 3) const;

 private:
  struct Impl;
  std::unique_ptr<const Impl> impl_;
};

}  // namespace mozc::ko_typo

#endif  // MOZC_KO_TYPO_CORRECTOR_H_