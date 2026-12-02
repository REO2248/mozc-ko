// Copyright 2026, mozc-ko contributors.
// SPDX-License-Identifier: BSD-3-Clause

#include "ko_typo/replay.h"

#include <cstddef>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>

#include "hangul/engine.h"
#include "hangul/jamo.h"
#include "hangul/keycode.h"

namespace mozc::ko_typo::internal {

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

bool AppendKey(hangul::Engine& engine, hangul::KeyStroke key, bool modern_only,
               std::string& text) {
  const hangul::Result result = engine.ProcessKey(key);
  if (!result.commit.empty()) {
    if (modern_only && !IsModernWord(result.commit)) return false;
    text += result.commit;
  }
  if (!result.consumed) {
    if (modern_only) return false;
    // The standalone replay uses the engine's QWERTY passthrough convention.
    const auto passthrough = hangul::UsChar(key);
    if (!passthrough) return false;
    hangul::AppendUtf8(*passthrough, &text);
  }
  return true;
}

std::optional<std::string> ReplaySuffix(hangul::Engine& engine,
                                        std::span<const hangul::KeyStroke> keys,
                                        bool modern_only, std::string text) {
  text.reserve(text.size() + keys.size() * 2);
  for (const auto& key : keys) {
    if (!AppendKey(engine, key, modern_only, text)) return std::nullopt;
  }
  const std::string final = engine.Flush().commit;
  if (!final.empty() && modern_only && !IsModernWord(final)) {
    return std::nullopt;
  }
  text += final;
  return text;
}

std::optional<std::string> Replay(hangul::Engine& engine,
                                  std::span<const hangul::KeyStroke> keys) {
  engine.Reset();
  return ReplaySuffix(engine, keys, /*modern_only=*/false, {});
}

}  // namespace mozc::ko_typo::internal
