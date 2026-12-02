// Copyright 2026, mozc-ko contributors.
// SPDX-License-Identifier: BSD-3-Clause

#include "ko_typo/replay.h"

#include <algorithm>
#include <cstddef>
#include <optional>
#include <span>
#include <string>
#include <string_view>

#include "absl/functional/function_ref.h"
#include "hangul/engine.h"
#include "hangul/jamo.h"
#include "hangul/keycode.h"
#include "hangul/layout.h"

namespace mozc::ko_typo::internal {
namespace {

constexpr char32_t kUnknownWritingKey = 0xfffd;

bool Append(std::string_view fragment, bool modern_only, std::string& text) {
  if (fragment.size() > kMaxReplayBytes - text.size()) return false;
  if (!fragment.empty() && modern_only && !IsModernWord(fragment)) return false;
  text += fragment;
  return true;
}

}  // namespace

bool IsModernWord(std::string_view text) {
  if (text.empty() || text.size() % 3 != 0) return false;
  for (size_t i = 0; i < text.size(); i += 3) {
    const auto a = static_cast<unsigned char>(text[i]);
    const auto b = static_cast<unsigned char>(text[i + 1]);
    const auto c = static_cast<unsigned char>(text[i + 2]);
    if (a < 0xea || a > 0xed || (b & 0xc0) != 0x80 || (c & 0xc0) != 0x80) {
      return false;
    }
    const char32_t cp = ((a & 15) << 12) | ((b & 63) << 6) | (c & 63);
    if (cp < hangul::kSBase || cp >= hangul::kSBase + hangul::kSCount) {
      return false;
    }
  }
  return true;
}

bool IsCorrectableOriginal(std::string_view text) {
  const auto codepoints = hangul::DecodeUtf8(text);
  return codepoints && std::ranges::all_of(*codepoints, [](char32_t cp) {
           return (cp >= hangul::kSBase &&
                   cp < hangul::kSBase + hangul::kSCount) ||
                  hangul::RoleOf(cp) != hangul::Role::kNone ||
                  cp == hangul::kLFiller || cp == hangul::kVFiller ||
                  (cp >= 0x3131 && cp <= 0x318e) || cp == kUnknownWritingKey ||
                  (cp >= 0x21 && cp <= 0x7e && !(cp >= U'0' && cp <= U'9') &&
                   !(cp >= U'A' && cp <= U'Z') && !(cp >= U'a' && cp <= U'z'));
         });
}

bool HasBoundedTextOutputs(const hangul::CompiledLayout& layout) {
  for (const auto& [key, outputs] : layout.keys) {
    for (const auto& output : outputs) {
      if (output.is_text && output.text.size() > kMaxReplayBytes) return false;
    }
  }
  return true;
}

bool AppendKey(hangul::Engine& engine, hangul::KeyStroke key, bool modern_only,
               std::string& text) {
  const hangul::Result result = engine.ProcessKey(key);
  if (!Append(result.commit, modern_only, text)) return false;
  if (result.consumed) return true;
  if (modern_only) return false;
  // Keep unmapped writing keys opaque when they have no US character value.
  // The caller classifies writing keys before replay.
  const auto passthrough = hangul::UsChar(key);
  const size_t bytes = passthrough ? 1 : 3;
  if (bytes > kMaxReplayBytes - text.size()) return false;
  hangul::AppendUtf8(passthrough.value_or(kUnknownWritingKey), &text);
  return true;
}

std::optional<std::string> ReplaySuffix(hangul::Engine& engine,
                                        std::span<const hangul::KeyStroke> keys,
                                        bool modern_only, std::string text,
                                        absl::FunctionRef<bool()> keep_going) {
  if (text.size() > kMaxReplayBytes) return std::nullopt;
  for (const auto& key : keys) {
    if (!keep_going() || !AppendKey(engine, key, modern_only, text)) {
      return std::nullopt;
    }
  }
  if (!keep_going() || !Append(engine.Flush().commit, modern_only, text)) {
    return std::nullopt;
  }
  return text;
}

std::optional<std::string> Replay(hangul::Engine& engine,
                                  std::span<const hangul::KeyStroke> keys,
                                  absl::FunctionRef<bool()> keep_going) {
  engine.Reset();
  return ReplaySuffix(engine, keys, /*modern_only=*/false, {}, keep_going);
}

}  // namespace mozc::ko_typo::internal
