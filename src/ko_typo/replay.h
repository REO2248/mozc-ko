// Copyright 2026, mozc-ko contributors.
// SPDX-License-Identifier: BSD-3-Clause

#ifndef MOZC_KO_TYPO_REPLAY_H_
#define MOZC_KO_TYPO_REPLAY_H_

#include <optional>
#include <span>
#include <string>
#include <string_view>

#include "hangul/engine.h"
#include "hangul/keycode.h"

namespace mozc::ko_typo::internal {

bool IsModernWord(std::string_view text);

// Updates the composition state and appends committed text. With modern_only,
// committed fragments must contain only precomposed modern Hangul syllables.
bool AppendKey(hangul::Engine& engine, hangul::KeyStroke key, bool modern_only,
               std::string& text);

// Replays the remaining strokes through the supplied composition state and
// appends the final flush to the text already committed by the prefix.
std::optional<std::string> ReplaySuffix(hangul::Engine& engine,
                                        std::span<const hangul::KeyStroke> keys,
                                        bool modern_only, std::string text);

// Replays from an empty engine.
std::optional<std::string> Replay(hangul::Engine& engine,
                                  std::span<const hangul::KeyStroke> keys);

}  // namespace mozc::ko_typo::internal

#endif  // MOZC_KO_TYPO_REPLAY_H_
