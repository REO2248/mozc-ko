// Copyright 2026, mozc-ko contributors.
// SPDX-License-Identifier: BSD-3-Clause

#include "session/korean_hanja_rank.h"

#include <algorithm>
#include <cstddef>
#include <iterator>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

#include "base/embedded_file.h"
#include "base/strings/unicode.h"
#include "session/korean_suggestions.h"

namespace mozc {
namespace {

#include "session/korean_hanja_examples.inc"

struct Cue {
  std::string_view spelling;
  std::string_view word;
};

std::unordered_map<std::string_view, std::vector<Cue>> LoadCues() {
  std::unordered_map<std::string_view, std::vector<Cue>> model;
  auto examples = LoadEmbeddedFile(kHanjaExamples);
  while (!examples.empty()) {
    const size_t newline = examples.find('\n');
    auto line = examples.substr(0, newline);
    examples.remove_prefix(newline == examples.npos ? examples.size()
                                                    : newline + 1);
    if (line.empty() || line.starts_with('#')) continue;
    const size_t first = line.find('\t');
    const size_t second = line.find('\t', first + 1);
    if (first == line.npos || second == line.npos) continue;
    const auto reading = line.substr(0, first);
    const auto spelling = line.substr(first + 1, second - first - 1);
    line.remove_prefix(second + 1);
    for (size_t open = line.find('['); open != line.npos;
         open = line.find('[')) {
      const size_t close = line.find(']', open + 1);
      if (close == line.npos) break;
      model[reading].push_back(
          {spelling, line.substr(open + 1, close - open - 1)});
      line.remove_prefix(close + 1);
    }
  }
  return model;
}

const auto& HanjaContextModel() {
  static const auto model = LoadCues();
  return model;
}

bool IsContextSeparator(char32_t c) {
  return c == U' ' || c == U'\t' || c == U'\r' || c == U'\n' || c == U'\u3000';
}

bool EndsContextWord(char32_t c) {
  return IsContextSeparator(c) || c == U'.' || c == U',' || c == U'!' ||
         c == U'?' || c == U'。' || c == U'！' || c == U'？';
}

std::string NearestWord(std::string_view text, bool left) {
  auto units = strings::Utf8ToUtf32(text);
  if (left) std::ranges::reverse(units);
  // The target must touch a separator. Stop at punctuation and other scripts
  // so a cue on the other side of a sentence boundary cannot rank the target.
  if (units.empty() || !IsContextSeparator(units.front())) return {};
  const auto begin = std::ranges::find_if_not(units, [](char32_t c) {
    return c == U' ' || c == U'\t' || c == U'\u3000';
  });
  const auto end = std::find_if(
      begin, units.end(), [](char32_t c) { return c < 0xac00 || c > 0xd7a3; });
  if (begin == end || (end != units.end() && !EndsContextWord(*end))) return {};
  std::u32string word(begin, end);
  if (left) std::ranges::reverse(word);
  return strings::Utf32ToUtf8(word);
}

bool MatchesCue(std::string_view word, std::string_view cue) {
  if (!word.starts_with(cue)) return false;
  const auto suffix = word.substr(cue.size());
  constexpr std::string_view kParticles[] = {
      "",   "은",   "는",   "이",   "가",   "을",   "를",
      "에", "에서", "에게", "의",   "도",   "만",   "과",
      "와", "으로", "로",   "보다", "부터", "까지", "마다"};
  return std::ranges::find(kParticles, suffix) != std::end(kParticles);
}

}  // namespace

std::vector<std::string> HanjaContextWords(std::string_view left,
                                           std::string_view right) {
  std::vector<std::string> words;
  for (const auto& word :
       {NearestWord(left, true), NearestWord(right, false)}) {
    if (!word.empty()) words.push_back(word);
  }
  return words;
}

void PrepareHanjaContextModel() { HanjaContextModel(); }

bool RankHanjaByContext(std::string_view reading,
                        const std::vector<std::string>& words,
                        std::vector<KoreanSuggestion>& rows) {
  if (words.empty() || rows.empty()) return false;
  const auto& model = HanjaContextModel();
  const auto found = model.find(reading);
  if (found == model.end()) return false;
  const auto start =
      std::ranges::find(rows, false, &KoreanSuggestion::from_user_dictionary);
  auto best = rows.end();
  int best_score = 0;
  bool tied = false;
  for (auto row = start; row != rows.end(); ++row) {
    const int score = std::ranges::count_if(words, [&](const auto& word) {
      return std::ranges::any_of(found->second, [&](const Cue& cue) {
        return cue.spelling == row->text && MatchesCue(word, cue.word);
      });
    });
    if (score > best_score) {
      best = row;
      best_score = score;
      tied = false;
    } else if (score == best_score) {
      tied = true;
    }
  }
  if (best_score > 0 && !tied) std::rotate(start, best, best + 1);
  return best_score > 0;
}

}  // namespace mozc
