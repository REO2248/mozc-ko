// Copyright 2026, mozc-ko contributors.
// SPDX-License-Identifier: BSD-3-Clause

#ifndef MOZC_KO_TYPO_REPLAY_H_
#define MOZC_KO_TYPO_REPLAY_H_

#include <cstddef>
#include <optional>
#include <span>
#include <string>
#include <string_view>

#include "absl/functional/function_ref.h"
#include "hangul/engine.h"
#include "hangul/keycode.h"
#include "hangul/layout.h"

namespace mozc::ko_typo::internal {

inline constexpr size_t kMaxReplayBytes = 96;

bool IsModernWord(std::string_view text);
bool IsCorrectableOriginal(std::string_view text);
bool HasBoundedTextOutputs(const hangul::CompiledLayout& layout);

inline bool AlwaysContinue() { return true; }

// Updates the composition state and appends committed text. With modern_only,
// committed fragments must contain only precomposed modern Hangul syllables.
bool AppendKey(hangul::Engine& engine, hangul::KeyStroke key, bool modern_only,
               std::string& text);

// Replays the remaining strokes through the supplied composition state and
// appends the final flush to the text already committed by the prefix.
std::optional<std::string> ReplaySuffix(hangul::Engine& engine,
                                        std::span<const hangul::KeyStroke> keys,
                                        bool modern_only, std::string text,
                                        absl::FunctionRef<bool()> keep_going);

// Replays writing keys from an empty engine.
std::optional<std::string> Replay(
    hangul::Engine& engine, std::span<const hangul::KeyStroke> keys,
    absl::FunctionRef<bool()> keep_going = AlwaysContinue);

}  // namespace mozc::ko_typo::internal

#endif  // MOZC_KO_TYPO_REPLAY_H_
