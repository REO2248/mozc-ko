// Copyright 2026, mozc-ko contributors.
// SPDX-License-Identifier: BSD-3-Clause

#ifndef MOZC_SESSION_KOREAN_HANJA_RANK_H_
#define MOZC_SESSION_KOREAN_HANJA_RANK_H_

#include <cstddef>
#include <string>
#include <string_view>
#include <vector>

#include "session/korean_suggestions.h"

namespace mozc {
namespace ko_morph {
class Segmenter;
}

struct HanjaContextWord {
  std::string text;
  size_t distance;
};

void PrepareHanjaContextModel();
const ko_morph::Segmenter* GetHanjaSegmenter();

// Complete Hangul words, up to three per side, stopping at punctuation.
std::vector<HanjaContextWord> HanjaContextWords(std::string_view left,
                                                std::string_view right);

// Surface coverage for the evaluation. The original ranker used only the
// original cue list and adjacent eojeol.
bool HasHanjaSurfaceCue(std::string_view reading,
                        const std::vector<HanjaContextWord>& words,
                        bool legacy_only);

// Adjacent surface ranking from master, used as an evaluation baseline.
void RankHanjaByLegacyContext(std::string_view reading,
                              const std::vector<HanjaContextWord>& words,
                              std::vector<KoreanSuggestion>& rows);

// Promote one system spelling behind user dictionary rows. Keep incoming order
// on unresolved evidence. An explicit history preference beats frequency.
void RankHanjaByContext(std::string_view reading,
                        const std::vector<HanjaContextWord>& words,
                        bool has_history_preference,
                        std::vector<KoreanSuggestion>& rows);

// Frequency-only ablation, also the fallback when no contextual cue fires.
void RankHanjaByFrequency(std::string_view reading,
                          std::vector<KoreanSuggestion>& rows);

}  // namespace mozc

#endif  // MOZC_SESSION_KOREAN_HANJA_RANK_H_
