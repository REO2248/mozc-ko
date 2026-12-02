#ifndef MOZC_KO_SPACING_SPACING_H_
#define MOZC_KO_SPACING_SPACING_H_

#include <cstddef>
#include <optional>
#include <string_view>
#include <vector>

namespace mozc::ko_spacing {

inline constexpr size_t kMaxSyllables = 64;
inline constexpr size_t kMaxInputBytes = 1024;

struct Boundary {
  size_t byte_offset;  // Insert one ASCII space before this UTF-8 byte.
  // Best path score with a space here minus best score with a join here.
  // Nonnegative quantized model units. Larger values indicate more confidence.
  // A zero represents a tie. The score is uncalibrated.
  int confidence;

  bool operator==(const Boundary&) const = default;
};

// Proposes insertions in ascending byte order for modern precomposed Hangul.
// ASCII spaces are fixed boundaries. Other characters, including jamo and
// other whitespace, separate independent runs and receive no suggestions.
// Returns nullopt for malformed UTF-8 or input exceeding either limit.
std::optional<std::vector<Boundary>> SuggestBoundaries(std::string_view text);

}  // namespace mozc::ko_spacing

#endif  // MOZC_KO_SPACING_SPACING_H_
