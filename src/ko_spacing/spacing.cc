#include "ko_spacing/spacing.h"

#include <algorithm>
#include <array>
#include <bitset>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "base/embedded_file.h"
#include "hangul/jamo.h"
#include "ko_spacing/mixed_spacing.h"
#include "ko_spacing/model_checksum.h"

namespace mozc::ko_spacing {
namespace {

#include "ko_spacing/embedded_dictionary.inc"
#include "ko_spacing/embedded_model.inc"

constexpr uint32_t kTableSize = 1 << 18;
constexpr uint32_t kCharBase = 11200;  // Larger than any Hangul syllable ID.
constexpr size_t kTableOffset = 10;    // Bias and four little-endian int16s.
constexpr size_t kModelBaseSize = kTableOffset + kTableSize;
constexpr size_t kCalibrationBins = 128;
constexpr size_t kCalibrationBinWidth = 4;
constexpr size_t kCalibrationTrailerSize = 4 + 1 + 2 + kCalibrationBins;
static_assert(kSpacingModel.size == kModelBaseSize + kCalibrationTrailerSize);
constexpr int kImpossible = -1'000'000'000;
using Scores = std::array<int, 2>;
using Transitions = std::array<Scores, 2>;

int SignedByte(std::string_view model, size_t index) {
  const uint8_t value = static_cast<uint8_t>(model[index]);
  return value < 128 ? value : value - 256;
}

int ReadInt16(std::string_view model, size_t index) {
  return static_cast<uint8_t>(model[index]) +
         256 * SignedByte(model, index + 1);
}

int CalibratedError(std::string_view model, int margin) {
  const size_t trailer = kModelBaseSize;
  if (model.substr(trailer, 4) != "KSC1" ||
      static_cast<uint8_t>(model[trailer + 4]) != kCalibrationBins ||
      ReadInt16(model, trailer + 5) != kCalibrationBinWidth) {
    return 255;
  }
  const size_t bin = std::min<size_t>(
      std::abs(margin) / kCalibrationBinWidth, kCalibrationBins - 1);
  return static_cast<uint8_t>(model[trailer + 7 + bin]);
}

uint32_t FeatureId(uint32_t slot, uint32_t value) {
  uint32_t key = slot * 0x9e3779b9u + value;
  key = (key ^ (key >> 16)) * 0x85ebca6bu;
  return (key ^ (key >> 13)) & (kTableSize - 1);
}


constexpr size_t kDictionaryEntrySize = 10;
constexpr int kDictNoun = 1;
constexpr int kDictStem = 2;
constexpr int kDictParticle = 4;
constexpr int kDictEnding = 8;
constexpr int kDictDependent = 16;
constexpr int kDictCounter = 32;
constexpr int kDictAffix = 64;


struct DictionaryTable {
  static constexpr size_t kSlots = 1 << 17;
  std::vector<uint64_t> keys = std::vector<uint64_t>(kSlots);
  std::vector<uint8_t> masks = std::vector<uint8_t>(kSlots);
  std::vector<uint8_t> lengths = std::vector<uint8_t>(kSlots);

  explicit DictionaryTable(std::string_view dictionary) {
    if (dictionary.size() < 8 || dictionary.substr(0, 4) != "KSD1") return;
    const uint32_t count = static_cast<uint8_t>(dictionary[4]) |
                           static_cast<uint8_t>(dictionary[5]) << 8 |
                           static_cast<uint8_t>(dictionary[6]) << 16 |
                           static_cast<uint8_t>(dictionary[7]) << 24;
    if (dictionary.size() != 8 + count * kDictionaryEntrySize) return;
    for (uint32_t entry = 0; entry < count; ++entry) {
      const size_t offset = 8 + entry * kDictionaryEntrySize;
      uint64_t key = 0;
      for (int i = 0; i < 8; ++i) {
        key |= static_cast<uint64_t>(static_cast<uint8_t>(dictionary[offset + i]))
               << (8 * i);
      }
      size_t slot = key & (kSlots - 1);
      while (lengths[slot] != 0) slot = (slot + 1) & (kSlots - 1);
      keys[slot] = key;
      masks[slot] = static_cast<uint8_t>(dictionary[offset + 8]);
      lengths[slot] = static_cast<uint8_t>(dictionary[offset + 9]);
    }
  }

  std::pair<int, int> Find(uint64_t key) const {
    size_t slot = key & (kSlots - 1);
    while (lengths[slot] != 0) {
      if (keys[slot] == key) return {masks[slot], lengths[slot]};
      slot = (slot + 1) & (kSlots - 1);
    }
    return {0, 0};
  }
};

const DictionaryTable& GetDictionaryTable(std::string_view dictionary) {
  static const DictionaryTable table(dictionary);
  return table;
}


int LexicalClass(int mask) {
  if (mask & (kDictParticle | kDictEnding)) return 1;
  if (mask & kDictDependent) return 2;
  if (mask & kDictCounter) return 3;
  if (mask & kDictAffix) return 4;
  if (mask & kDictStem) return 5;
  if (mask & kDictNoun) return 6;
  return 0;
}

int FunctionClass(int mask) {
  return ((mask & kDictParticle) != 0) * 2 + ((mask & kDictEnding) != 0);
}

int SpaceScore(std::string_view model, const uint32_t* right_char, int bias,
               std::pair<int, int> left_match, std::pair<int, int> right_match) {
  // Zero is the padding character. Hangul IDs start at one.
  const uint32_t a = right_char[-3], b = right_char[-2], c = right_char[-1];
  const uint32_t d = right_char[0], e = right_char[1], f = right_char[2];
  const uint32_t left = b * kCharBase + c;
  const uint32_t right = d * kCharBase + e;
  const uint32_t final = (c - 1) % hangul::kTCount;
  const uint32_t onset = (d - 1) / hangul::kNCount;
  // Keep this feature order in sync with train.py.
  const std::array features{
      b,
      c,
      d,
      e,
      left,
      c * kCharBase + d,
      right,
      (a * kCharBase + b) * kCharBase + c,
      left * kCharBase + d,
      (c * kCharBase + d) * kCharBase + e,
      right * kCharBase + f,
      left * kCharBase * kCharBase + right,
      final,
      onset,
      final * hangul::kLCount + onset,
      final * kCharBase + d,
      c * hangul::kLCount + onset,
  };
  int score = bias;
  for (uint32_t i = 0; i < features.size(); ++i) {
    score += SignedByte(model, kTableOffset + FeatureId(i + 1, features[i]));
  }
  const std::array dictionary_features{
      static_cast<uint32_t>(LexicalClass(left_match.first) * 16 + left_match.second),
      static_cast<uint32_t>(LexicalClass(right_match.first) * 16 + right_match.second),
      static_cast<uint32_t>(FunctionClass(left_match.first)),
      static_cast<uint32_t>(FunctionClass(right_match.first)),
  };
  for (uint32_t i = 0; i < dictionary_features.size(); ++i) {
    score += SignedByte(model, kTableOffset + FeatureId(i + 18, dictionary_features[i]));
  }
  return score;
}

using internal::ApplyMixedRules;
using internal::Gap;
using internal::IsHangul;
using internal::IsWhitespace;
using internal::MarkProtectedTokens;

struct Syllable {
  uint32_t id;
  size_t byte_offset;
  Gap gap_before;
};

std::pair<int, int> LookupDictionary(std::string_view dictionary,
                                     std::span<const Syllable> run,
                                     size_t offset, bool left_side) {
  const size_t available = left_side ? offset : run.size() - offset;
  for (size_t length = std::min<size_t>(8, available); length > 0; --length) {
    const size_t begin = left_side ? offset - length : offset;
    uint64_t key = 0xcbf29ce484222325ULL;
    for (size_t i = begin; i < begin + length; ++i) {
      const uint32_t c = 0xac00 + run[i].id - 1;
      for (const uint8_t byte : {
               static_cast<uint8_t>(0xe0 | (c >> 12)),
               static_cast<uint8_t>(0x80 | ((c >> 6) & 0x3f)),
               static_cast<uint8_t>(0x80 | (c & 0x3f)),
           }) {
        key = (key ^ byte) * 0x100000001b3ULL;
      }
    }
    const auto [mask, entry_length] = GetDictionaryTable(dictionary).Find(key);
    if (entry_length == length) return {mask, static_cast<int>(length)};
  }
  return {0, 0};
}


struct RankedSpacing {
  int score = 0;
  std::vector<size_t> offsets;
};

void RankRun(std::span<const Syllable> run, std::span<const Scores> emission,
             const Transitions& transitions,
             std::vector<RankedSpacing>& ranked) {
  constexpr size_t kPaths = 3;  // Allow one path identical to the input.
  struct Path {
    int score;
    std::bitset<kMaxCompositionSyllables> spaces;
  };
  const auto keep_best = [](auto& paths) {
    std::stable_sort(
        paths.begin(), paths.end(),
        [](const auto& a, const auto& b) { return a.score > b.score; });
    if (paths.size() > kPaths) paths.resize(kPaths);
  };
  std::array<std::vector<Path>, 2> previous;
  previous[0].push_back({0, {}});
  for (size_t i = 0; i < emission.size(); ++i) {
    std::array<std::vector<Path>, 2> next;
    for (int label : {0, 1}) {
      if (emission[i][label] == kImpossible) continue;
      for (int before : {0, 1}) {
        for (auto path : previous[before]) {
          path.score += emission[i][label];
          if (i > 0) path.score += transitions[before][label];
          path.spaces.set(i, label == 1);
          next[label].push_back(path);
        }
      }
      keep_best(next[label]);
    }
    previous = std::move(next);
  }
  auto& paths = previous[0];
  paths.insert(paths.end(), previous[1].begin(), previous[1].end());
  keep_best(paths);
  std::vector<RankedSpacing> combined;
  for (const auto& prefix : ranked) {
    for (const auto& path : paths) {
      auto candidate = prefix;
      candidate.score += path.score;
      for (size_t i = 0; i < emission.size(); ++i) {
        const auto& next = run[i + 1];
        if (path.spaces.test(i) && next.gap_before != Gap::kSpace) {
          candidate.offsets.push_back(next.byte_offset);
        }
      }
      combined.push_back(std::move(candidate));
    }
  }
  keep_best(combined);
  ranked = std::move(combined);
}

Scores ScoreSuffix(Scores emission, Scores suffix,
                   const Transitions& transitions) {
  const int join = emission[0] + suffix[0];
  const int space = emission[1] + suffix[1];
  return {std::max(join + transitions[0][0], space + transitions[0][1]),
          std::max(join + transitions[1][0], space + transitions[1][1])};
}

void DecodeRun(std::span<const Syllable> run, SpacingMode mode,
               std::vector<Boundary>& result,
               std::vector<RankedSpacing>* ranked,
               std::vector<PreviewDecision>* preview_analysis) {
  if (run.size() < 2) {
    return;
  }
  const std::string_view model = LoadEmbeddedFile(kSpacingModel);
  const std::string_view dictionary = LoadEmbeddedFile(kSpacingDictionary);
  const int bias = ReadInt16(model, 0);
  const Transitions transitions{{
      {ReadInt16(model, 2), ReadInt16(model, 4)},
      {ReadInt16(model, 6), ReadInt16(model, 8)},
  }};
  std::array<uint32_t, kMaxCompositionSyllables + 6> chars{};
  for (size_t i = 0; i < run.size(); ++i) {
    chars[i + 3] = run[i].id;
  }
  std::array<Scores, kMaxCompositionSyllables - 1> emission;
  const size_t gap_count = run.size() - 1;
  for (size_t i = 0; i < gap_count; ++i) {
    const Gap gap = run[i + 1].gap_before;
    const auto left_match = LookupDictionary(dictionary, run, i + 1, true);
    const auto right_match = LookupDictionary(dictionary, run, i + 1, false);
    emission[i] = {
        (gap == Gap::kSpace || gap == Gap::kInsert) ? kImpossible : 0,
        gap == Gap::kJoin
            ? kImpossible
            : SpaceScore(model, chars.data() + i + 4, bias, left_match,
                         right_match)};
  }

  if (ranked) {
    RankRun(run, std::span(emission).first(gap_count), transitions, *ranked);
    return;
  }

  if (mode == SpacingMode::kPreview) {
    std::array<Scores, kMaxCompositionSyllables - 1> forward;
    std::array<Scores, kMaxCompositionSyllables - 1> backward{};
    forward[0] = emission[0];
    for (size_t i = 1; i < gap_count; ++i) {
      for (int label = 0; label < 2; ++label) {
        forward[i][label] =
            emission[i][label] == kImpossible
                ? kImpossible
                : std::max(forward[i - 1][0] + transitions[0][label],
                           forward[i - 1][1] + transitions[1][label]) +
                      emission[i][label];
      }
    }
    for (size_t i = gap_count - 1; i-- > 0;) {
      for (int label = 0; label < 2; ++label) {
        backward[i][label] = std::max(
            transitions[label][0] + emission[i + 1][0] + backward[i + 1][0],
            transitions[label][1] + emission[i + 1][1] + backward[i + 1][1]);
      }
    }
    for (size_t i = 0; i < gap_count; ++i) {
      const Gap gap = run[i + 1].gap_before;
      const int margin =
          (forward[i][1] + backward[i][1]) - (forward[i][0] + backward[i][0]);
      bool space = margin > 0;
      bool decided = true;
      int calibrated_error = 0;
      if (gap == Gap::kFree) {
        const size_t right = run.size() - i - 2;
        calibrated_error = CalibratedError(model, margin);
        decided = right >= kPreviewMaxRightSyllables ||
                  calibrated_error <= kPreviewMaxErrorScaled;
      } else {
        space = gap == Gap::kSpace || gap == Gap::kInsert;
      }
      if (preview_analysis) {
        preview_analysis->push_back({run[i + 1].byte_offset, space, decided,
                                     std::abs(margin), calibrated_error});
      }
      if (gap == Gap::kInsert) {
        result.push_back({run[i + 1].byte_offset, 0});
      } else if (decided && space && gap == Gap::kFree) {
        result.push_back({run[i + 1].byte_offset, margin});
      }
    }
    return;
  }

  // Viterbi over gap labels 0 (join) and 1 (space). Ties favor joins.
  std::array<Scores, kMaxCompositionSyllables - 1> forward;
  std::array<std::array<bool, 2>, kMaxCompositionSyllables - 1> parent;
  forward[0] = emission[0];
  for (size_t i = 1; i < gap_count; ++i) {
    for (int label = 0; label < 2; ++label) {
      const int join = forward[i - 1][0] + transitions[0][label];
      const int space = forward[i - 1][1] + transitions[1][label];
      parent[i][label] = space > join;
      // Keep impossible scores at a fixed sentinel across adjacent constraints.
      forward[i][label] = emission[i][label] == kImpossible
                              ? kImpossible
                              : std::max(join, space) + emission[i][label];
    }
  }

  const size_t first_result = result.size();
  const Scores last = forward[gap_count - 1];
  int label = last[1] > last[0];
  // During traceback, also score the best suffix conditioned on each label.
  Scores suffix{0, 0};
  for (size_t i = gap_count; i-- > 0;) {
    if (run[i + 1].gap_before == Gap::kInsert) {
      result.push_back({run[i + 1].byte_offset, 0});
    } else if (label == 1 && run[i + 1].gap_before == Gap::kFree) {
      const int margin =
          (forward[i][1] + suffix[1]) - (forward[i][0] + suffix[0]);
      result.push_back({run[i + 1].byte_offset, margin});
    }
    if (i > 0) {
      label = parent[i][label];
      suffix = ScoreSuffix(emission[i], suffix, transitions);
    }
  }
  std::reverse(result.begin() + first_result, result.end());
}

size_t Utf8Length(char32_t c) {
  if (c < 0x80) return 1;
  if (c < 0x800) return 2;
  if (c < 0x10000) return 3;
  return 4;
}

bool IsByteBoundary(std::string_view text, size_t offset) {
  return offset == text.size() ||
         (offset < text.size() && (text[offset] & 0xc0) != 0x80);
}

bool ValidOptions(std::string_view text, const SpacingOptions& options) {
  size_t previous_end = 0;
  for (const ProtectedSpan span : options.protected_spans) {
    if (span.begin < previous_end || span.begin >= span.end ||
        !IsByteBoundary(text, span.begin) || !IsByteBoundary(text, span.end)) {
      return false;
    }
    previous_end = span.end;
  }
  size_t previous_join = 0;
  for (const size_t join : options.fixed_joins) {
    if (join <= previous_join || join >= text.size() ||
        !IsByteBoundary(text, join)) {
      return false;
    }
    previous_join = join;
  }
  return true;
}

std::optional<std::vector<Boundary>> ScoreBoundaries(
    std::string_view text, const SpacingOptions& options,
    std::vector<RankedSpacing>* ranked,
    std::vector<PreviewDecision>* preview_analysis = nullptr) {
  if (text.size() > kMaxInputBytes ||
      options.max_syllables > kMaxCompositionSyllables ||
      !ValidOptions(text, options)) {
    return std::nullopt;
  }
  const auto decoded = hangul::DecodeUtf8(text);
  if (!decoded) {
    return std::nullopt;
  }
  static const bool model_valid =
      internal::HasExpectedModelChecksum(LoadEmbeddedFile(kSpacingModel));
  if (!model_valid) {
    return std::nullopt;
  }
  auto protected_chars = MarkProtectedTokens(*decoded);
  size_t protected_offset = 0;
  size_t next_span = 0;
  for (size_t i = 0;
       i < decoded->size() && next_span < options.protected_spans.size(); ++i) {
    if (options.protected_spans[next_span].end == protected_offset) {
      if (++next_span == options.protected_spans.size()) {
        break;
      }
    }
    if (options.protected_spans[next_span].begin <= protected_offset) {
      protected_chars.set(i);
    }
    protected_offset += Utf8Length((*decoded)[i]);
  }
  std::array<Gap, kMaxInputBytes> rules{};
  ApplyMixedRules(*decoded, protected_chars, options.mode, rules);
  size_t offset = 0;
  size_t count = 0;
  size_t run_size = 0;
  size_t next_join = 0;
  bool space_before = false;
  bool previous_hangul = false;
  std::array<Syllable, kMaxCompositionSyllables> run;
  std::vector<Boundary> result;
  for (size_t i = 0; i < decoded->size(); ++i) {
    const char32_t c = (*decoded)[i];
    const bool is_hangul = IsHangul(c);
    if (is_hangul && ++count > options.max_syllables) {
      return std::nullopt;
    }
    const bool fixed_join = next_join < options.fixed_joins.size() &&
                            options.fixed_joins[next_join] == offset;
    if (fixed_join) {
      if ((!previous_hangul && !is_hangul) || IsWhitespace(c) ||
          IsWhitespace((*decoded)[i - 1])) {
        return std::nullopt;
      }
      ++next_join;
    }
    const bool is_protected = protected_chars.test(i);
    const bool inner_gap = i > 0 && previous_hangul && is_hangul &&
                           !is_protected && !protected_chars.test(i - 1);
    if (is_protected) {
      DecodeRun(std::span(run).first(run_size), options.mode, result, ranked,
            preview_analysis);
      run_size = 0;
      space_before = false;
    } else if (is_hangul) {
      Gap gap = rules[i];
      if (space_before) {
        gap = Gap::kSpace;
      } else if (fixed_join) {
        gap = Gap::kJoin;
      }
      run[run_size++] = {c - hangul::kSBase + 1, offset, gap};
      space_before = false;
    } else if (c == U' ') {
      space_before = true;
    } else {
      DecodeRun(std::span(run).first(run_size), options.mode, result, ranked,
            preview_analysis);
      run_size = 0;
      space_before = false;
    }
    if (rules[i] == Gap::kInsert && !fixed_join && !inner_gap &&
        options.mode == SpacingMode::kComplete) {
      result.push_back({offset, 0});
    }
    previous_hangul = is_hangul;
    offset += Utf8Length(c);
  }
  DecodeRun(std::span(run).first(run_size), options.mode, result, ranked,
            preview_analysis);
  return result;
}

}  // namespace

std::optional<std::vector<Boundary>> SuggestBoundaries(
    std::string_view text, const SpacingOptions& options) {
  return ScoreBoundaries(text, options, nullptr);
}

std::optional<std::vector<PreviewDecision>> AnalyzePreview(
    std::string_view text, SpacingOptions options) {
  options.mode = SpacingMode::kPreview;
  std::vector<PreviewDecision> analysis;
  const auto boundaries = ScoreBoundaries(text, options, nullptr, &analysis);
  if (!boundaries) return std::nullopt;
  return analysis;
}

std::vector<std::string> Respace(std::string_view text) {
  if (text.size() > kMaxInputBytes) return {};
  const auto decoded = hangul::DecodeUtf8(text);
  if (!decoded) return {};
  constexpr std::u32string_view kPunctuation = U".,!?…。，！？";
  std::string reading;
  size_t offset = 0;
  for (size_t i = 0; i < decoded->size(); ++i) {
    const char32_t c = (*decoded)[i];
    if (!IsHangul(c) && c != U' ' && c != U'\t' && c != U'\r' && c != U'\n' &&
        kPunctuation.find(c) == std::u32string_view::npos) {
      return {};
    }
    const bool editable_space = c == U' ' && i > 0 && i + 1 < decoded->size() &&
                                IsHangul((*decoded)[i - 1]) &&
                                IsHangul((*decoded)[i + 1]);
    const size_t length = Utf8Length(c);
    if (!editable_space) reading.append(text.substr(offset, length));
    offset += length;
  }

  std::vector<RankedSpacing> ranked(1);
  if (!ScoreBoundaries(reading, {.max_syllables = kMaxCompositionSyllables},
                       &ranked)) {
    return {};
  }
  std::vector<std::string> result;
  for (const auto& path : ranked) {
    std::string candidate;
    size_t start = 0;
    for (const size_t gap : path.offsets) {
      candidate.append(reading, start, gap - start);
      candidate.push_back(' ');
      start = gap;
    }
    candidate.append(reading, start);
    if (candidate != text) result.push_back(std::move(candidate));
    if (result.size() == 2) break;
  }
  return result;
}

}  // namespace mozc::ko_spacing
