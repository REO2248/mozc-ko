#ifndef MOZC_KO_SPACING_SPACING_H_
#define MOZC_KO_SPACING_SPACING_H_

#include <cstddef>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace mozc::ko_spacing {

inline constexpr size_t kMaxSyllables = 64;
inline constexpr size_t kMaxCompositionSyllables = 128;
inline constexpr size_t kMaxInputBytes = 1024;
inline constexpr size_t kPreviewRightSyllables = 5;

struct Boundary {
  size_t byte_offset;  // Insert one ASCII space before this UTF-8 byte.
  // Best path score with a space here minus best score with a join here.
  // In preview mode the score uses the earlier preview decisions and
  // bounded right context.
  // Nonnegative quantized model units. Larger values indicate more confidence.
  // Rule-based insertions report zero, as do model ties.
  int confidence;

  bool operator==(const Boundary&) const = default;
};

struct ProtectedSpan {
  size_t begin;  // Inclusive UTF-8 byte offset.
  size_t end;    // Exclusive UTF-8 byte offset.
};

enum class SpacingMode {
  kComplete,
  kPreview,
};

struct SpacingOptions {
  // Nonempty spans, sorted and nonoverlapping, with code point boundaries.
  // Protected bytes are kept intact and separate the scoring runs. Use these
  // spans for fields or expressions whose syntax the caller already knows.
  std::span<const ProtectedSpan> protected_spans = {};
  // Strictly increasing byte offsets between adjacent non-whitespace code
  // points, at least one of which is a precomposed Hangul syllable.
  // The corresponding joins are forced during inference.
  std::span<const size_t> fixed_joins = {};
  // Preview uses bounded right context, holding back gaps with fewer than five
  // right syllables. Appending Hangul to an ordinary run leaves previously
  // scored gaps unchanged when their constraints and protection stay the same.
  SpacingMode mode = SpacingMode::kComplete;
  // Live no-space compositions can opt into a longer window, up to
  // kMaxCompositionSyllables. Other callers keep the default limit.
  size_t max_syllables = kMaxSyllables;
};

// Proposes insertions in ascending byte order for modern precomposed Hangul.
// ASCII spaces are fixed. URLs, emails, paths and Latin/digit token interiors
// are protected. Complete mode can propose mixed-script edges, and both modes
// apply spacing rules for numbers, units and counters within Hangul runs.
// Returns nullopt for malformed input or options, exceeded limits, or an
// invalid embedded model.
std::optional<std::vector<Boundary>> SuggestBoundaries(
    std::string_view text, const SpacingOptions& options = {});

// Scores a committed Hangul phrase again and returns up to two distinct
// replacements in model order. Only single ASCII spaces between Hangul
// syllables are editable. Other whitespace and sentence punctuation stay
// intact. An unsupported selection yields no candidates.
std::vector<std::string> Respace(std::string_view text);

}  // namespace mozc::ko_spacing

#endif  // MOZC_KO_SPACING_SPACING_H_
