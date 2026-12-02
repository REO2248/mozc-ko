#ifndef MOZC_KO_SPACING_MIXED_SPACING_H_
#define MOZC_KO_SPACING_MIXED_SPACING_H_

#include <bitset>
#include <cstdint>
#include <span>
#include <string_view>

#include "ko_spacing/spacing.h"

namespace mozc::ko_spacing::internal {

// A caller's fixed space or a rule-based insertion both force the space
// state, but only the latter contributes a new suggestion.
enum class Gap : uint8_t { kFree, kSpace, kJoin, kInsert };

bool IsHangul(char32_t c);
bool IsWhitespace(char32_t c);

// Masks and gaps use code point indexes. Gap i lies before text[i].
std::bitset<kMaxInputBytes> MarkProtectedTokens(std::u32string_view text);
void ApplyMixedRules(std::u32string_view text,
                     const std::bitset<kMaxInputBytes>& protected_chars,
                     SpacingMode mode, std::span<Gap> gaps);

}  // namespace mozc::ko_spacing::internal

#endif  // MOZC_KO_SPACING_MIXED_SPACING_H_
