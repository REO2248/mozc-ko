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

// Loading and validating layout data (layout.proto in text format) into the
// form the engine uses.

#ifndef MOZC_HANGUL_LAYOUT_H_
#define MOZC_HANGUL_LAYOUT_H_

#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/container/flat_hash_map.h"
#include "absl/status/statusor.h"
#include "hangul/condition.h"
#include "hangul/jamo.h"
#include "hangul/keycode.h"
#include "hangul/layout.pb.h"

namespace mozc::hangul {

struct KeyOutput {
  Condition when;
  bool is_text = false;
  JamoSpec jamo;     // !is_text
  std::string text;  // is_text
};

struct CombineRule {
  Condition when;
  char32_t result = 0;
  bool unconditional = true;
  bool double_stroke = false;  // active only with Options.double_stroke
};

// Key of CompiledLayout::keys: CodeIndex(code) and modifiers.
inline uint32_t PackKey(int code_index, uint8_t modifiers) {
  return static_cast<uint32_t>(code_index) << 8 | modifiers;
}

struct SplitRule {
  char32_t keep = 0;  // T
  char32_t move = 0;  // L
};

struct CompiledLayout {
  std::string id;
  std::string name;
  absl::flat_hash_map<uint32_t, std::vector<KeyOutput>> keys;  // PackKey()
  absl::flat_hash_map<std::pair<char32_t, char32_t>, std::vector<CombineRule>>
      combine;
  absl::flat_hash_map<char32_t, SplitRule> split;
  // Defaults for the behaviour switches; Engine merges user settings on top.
  Options options;
  // Test cases of this file only (inherited ones are run on their own file).
  std::vector<TestCase> tests;
};

// Returns the layout text for an id, or nullopt. Used to resolve `base`.
using LayoutResolver =
    std::function<std::optional<std::string>(std::string_view id)>;

// Ids of the layouts shipped with the engine.
std::vector<std::string> BuiltinLayoutIds();
std::optional<std::string> BuiltinLayoutText(std::string_view id);

// Parses and validates a layout. `base` ids are looked up with `resolver`
// (defaults to the built-in layouts). Errors name the offending entry.
absl::StatusOr<std::shared_ptr<const CompiledLayout>> LoadLayout(
    std::string_view textproto, const LayoutResolver& resolver = nullptr);

absl::StatusOr<std::shared_ptr<const CompiledLayout>> LoadBuiltinLayout(
    std::string_view id);

}  // namespace mozc::hangul

#endif  // MOZC_HANGUL_LAYOUT_H_
