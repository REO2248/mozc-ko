// SPDX-License-Identifier: BSD-3-Clause
#include "ko_rewriter/nfc.h"

#include <algorithm>
#include <iterator>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "hangul/jamo.h"

namespace mozc::ko_rewriter::internal {
namespace {

struct CombiningClass {
  char32_t cp;
  int value;
};

struct Decomposition {
  char32_t cp;
  char32_t first;
  char32_t second;
};

struct Composition {
  char32_t first;
  char32_t second;
  char32_t result;
};

#include "ko_rewriter/data/nfc_tables.inc"

struct Character {
  char32_t cp;
  int ccc;
};

void AppendOrdered(char32_t cp, std::vector<Character>& out) {
  const auto* entry =
      std::ranges::lower_bound(kCombiningClasses, cp, {}, &CombiningClass::cp);
  const int ccc = entry != std::end(kCombiningClasses) && entry->cp == cp
                      ? entry->value
                      : 0;
  auto pos = out.end();
  while (ccc != 0 && pos != out.begin() && (pos - 1)->ccc > ccc) {
    --pos;
  }
  out.insert(pos, {cp, ccc});
}

void Decompose(char32_t cp, std::vector<Character>& out) {
  if (const auto syllable = hangul::DecomposeSyllable(cp)) {
    out.push_back({syllable->l, 0});
    out.push_back({syllable->v, 0});
    if (syllable->t) {
      out.push_back({syllable->t, 0});
    }
    return;
  }
  const auto* entry =
      std::ranges::lower_bound(kDecompositions, cp, {}, &Decomposition::cp);
  if (entry == std::end(kDecompositions) || entry->cp != cp) {
    AppendOrdered(cp, out);
    return;
  }
  Decompose(entry->first, out);
  if (entry->second) {
    Decompose(entry->second, out);
  }
}

char32_t Compose(char32_t first, char32_t second) {
  if (hangul::IsModernL(first) && hangul::IsModernV(second)) {
    return *hangul::ComposeSyllable(first, second, 0);
  }
  if (hangul::IsModernT(second)) {
    const auto syllable = hangul::DecomposeSyllable(first);
    if (syllable && !syllable->t) {
      return *hangul::ComposeSyllable(syllable->l, syllable->v, second);
    }
  }
  const std::pair key(first, second);
  const auto projection = [](const Composition& entry) {
    return std::pair(entry.first, entry.second);
  };
  const auto* entry =
      std::ranges::lower_bound(kCompositions, key, {}, projection);
  return entry != std::end(kCompositions) && projection(*entry) == key
             ? entry->result
             : 0;
}

}  // namespace

std::optional<std::string> NormalizeNfc(std::string_view input) {
  const auto chars = hangul::DecodeUtf8(input);
  if (!chars) {
    return std::nullopt;
  }
  std::vector<Character> decomposed;
  decomposed.reserve(chars->size());
  for (const char32_t cp : *chars) {
    Decompose(cp, decomposed);
  }

  std::u32string composed;
  composed.reserve(chars->size());
  size_t starter = std::u32string::npos;
  int last_ccc = 0;
  for (const auto& [cp, ccc] : decomposed) {
    // An intervening character with the same or higher combining class
    // blocks composition. Class zero starts a new segment if it cannot join.
    if (starter != std::u32string::npos && (last_ccc == 0 || last_ccc < ccc)) {
      if (const char32_t joined = Compose(composed[starter], cp)) {
        composed[starter] = joined;
        continue;
      }
    }
    if (ccc == 0) {
      starter = composed.size();
    }
    composed.push_back(cp);
    last_ccc = ccc;
  }
  return hangul::ToUtf8(composed);
}

}  // namespace mozc::ko_rewriter::internal
