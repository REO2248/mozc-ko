// SPDX-License-Identifier: BSD-3-Clause
#include "ko_rewriter/mode_repair.h"

#include <map>
#include <memory>
#include <string>
#include <string_view>

#include "base/strings/unicode.h"
#include "hangul/engine.h"
#include "hangul/jamo.h"
#include "hangul/keycode.h"
#include "hangul/layout.h"

namespace mozc::ko_rewriter {
namespace {

constexpr std::string_view kLetterKeys =
    "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ";

const std::shared_ptr<const hangul::CompiledLayout>& Dubeolsik() {
  static const auto layout = [] {
    auto result = hangul::LoadBuiltinLayout("dubeolsik");
    return result.value_or(nullptr);
  }();
  return layout;
}

const std::map<char32_t, std::string>& ReverseKeymap() {
  static const auto keys = [] {
    std::map<char32_t, std::string> reverse;
    const auto& layout = *Dubeolsik();
    // Prefer the unshifted key when both produce the same jamo.
    for (const char key : kLetterKeys) {
      const auto stroke = *hangul::FromUsChar(key);
      const auto mapping = layout.keys.find(
          hangul::PackKey(hangul::CodeIndex(stroke.code), stroke.modifiers));
      if (mapping == layout.keys.end()) {
        continue;
      }
      for (const auto& output : mapping->second) {
        if (const auto jamo = hangul::ToCompat(
                output.jamo.either ? output.jamo.initial : output.jamo.jamo)) {
          reverse.try_emplace(jamo, 1, key);
        }
      }
    }
    // Default two-set compounds are pairs of individually mapped jamo.
    const auto single_keys = reverse;
    for (const auto& [pair, rules] : layout.combine) {
      const auto left = single_keys.find(hangul::ToCompat(pair.first));
      const auto right = single_keys.find(hangul::ToCompat(pair.second));
      if (left == single_keys.end() || right == single_keys.end()) {
        continue;
      }
      for (const auto& rule : rules) {
        if (const auto jamo = hangul::ToCompat(rule.result);
            jamo && hangul::RuleActive(rule, layout.options)) {
          reverse.try_emplace(jamo, left->second + right->second);
        }
      }
    }
    return reverse;
  }();
  return keys;
}

bool AppendKeys(char32_t cp, std::string& out) {
  const auto& keys = ReverseKeymap();
  const char32_t compat = hangul::ToCompat(cp);
  const auto it = keys.find(compat ? compat : cp);
  if (it == keys.end()) {
    return false;
  }
  out += it->second;
  return true;
}

}  // namespace

void PrepareModeRepair() { Dubeolsik(); }

std::string QwertyToHangul(std::string_view keys) {
  if (keys.size() > kMaxRepairInputBytes || keys.empty() || !Dubeolsik()) {
    return std::string(keys);
  }
  hangul::Engine engine(Dubeolsik());
  std::string out;
  out.reserve(keys.size());
  for (const char key : keys) {
    if (kLetterKeys.find(key) != kLetterKeys.npos) {
      const auto result = engine.ProcessKey(*hangul::FromUsChar(key));
      out += result.commit;
      if (!result.consumed) {
        out += key;
      }
    } else {
      out += engine.Flush().commit;
      out += key;
    }
  }
  out += engine.Flush().commit;
  return out;
}

std::string HangulToQwerty(std::string_view text) {
  if (text.size() > kMaxRepairInputBytes || text.empty() || !Dubeolsik()) {
    return std::string(text);
  }
  std::string out;
  out.reserve(text.size());
  for (const UnicodeChar ch : Utf8AsUnicodeChar(text)) {
    if (const auto syllable = hangul::DecomposeSyllable(ch.char32())) {
      AppendKeys(syllable->l, out);
      AppendKeys(syllable->v, out);
      if (syllable->t) {
        AppendKeys(syllable->t, out);
      }
    } else if (!AppendKeys(ch.char32(), out)) {
      out += ch.utf8();
    }
  }
  return out;
}

}  // namespace mozc::ko_rewriter
