// Copyright 2026, mozc-ko contributors.
// All rights reserved.
//
// Redistribution and use in source and binary forms, with or without
// modification, are permitted provided that the following conditions are
// met:
//
//     * Redistributions of source code must retain the above copyright
// notice, this list of conditions and the following disclaimer.
//     * Redistributions in binary form must reproduce the above
// copyright notice, this list of conditions and the following disclaimer
// in the documentation and/or other materials provided with the
// distribution.
//     * Neither the name of the copyright holders nor the names of its
// contributors may be used to endorse or promote products derived from
// this software without specific prior written permission.
//
// THIS SOFTWARE IS PROVIDED BY THE COPYRIGHT HOLDERS AND CONTRIBUTORS
// "AS IS" AND ANY EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT
// LIMITED TO, THE IMPLIED WARRANTIES OF MERCHANTABILITY AND FITNESS FOR
// A PARTICULAR PURPOSE ARE DISCLAIMED. IN NO EVENT SHALL THE COPYRIGHT
// OWNER OR CONTRIBUTORS BE LIABLE FOR ANY DIRECT, INDIRECT, INCIDENTAL,
// SPECIAL, EXEMPLARY, OR CONSEQUENTIAL DAMAGES (INCLUDING, BUT NOT
// LIMITED TO, PROCUREMENT OF SUBSTITUTE GOODS OR SERVICES; LOSS OF USE,
// DATA, OR PROFITS; OR BUSINESS INTERRUPTION) HOWEVER CAUSED AND ON ANY
// THEORY OF LIABILITY, WHETHER IN CONTRACT, STRICT LIABILITY, OR TORT
// (INCLUDING NEGLIGENCE OR OTHERWISE) ARISING IN ANY WAY OUT OF THE USE
// OF THIS SOFTWARE, EVEN IF ADVISED OF THE POSSIBILITY OF SUCH DAMAGE.

// Loading and validating keymaps and automata (layout.proto in text format)
// into one CompiledLayout: the input method the engine runs.

#ifndef MOZC_HANGUL_LAYOUT_H_
#define MOZC_HANGUL_LAYOUT_H_

#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/container/flat_hash_map.h"
#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "hangul/condition.h"
#include "hangul/jamo.h"
#include "hangul/keycode.h"
#include "hangul/layout.pb.h"

namespace mozc::hangul {

// Leave room in a 16 KiB Fcitx5 response for the preceding preedit and
// metadata.
inline constexpr size_t kMaxLayoutTextBytes = 8 * 1024;

struct KeyOutput {
  Condition when;
  bool is_text = false;
  JamoSpec jamo;     // !is_text
  std::string text;  // is_text
  char32_t tone_mark = 0;  // Single U+302E/U+302F text output.
};

struct CombineRule {
  Condition when;
  char32_t result = 0;
  Combine::Group group = Combine::ALWAYS;
};

// Whether `rule`'s switch is on under `options`.
bool RuleActive(const CombineRule& rule, const Options& options);

struct SplitRule {
  char32_t keep = 0;  // T
  char32_t move = 0;  // L
};

// A keymap together with an automaton.
struct CompiledLayout {
  std::string id;    // keymap id
  std::string name;  // keymap name
  std::string automaton_id;
  // From the keymap.
  absl::flat_hash_map<uint32_t, std::vector<KeyOutput>> keys;  // PackKey()
  // From the automaton.
  absl::flat_hash_map<std::pair<char32_t, char32_t>, std::vector<CombineRule>>
      combine;
  absl::flat_hash_map<char32_t, SplitRule> split;
  // Defaults for the behaviour switches; Engine merges user settings on top.
  Options options;
};

enum class DataKind { kKeymap, kAutomaton };

// Returns the file text for an id, or nullopt. Resolves `base`, a keymap's
// `automaton` and test cases' `keymap` / `automaton`.
using DataResolver =
    std::function<std::optional<std::string>(DataKind, std::string_view id)>;

// The keymaps and automata shipped with the engine.
std::vector<std::string> BuiltinIds(DataKind kind);
std::optional<std::string> BuiltinText(DataKind kind, std::string_view id);

// Parses and validates a keymap and its automaton (`automaton_id` if not
// empty, else the one the keymap names). Ids are looked up with `resolver`
// (default: the built-ins). Errors name the offending file and entry.
absl::StatusOr<std::shared_ptr<const CompiledLayout>> LoadLayout(
    std::string_view keymap_text, const DataResolver& resolver = nullptr,
    std::string_view automaton_id = "");

absl::StatusOr<std::shared_ptr<const CompiledLayout>> LoadBuiltinLayout(
    std::string_view keymap_id, std::string_view automaton_id = "");

// Parses one file (without its `base` chain); used by the test runner.
absl::StatusOr<Keymap> ParseKeymap(std::string_view text);
absl::StatusOr<Automaton> ParseAutomaton(std::string_view text);

// Validates the automaton and all inherited rules independently of a keymap.
absl::Status ValidateAutomaton(std::string_view text,
                               const DataResolver& resolver);

}  // namespace mozc::hangul

#endif  // MOZC_HANGUL_LAYOUT_H_
