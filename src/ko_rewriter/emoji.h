// SPDX-License-Identifier: BSD-3-Clause
#ifndef MOZC_KO_REWRITER_EMOJI_H_
#define MOZC_KO_REWRITER_EMOJI_H_

#include <cstddef>
#include <string_view>
#include <vector>

namespace mozc::ko_rewriter {

struct EmojiCandidate {
  std::string_view value;
  std::string_view name;
};

enum class EmojiMatch { kExact, kIncludePrefix };

// Searches NFC-normalized Korean CLDR short names and keywords. Exact matches
// rank ahead of prefix matches. Returns at most min(limit, 64) distinct
// results. Views refer to static data. Empty or oversized (>128 bytes) queries
// return none.
std::vector<EmojiCandidate> LookupEmoji(std::string_view keyword,
                                        EmojiMatch match = EmojiMatch::kExact,
                                        size_t limit = 32);

// Exact NFC keyword lookup in the built-in text emoticon list. Results have the
// same lifetime and limits as LookupEmoji.
std::vector<EmojiCandidate> LookupEmoticons(std::string_view keyword,
                                            size_t limit = 32);

}  // namespace mozc::ko_rewriter

#endif  // MOZC_KO_REWRITER_EMOJI_H_
