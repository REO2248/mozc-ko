// Copyright 2026, mozc-ko contributors.
// SPDX-License-Identifier: BSD-3-Clause

#ifndef MOZC_SESSION_KOREAN_SUGGESTIONS_H_
#define MOZC_SESSION_KOREAN_SUGGESTIONS_H_

#include <chrono>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "hangul/keycode.h"
#include "hangul/layout.h"

namespace mozc {

struct KoreanSuggestion {
  std::string text;
  std::string annotation;
  bool completion = false;
};

struct KoreanSuggestionOptions {
  bool completion = true;
  bool next_word = true;
  bool typo = true;
  bool number = true;
  bool date = true;
  bool emoji = true;
  bool repair = true;
  bool spacing = true;
  bool learning = false;
  // An explicitly configured term protects the joins between its characters.
  std::vector<std::string> joined_terms;
  std::chrono::microseconds budget{1500};
};

class KoreanSuggestionModel {
 public:
  enum class Query { kWord, kAfterSpace, kNumberOrDate, kRepair };
  struct Learning {
    std::string previous;
    std::string word;
    bool accepted_completion = false;
  };

  KoreanSuggestionModel(std::shared_ptr<const hangul::CompiledLayout> layout,
                        KoreanSuggestionOptions options);
  ~KoreanSuggestionModel();

  const KoreanSuggestionOptions& options() const { return options_; }
  std::vector<KoreanSuggestion> Suggest(
      Query query, std::string_view text,
      std::span<const hangul::KeyStroke> strokes = {}) const;
  void Learn(const Learning& learning) const;
  static bool ClearHistory();

 private:
  struct Impl;
  const KoreanSuggestionOptions options_;
  std::unique_ptr<const Impl> impl_;
};

}  // namespace mozc

#endif  // MOZC_SESSION_KOREAN_SUGGESTIONS_H_
