// Copyright 2026, mozc-ko contributors.
// SPDX-License-Identifier: BSD-3-Clause

#ifndef MOZC_SESSION_KOREAN_SUGGESTIONS_H_
#define MOZC_SESSION_KOREAN_SUGGESTIONS_H_

#include <chrono>
#include <cstdint>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "hangul/keycode.h"
#include "hangul/layout.h"
#include "ko_typo/keyboard_geometry.h"

namespace mozc {

class KoreanUserDictionary;

struct KoreanCompositionState {
  std::string_view committed;
  char32_t initial = 0;
  char32_t medial = 0;
  char32_t final = 0;
};

struct KoreanSuggestion {
  std::string text;
  std::string annotation;
  bool completion = false;
  bool from_user_dictionary = false;
};

struct KoreanSuggestionOptions {
  bool completion = true;
  bool next_word = true;
  bool typo = false;
  bool number = true;
  bool date = true;
  bool emoji = true;
  bool repair = true;
  bool spacing = true;
  bool learning = false;
  ko_typo::KeyboardGeometry keyboard = ko_typo::KeyboardGeometry::kAnsi;
  // An explicitly configured term protects the joins between its characters.
  std::vector<std::string> joined_terms;
  std::chrono::microseconds budget{1500};
  std::chrono::steady_clock::time_point (*now)() =
      std::chrono::steady_clock::now;
  std::shared_ptr<KoreanUserDictionary> user_dictionary;
};

class KoreanSuggestionModel {
 public:
  enum class Query { kWord, kAfterSpace, kNumberOrDate, kRepair };
  struct Learning {
    std::string previous;
    std::string word;
    bool accepted_completion = false;
    std::optional<uint64_t> history_generation;
  };

  KoreanSuggestionModel(std::shared_ptr<const hangul::CompiledLayout> layout,
                        KoreanSuggestionOptions options);
  ~KoreanSuggestionModel();

  const KoreanSuggestionOptions& options() const { return options_; }
  std::vector<KoreanSuggestion> Suggest(
      Query query, std::string_view text,
      std::span<const hangul::KeyStroke> strokes = {},
      const KoreanCompositionState* composition = nullptr) const;
  void Learn(const Learning& learning) const;
  // Hashed no-space boundary preferences share the prediction history's
  // learning switch, decay and clear operation. They never contain text.
  void LearnBoundary(uint64_t key, bool space) const;
  std::optional<bool> BoundaryPreference(uint64_t key) const;
  static bool ClearHistory();
  static uint64_t HistoryGeneration();
  static bool WaitForHistorySaveForTest();

 private:
  struct Impl;
  const KoreanSuggestionOptions options_;
  std::unique_ptr<const Impl> impl_;
};

}  // namespace mozc

#endif  // MOZC_SESSION_KOREAN_SUGGESTIONS_H_
