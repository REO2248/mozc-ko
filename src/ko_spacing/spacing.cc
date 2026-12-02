#include "ko_spacing/spacing.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string_view>
#include <vector>

#include "base/embedded_file.h"
#include "hangul/jamo.h"

namespace mozc::ko_spacing {
namespace {

#include "ko_spacing/embedded_model.inc"

constexpr uint32_t kTableSize = 1 << 18;
constexpr uint32_t kCharBase = 11200;  // Larger than any Hangul syllable ID.
constexpr size_t kTableOffset = 10;    // Bias and four little-endian int16s.
static_assert(kSpacingModel.size == kTableOffset + kTableSize);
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

uint32_t FeatureId(uint32_t slot, uint32_t value) {
  uint32_t key = slot * 0x9e3779b9u + value;
  key = (key ^ (key >> 16)) * 0x85ebca6bu;
  return (key ^ (key >> 13)) & (kTableSize - 1);
}

int SpaceScore(std::string_view model, const uint32_t* right_char, int bias) {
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
  return score;
}

struct Syllable {
  uint32_t id;
  size_t byte_offset;
  bool space_before;
};

void DecodeRun(std::span<const Syllable> run, std::vector<Boundary>& result) {
  if (run.size() < 2) {
    return;
  }
  const std::string_view model = LoadEmbeddedFile(kSpacingModel);
  const int bias = ReadInt16(model, 0);
  const Transitions transitions{{
      {ReadInt16(model, 2), ReadInt16(model, 4)},
      {ReadInt16(model, 6), ReadInt16(model, 8)},
  }};
  std::array<uint32_t, kMaxSyllables + 6> chars{};
  for (size_t i = 0; i < run.size(); ++i) {
    chars[i + 3] = run[i].id;
  }
  std::array<Scores, kMaxSyllables - 1> emission;
  std::array<Scores, kMaxSyllables - 1> forward;
  std::array<std::array<bool, 2>, kMaxSyllables - 1> parent;
  const size_t gap_count = run.size() - 1;
  for (size_t i = 0; i < gap_count; ++i) {
    emission[i] = {run[i + 1].space_before ? kImpossible : 0,
                   SpaceScore(model, chars.data() + i + 4, bias)};
  }

  // Viterbi over gap labels 0 (join) and 1 (space). Ties favor joins.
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
    if (label == 1 && !run[i + 1].space_before) {
      const int margin =
          (forward[i][1] + suffix[1]) - (forward[i][0] + suffix[0]);
      result.push_back({run[i + 1].byte_offset, margin});
    }
    if (i > 0) {
      label = parent[i][label];
      const int join = emission[i][0] + suffix[0];
      const int space = emission[i][1] + suffix[1];
      suffix = {std::max(join + transitions[0][0], space + transitions[0][1]),
                std::max(join + transitions[1][0], space + transitions[1][1])};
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

}  // namespace

std::optional<std::vector<Boundary>> SuggestBoundaries(std::string_view text) {
  if (text.size() > kMaxInputBytes) {
    return std::nullopt;
  }
  const auto decoded = hangul::DecodeUtf8(text);
  if (!decoded) {
    return std::nullopt;
  }
  size_t offset = 0;
  size_t count = 0;
  size_t run_size = 0;
  bool space_before = false;
  std::array<Syllable, kMaxSyllables> run;
  std::vector<Boundary> result;
  for (char32_t c : *decoded) {
    if (c >= hangul::kSBase && c < hangul::kSBase + hangul::kSCount) {
      if (++count > kMaxSyllables) {
        return std::nullopt;
      }
      run[run_size++] = {c - hangul::kSBase + 1, offset, space_before};
      space_before = false;
    } else if (c == U' ') {
      space_before = true;
    } else {
      DecodeRun(std::span(run).first(run_size), result);
      run_size = 0;
      space_before = false;
    }
    offset += Utf8Length(c);
  }
  DecodeRun(std::span(run).first(run_size), result);
  return result;
}

}  // namespace mozc::ko_spacing
