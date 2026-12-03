// Copyright 2026, mozc-ko contributors.
// SPDX-License-Identifier: BSD-3-Clause

#ifndef MOZC_SESSION_KOREAN_HANJA_RANK_H_
#define MOZC_SESSION_KOREAN_HANJA_RANK_H_

#include <string>
#include <string_view>
#include <vector>

#include "session/korean_suggestions.h"

namespace mozc {

void PrepareHanjaContextModel();

// Nearest complete Hangul word on each side of an eojeol.
std::vector<std::string> HanjaContextWords(std::string_view left,
                                           std::string_view right);

// Promote a uniquely supported spelling. Ties and absent cues leave the
// incoming order (including any history preference) intact.
// Returns whether any candidate matched a cue.
bool RankHanjaByContext(std::string_view reading,
                        const std::vector<std::string>& words,
                        std::vector<KoreanSuggestion>& rows);

}  // namespace mozc

#endif  // MOZC_SESSION_KOREAN_HANJA_RANK_H_
