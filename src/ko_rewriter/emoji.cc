// SPDX-License-Identifier: BSD-3-Clause
#include "ko_rewriter/emoji.h"

#include <algorithm>
#include <bitset>
#include <cstdint>
#include <iterator>
#include <string_view>
#include <vector>

#include "ko_rewriter/nfc.h"

namespace mozc::ko_rewriter {
namespace {

struct Keyword {
  std::string_view word;
  size_t offset;
  size_t count;
};

#include "ko_rewriter/emoji_index.inc"

constexpr size_t kMaxLimit = 64;
constexpr size_t kMaxQueryBytes = 128;

constexpr EmojiCandidate kEmoticons[] = {
    {"(^_^)", "미소"},   {"(^o^)", "웃음"}, {"(T_T)", "울음"},
    {"(>_<)", "괴로움"}, {"(o_o)", "놀람"}, {"(-_-)", "무표정"},
};

}  // namespace

std::vector<EmojiCandidate> LookupEmoji(std::string_view keyword,
                                        EmojiMatch match, size_t limit) {
  if (keyword.empty() || keyword.size() > kMaxQueryBytes || limit == 0) {
    return {};
  }
  const auto normalized = internal::NormalizeNfc(keyword);
  if (!normalized) {
    return {};
  }
  keyword = *normalized;
  limit = std::min(limit, kMaxLimit);
  std::vector<EmojiCandidate> out;
  std::bitset<std::size(kEmoji)> seen;
  const auto* it =
      std::ranges::lower_bound(kKeywords, keyword, {}, &Keyword::word);
  for (; it != std::end(kKeywords); ++it) {
    if (it->word != keyword && (match != EmojiMatch::kIncludePrefix ||
                                !it->word.starts_with(keyword))) {
      break;
    }
    for (size_t i = it->offset; i < it->offset + it->count; ++i) {
      const uint16_t id = kEmojiIds[i];
      if (!seen.test(id)) {
        seen.set(id);
        out.push_back(kEmoji[id]);
        if (out.size() == limit) {
          return out;
        }
      }
    }
  }
  return out;
}

std::vector<EmojiCandidate> LookupEmoticons(std::string_view keyword,
                                            size_t limit) {
  if (keyword.empty() || keyword.size() > kMaxQueryBytes || limit == 0) {
    return {};
  }
  const auto normalized = internal::NormalizeNfc(keyword);
  if (!normalized) {
    return {};
  }
  keyword = *normalized;
  limit = std::min(limit, kMaxLimit);
  std::vector<EmojiCandidate> out;
  for (const EmojiCandidate& candidate : kEmoticons) {
    if (keyword == candidate.name || keyword == "표정" ||
        keyword == "얼굴문자") {
      out.push_back(candidate);
      if (out.size() == limit) {
        break;
      }
    }
  }
  return out;
}

}  // namespace mozc::ko_rewriter
