#include "ko_spacing/spacing.h"

#include <algorithm>
#include <array>
#include <bitset>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string_view>
#include <vector>

#include "base/embedded_file.h"
#include "hangul/jamo.h"
#include "ko_spacing/model_checksum.h"

namespace mozc::ko_spacing {
namespace {

#include "ko_spacing/embedded_model.inc"

constexpr uint32_t kTableSize = 1 << 18;
constexpr uint32_t kCharBase = 11200;  // Larger than any Hangul syllable ID.
constexpr size_t kTableOffset = 10;    // Bias and four little-endian int16s.
static_assert(kSpacingModel.size == kTableOffset + kTableSize);
constexpr int kImpossible = -1'000'000'000;
constexpr size_t kPreviewRightSyllables = 5;
constexpr size_t kFeatureRightSyllables = 3;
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

enum class Gap { kFree, kSpace, kJoin };

struct Syllable {
  uint32_t id;
  size_t byte_offset;
  Gap gap_before;
};

Scores ScoreSuffix(Scores emission, Scores suffix,
                   const Transitions& transitions) {
  const int join = emission[0] + suffix[0];
  const int space = emission[1] + suffix[1];
  return {std::max(join + transitions[0][0], space + transitions[0][1]),
          std::max(join + transitions[1][0], space + transitions[1][1])};
}

void DecodeRun(std::span<const Syllable> run, SpacingMode mode,
               std::vector<Boundary>& result) {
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
  const size_t gap_count = run.size() - 1;
  for (size_t i = 0; i < gap_count; ++i) {
    const Gap gap = run[i + 1].gap_before;
    emission[i] = {gap == Gap::kSpace ? kImpossible : 0,
                   gap == Gap::kJoin
                       ? kImpossible
                       : SpaceScore(model, chars.data() + i + 4, bias)};
  }

  if (mode == SpacingMode::kPreview) {
    int previous = 0;
    for (size_t i = 0; i + kPreviewRightSyllables < run.size(); ++i) {
      // End the path where the last emission still sees only the fixed
      // lookahead. Reuse the decisions to the left when advancing one gap.
      const size_t horizon =
          i + kPreviewRightSyllables - kFeatureRightSyllables;
      Scores suffix{0, 0};
      for (size_t j = horizon; j > i; --j) {
        suffix = ScoreSuffix(emission[j], suffix, transitions);
      }
      const Scores prefix = i == 0 ? Scores{0, 0} : transitions[previous];
      const int margin = (prefix[1] + emission[i][1] + suffix[1]) -
                         (prefix[0] + emission[i][0] + suffix[0]);
      previous = margin > 0;
      if (previous && run[i + 1].gap_before == Gap::kFree) {
        result.push_back({run[i + 1].byte_offset, margin});
      }
    }
    return;
  }

  // Viterbi over gap labels 0 (join) and 1 (space). Ties favor joins.
  std::array<Scores, kMaxSyllables - 1> forward;
  std::array<std::array<bool, 2>, kMaxSyllables - 1> parent;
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
    if (label == 1 && run[i + 1].gap_before == Gap::kFree) {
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

bool IsHangul(char32_t c) {
  return c >= hangul::kSBase && c < hangul::kSBase + hangul::kSCount;
}

bool IsAsciiLetter(char32_t c) {
  return (U'a' <= c && c <= U'z') || (U'A' <= c && c <= U'Z');
}

bool IsDigit(char32_t c) {
  return (U'0' <= c && c <= U'9') || (U'０' <= c && c <= U'９');
}

bool IsWhitespace(char32_t c) {
  return c == U' ' || (U'\t' <= c && c <= U'\r') || c == 0x85 || c == 0xa0 ||
         c == 0x1680 || (0x2000 <= c && c <= 0x200a) || c == 0x2028 ||
         c == 0x2029 || c == 0x202f || c == 0x205f || c == 0x3000;
}

bool IsDotNeighbor(char32_t c) {
  return IsHangul(c) || IsAsciiLetter(c) || IsDigit(c) || c == U'-' ||
         c == U'_';
}

bool NeedsProtection(std::u32string_view token) {
  for (size_t i = 0; i < token.size(); ++i) {
    const char32_t c = token[i];
    if (c == U'@' || c == U'/' || c == U'\\' || IsDigit(c)) {
      return true;
    }
    // Hostnames, filenames, URI schemes and drive-relative paths.
    if ((c == U'.' || c == U'。' || c == U'．' || c == U'｡') && i > 0 &&
        i + 1 < token.size() && IsDotNeighbor(token[i - 1]) &&
        IsDotNeighbor(token[i + 1])) {
      return true;
    }
    if (c == U':' && i > 0 && IsAsciiLetter(token[i - 1])) {
      return true;
    }
  }
  return false;
}

bool IsBareNumber(std::u32string_view token) {
  bool has_digit = false;
  for (char32_t c : token) {
    if (IsDigit(c)) {
      has_digit = true;
    } else if (c != U'.' && c != U',' && c != U'+' && c != U'-' && c != U'−') {
      return false;
    }
  }
  return has_digit;
}

std::bitset<kMaxInputBytes> MarkProtectedTokens(std::u32string_view text) {
  std::bitset<kMaxInputBytes> protected_chars;
  auto mark = [&](size_t begin, size_t end) {
    for (size_t i = begin; i < end; ++i) {
      protected_chars.set(i);
    }
  };
  bool previous_was_number = false;
  for (size_t begin = 0; begin < text.size();) {
    if (IsWhitespace(text[begin])) {
      ++begin;
      continue;
    }
    size_t end = begin + 1;
    while (end < text.size() && !IsWhitespace(text[end])) {
      ++end;
    }
    const std::u32string_view token = text.substr(begin, end - begin);
    if (NeedsProtection(token) || previous_was_number) {
      mark(begin, end);
    }
    previous_was_number = IsBareNumber(token);
    begin = end;
  }
  // Recognize quoted paths with embedded spaces. Keep inline code and
  // unterminated quoted paths protected while the user types.
  for (size_t i = 0; i < text.size(); ++i) {
    const char32_t quote = text[i];
    if (quote != U'`' && quote != U'"' &&
        (quote != U'\'' || (i > 0 && !IsWhitespace(text[i - 1])))) {
      continue;
    }
    const size_t close = std::min(text.find(quote, i + 1), text.size());
    const size_t end = close < text.size() ? close + 1 : close;
    if (quote == U'`' || NeedsProtection(text.substr(i + 1, close - i - 1))) {
      mark(i, end);
    }
    i = end - 1;
  }
  return protected_chars;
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

}  // namespace

std::optional<std::vector<Boundary>> SuggestBoundaries(
    std::string_view text, const SpacingOptions& options) {
  if (text.size() > kMaxInputBytes || !ValidOptions(text, options)) {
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
  const auto protected_chars = MarkProtectedTokens(*decoded);
  size_t offset = 0;
  size_t count = 0;
  size_t run_size = 0;
  size_t next_span = 0;
  size_t next_join = 0;
  bool space_before = false;
  bool previous_hangul = false;
  std::array<Syllable, kMaxSyllables> run;
  std::vector<Boundary> result;
  for (size_t i = 0; i < decoded->size(); ++i) {
    const char32_t c = (*decoded)[i];
    const bool is_hangul = IsHangul(c);
    if (is_hangul && ++count > kMaxSyllables) {
      return std::nullopt;
    }
    const bool fixed_join = next_join < options.fixed_joins.size() &&
                            options.fixed_joins[next_join] == offset;
    if (fixed_join) {
      if (!previous_hangul || !is_hangul) {
        return std::nullopt;
      }
      ++next_join;
    }
    if (next_span < options.protected_spans.size() &&
        options.protected_spans[next_span].end == offset) {
      ++next_span;
    }
    const bool caller_protected =
        next_span < options.protected_spans.size() &&
        options.protected_spans[next_span].begin <= offset;
    if (protected_chars.test(i) || caller_protected) {
      DecodeRun(std::span(run).first(run_size), options.mode, result);
      run_size = 0;
      space_before = false;
    } else if (is_hangul) {
      Gap gap = Gap::kFree;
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
      DecodeRun(std::span(run).first(run_size), options.mode, result);
      run_size = 0;
      space_before = false;
    }
    previous_hangul = is_hangul;
    offset += Utf8Length(c);
  }
  DecodeRun(std::span(run).first(run_size), options.mode, result);
  return result;
}

}  // namespace mozc::ko_spacing
