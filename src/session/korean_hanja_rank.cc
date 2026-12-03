// Copyright 2026, mozc-ko contributors.
// SPDX-License-Identifier: BSD-3-Clause

#include "session/korean_hanja_rank.h"

#include <algorithm>
#include <charconv>
#include <cstddef>
#include <cstdint>
#include <iterator>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

#include "base/embedded_file.h"
#include "base/strings/unicode.h"
#include "ko_morph/segmenter.h"
#include "session/korean_suggestions.h"

namespace mozc {
namespace {

#include "session/korean_hanja_examples.inc"
#include "session/korean_hanja_cc0_frequency.inc"
#include "session/korean_hanja_expansion.inc"
#include "session/korean_hanja_frequency.inc"
#include "session/korean_hanja_topics.inc"

constexpr size_t kContextDepth = 3;
constexpr size_t kMaxContextBytes = 120;  // The Windows TSF window is 40 units.
constexpr std::string_view kParticles[] = {
    "",   "은",   "는",   "이",   "가",   "을",   "를",
    "에", "에서", "에게", "의",   "도",   "만",   "과",
    "와", "으로", "로",   "보다", "부터", "까지", "마다"};

struct Cue {
  std::string_view spelling;
  std::string_view word;
  bool legacy;
  uint64_t topics;
  std::vector<ko_morph::Morpheme> lemmas;
};

struct Frequency {
  std::string_view spelling;
  int count;
};

template <typename Callback>
void ForEachRow(std::string_view data, Callback callback) {
  while (!data.empty()) {
    const size_t newline = data.find('\n');
    auto line = data.substr(0, newline);
    data.remove_prefix(newline == data.npos ? data.size() : newline + 1);
    if (line.ends_with('\r')) line.remove_suffix(1);
    if (line.empty() || line.starts_with('#')) continue;
    const size_t first = line.find('\t');
    if (first == line.npos) continue;
    const size_t second = line.find('\t', first + 1);
    if (second == line.npos) continue;
    callback(line.substr(0, first), line.substr(first + 1, second - first - 1),
             line.substr(second + 1));
  }
}

struct Model {
  std::unordered_map<std::string_view, std::vector<Cue>> cues;
  std::unordered_map<std::string_view, std::vector<Frequency>> frequencies;
  std::unordered_map<std::string_view, uint64_t> topics;

  uint64_t Topics(std::string_view word) const {
    const auto found = topics.find(word);
    return found == topics.end() ? 0 : found->second;
  }
};

bool IsContent(ko_morph::Pos pos) {
  using ko_morph::Pos;
  switch (pos) {
    case Pos::NNG:
    case Pos::NNP:
    case Pos::VV:
    case Pos::VA:
    case Pos::XR:
      return true;
    default:
      return false;
  }
}

std::vector<ko_morph::Morpheme> AnalyzeContextWord(
    const ko_morph::Segmenter& segmenter, std::string_view word) {
  auto morphemes = segmenter.Analyze(word).morphemes;
  // An unknown prefix can be cheaper than a noun plus a verbal suffix.
  // Recover a dictionary-backed analysis if the best path has no content.
  if (!morphemes.empty() && morphemes.front().pos == ko_morph::Pos::UNK &&
      std::ranges::none_of(
          morphemes, [](const auto& morph) { return IsContent(morph.pos); })) {
    return segmenter.AnalyzeKnownWord(word).morphemes;
  }
  return morphemes;
}

Model LoadModel() {
  Model model;
  auto topics = LoadEmbeddedFile(kHanjaTopics);
  for (uint64_t bit = 1; bit != 0 && !topics.empty();) {
    const size_t newline = topics.find('\n');
    auto line = topics.substr(0, newline);
    topics.remove_prefix(newline == topics.npos ? topics.size() : newline + 1);
    if (line.ends_with('\r')) line.remove_suffix(1);
    if (line.empty() || line.starts_with('#')) continue;
    for (size_t space = line.find(' '); space != line.npos;
         space = line.find(' ')) {
      model.topics[line.substr(0, space)] |= bit;
      line.remove_prefix(space + 1);
    }
    model.topics[line] |= bit;
    bit <<= 1;
  }
  const auto* segmenter = GetHanjaSegmenter();
  const auto load_examples = [&](std::string_view data, bool legacy) {
    ForEachRow(data, [&](auto reading, auto spelling, auto sentence) {
      for (size_t open = sentence.find('['); open != sentence.npos;
           open = sentence.find('[')) {
        const size_t close = sentence.find(']', open + 1);
        if (close == sentence.npos) break;
        const auto word = sentence.substr(open + 1, close - open - 1);
        auto lemmas = segmenter ? AnalyzeContextWord(*segmenter, word)
                                : std::vector<ko_morph::Morpheme>();
        std::erase_if(lemmas,
                      [](const auto& morph) { return !IsContent(morph.pos); });
        model.cues[reading].push_back(
            {spelling, word, legacy, model.Topics(word), std::move(lemmas)});
        sentence.remove_prefix(close + 1);
      }
    });
  };
  load_examples(LoadEmbeddedFile(kHanjaExamples), true);
  load_examples(LoadEmbeddedFile(kHanjaExpansion), false);
  ForEachRow(LoadEmbeddedFile(kHanjaFrequency),
             [&](auto reading, auto spelling, auto count_string) {
               int count = 0;
               auto end = count_string.data() + count_string.size();
               const auto result =
                   std::from_chars(count_string.data(), end, count);
               if (result.ptr == end && count > 0) {
                 model.frequencies[reading].push_back({spelling, count});
               }
             });
  // These topical documents are a small sample. Limit their contribution to
  // three observations per sense already represented in the national corpus.
  std::unordered_map<std::string_view, std::vector<Frequency>> cc0;
  ForEachRow(LoadEmbeddedFile(kHanjaCc0Frequency),
             [&](auto reading, auto spelling, auto) {
               auto& counts = cc0[reading];
               const auto found =
                   std::ranges::find(counts, spelling, &Frequency::spelling);
               if (found == counts.end()) {
                 counts.push_back({spelling, 1});
               } else {
                 ++found->count;
               }
             });
  for (const auto& [reading, senses] : cc0) {
    if (auto found = model.frequencies.find(reading);
        found != model.frequencies.end()) {
      for (auto& sense : found->second) {
        const auto extra =
            std::ranges::find(senses, sense.spelling, &Frequency::spelling);
        if (extra != senses.end()) sense.count += std::min(extra->count, 3);
      }
    }
  }
  return model;
}

const Model& GetModel() {
  static const Model model = LoadModel();
  return model;
}

bool IsHorizontalSpace(char32_t c) {
  return c == U' ' || c == U'\t' || c == U'\u3000';
}

bool IsHangul(char32_t c) { return c >= 0xac00 && c <= 0xd7a3; }

void AppendContextWords(std::string_view text, bool left,
                        std::vector<HanjaContextWord>& words) {
  if (text.size() > kMaxContextBytes) {
    text = left ? text.substr(text.size() - kMaxContextBytes)
                : text.substr(0, kMaxContextBytes);
    // Drop the clipped outer word before UTF-8 decoding.
    const size_t boundary = left ? text.find_first_of(" \t\r\n")
                                 : text.find_last_of(" \t\r\n");
    if (boundary == text.npos) return;
    text = left ? text.substr(boundary) : text.substr(0, boundary + 1);
  }
  auto units = strings::Utf8ToUtf32(text);
  if (left) std::ranges::reverse(units);
  auto cursor = units.begin();
  for (size_t distance = 1; distance <= kContextDepth; ++distance) {
    if (cursor == units.end() || !IsHorizontalSpace(*cursor)) return;
    const auto begin = std::find_if_not(cursor, units.end(), IsHorizontalSpace);
    cursor = std::find_if_not(begin, units.end(), IsHangul);
    if (begin == cursor) return;
    if (cursor != units.end() && !IsHorizontalSpace(*cursor) &&
        std::u32string_view(U"\r\n.,!?。！？").find(*cursor) ==
            std::u32string_view::npos) {
      return;
    }
    std::u32string word(begin, cursor);
    if (left) std::ranges::reverse(word);
    words.push_back({strings::Utf32ToUtf8(word), distance});
  }
}

bool MatchesSurface(std::string_view word, std::string_view cue) {
  if (!word.starts_with(cue)) return false;
  return std::ranges::find(kParticles, word.substr(cue.size())) !=
         std::end(kParticles);
}

struct TopicFeature {
  uint64_t mask = 0;
  std::string_view lemma;
};

TopicFeature FindTopic(const Model& model, std::string_view reading,
                       std::string_view surface,
                       const std::vector<ko_morph::Morpheme>& morphemes) {
  for (const auto& morph : morphemes) {
    if (!IsContent(morph.pos) || morph.lemma == reading) continue;
    if (const uint64_t mask = model.Topics(morph.lemma)) {
      return {mask, morph.lemma};
    }
  }
  // A topic noun can be absent from the morphology model.
  for (const auto suffix : kParticles) {
    if (!surface.ends_with(suffix)) continue;
    const auto lemma = surface.substr(0, surface.size() - suffix.size());
    if (lemma == reading) continue;
    if (const uint64_t mask = model.Topics(lemma)) {
      return {mask, lemma};
    }
  }
  return {};
}

int CueStrength(const HanjaContextWord& word,
                const std::vector<ko_morph::Morpheme>& morphemes,
                const Cue& cue) {
  if (MatchesSurface(word.text, cue.word)) return 8;
  for (const auto& morph : morphemes) {
    if (!IsContent(morph.pos)) continue;
    if (std::ranges::any_of(cue.lemmas, [&](const auto& lemma) {
          return lemma.pos == morph.pos && lemma.lemma == morph.lemma;
        })) {
      return 6;
    }
    // A predicate cue may be annotated in dictionary form (e.g. 오르다).
    if (morph.lemma == cue.word ||
        (cue.word.ends_with("다") &&
         morph.lemma == cue.word.substr(0, cue.word.size() - 3) &&
         (morph.pos == ko_morph::Pos::VV || morph.pos == ko_morph::Pos::VA))) {
      return 6;
    }
  }
  return 0;
}

auto FirstSystemRow(std::vector<KoreanSuggestion>& rows) {
  return std::ranges::find(rows, false, &KoreanSuggestion::from_user_dictionary);
}

}  // namespace

std::vector<HanjaContextWord> HanjaContextWords(std::string_view left,
                                                std::string_view right) {
  std::vector<HanjaContextWord> words;
  AppendContextWords(left, true, words);
  AppendContextWords(right, false, words);
  return words;
}

void PrepareHanjaContextModel() { GetModel(); }

bool HasHanjaSurfaceCue(std::string_view reading,
                        const std::vector<HanjaContextWord>& words,
                        bool legacy_only) {
  const auto found = GetModel().cues.find(reading);
  if (found == GetModel().cues.end()) return false;
  return std::ranges::any_of(words, [&](const auto& word) {
    return word.distance <= (legacy_only ? 1 : 2) &&
           std::ranges::any_of(found->second, [&](const Cue& cue) {
             return (!legacy_only || cue.legacy) &&
                    MatchesSurface(word.text, cue.word);
           });
  });
}

void RankHanjaByLegacyContext(std::string_view reading,
                              const std::vector<HanjaContextWord>& words,
                              std::vector<KoreanSuggestion>& rows) {
  const auto& cues = GetModel().cues;
  const auto found = cues.find(reading);
  if (found == cues.end()) return;
  const auto start = FirstSystemRow(rows);
  auto best = rows.end();
  int best_score = 0;
  bool tied = false;
  for (auto row = start; row != rows.end(); ++row) {
    const int score = std::ranges::count_if(words, [&](const auto& word) {
      return word.distance == 1 &&
             std::ranges::any_of(found->second, [&](const Cue& cue) {
               return cue.legacy && cue.spelling == row->text &&
                      MatchesSurface(word.text, cue.word);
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
}

void RankHanjaByFrequency(std::string_view reading,
                          std::vector<KoreanSuggestion>& rows) {
  const auto found = GetModel().frequencies.find(reading);
  if (found == GetModel().frequencies.end()) return;
  const auto start = FirstSystemRow(rows);
  auto best = rows.end();
  int best_count = 0;
  int second_count = 0;
  for (const auto& [spelling, count] : found->second) {
    const auto row = std::find_if(start, rows.end(), [&](const auto& candidate) {
      return candidate.text == spelling;
    });
    if (row == rows.end()) continue;
    if (count > best_count) {
      best = row;
      second_count = best_count;
      best_count = count;
    } else {
      second_count = std::max(second_count, count);
    }
  }
  // Missing entries are unknown. With one observed sense, require much more
  // support than with an observed runner-up and a clear frequency margin.
  const bool reliable = second_count == 0
                            ? best_count >= 50
                            : best_count >= 10 && best_count / 3 >= second_count;
  if (reliable) {
    std::rotate(start, best, best + 1);
  }
}

void RankHanjaByContext(std::string_view reading,
                        const std::vector<HanjaContextWord>& words,
                        bool has_history_preference,
                        std::vector<KoreanSuggestion>& rows) {
  if (words.empty() || rows.size() < 2) return;
  const auto& model = GetModel();
  const auto found = model.cues.find(reading);
  if (found != model.cues.end()) {
    const auto start = FirstSystemRow(rows);
    auto best = rows.end();
    auto best_topic = rows.end();
    int best_score = 0;
    int second_score = 0;
    int best_topic_score = 0;
    int second_topic_score = 0;
    std::vector<std::vector<ko_morph::Morpheme>> features(words.size());
    std::vector<TopicFeature> topics(words.size());
    if (const auto* segmenter = GetHanjaSegmenter()) {
      for (size_t i = 0; i < words.size(); ++i) {
        features[i] = AnalyzeContextWord(*segmenter, words[i].text);
        topics[i] = FindTopic(model, reading, words[i].text, features[i]);
      }
    }
    for (auto row = start; row != rows.end(); ++row) {
      int score = 0;
      uint64_t sense_topics = 0;
      for (const auto& cue : found->second) {
        if (cue.spelling == row->text) sense_topics |= cue.topics;
      }
      int topic_score = 0;
      size_t topic_words = 0;
      for (size_t i = 0; i < words.size(); ++i) {
        int strength = 0;
        for (const auto& cue : found->second) {
          if (cue.spelling == row->text) {
            strength =
                std::max(strength, CueStrength(words[i], features[i], cue));
          }
        }
        // Count a word once. Two farther surface cues on the same side
        // should not cancel one adjacent surface cue of equal strength.
        const int weight =
            static_cast<int>(kContextDepth + 1 - words[i].distance);
        score += strength * (words[i].distance == 1 ? 4 : weight);
        if ((sense_topics & topics[i].mask) != 0 &&
            std::none_of(topics.begin(), topics.begin() + i,
                         [&](const auto& topic) {
                           return topic.lemma == topics[i].lemma;
                         })) {
          topic_score += weight;
          ++topic_words;
        }
      }
      if (score > best_score) {
        best = row;
        second_score = best_score;
        best_score = score;
      } else {
        second_score = std::max(second_score, score);
      }
      if (topic_words < 2) continue;
      if (topic_score > best_topic_score) {
        best_topic = row;
        second_topic_score = best_topic_score;
        best_topic_score = topic_score;
      } else {
        second_topic_score = std::max(second_topic_score, topic_score);
      }
    }
    if (best_score > 0) {
      if (best_score >= 12 && best_score - second_score >= 6) {
        std::rotate(start, best, best + 1);
        return;
      }
      // A weak cue must not hide a reliable frequency prior.
      if (!has_history_preference) RankHanjaByFrequency(reading, rows);
      return;
    }
    if (best_topic_score >= 5 && best_topic_score - second_topic_score >= 2) {
      std::rotate(start, best_topic, best_topic + 1);
      return;
    }
  }
  if (!has_history_preference) RankHanjaByFrequency(reading, rows);
}

}  // namespace mozc
