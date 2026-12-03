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

// The condition language: a small boolean expression over the current
// syllable, used by key cases and combine rules for behaviour that tables
// alone cannot express (갈마들이, state-dependent combination).
//
// It is deliberately not Turing-complete: no variables, assignment, loops or
// arithmetic; every expression is evaluated once, in time linear in its size.
//
//   expr    := or
//   or      := and ("||" and)*
//   and     := not ("&&" not)*
//   not     := "!" not | primary
//   primary := "(" expr ")" | "true" | "false"
//            | SLOT                       -- slot is filled
//            | SLOT ("==" | "!=") JAMO    -- slot holds that jamo
//            | SLOT ("==" | "!=") "none"
//            | "last" ("==" | "!=") (SLOT | "none")
//            | "last_key" ("==" | "!=") (KEY | "none")
//            | "repeat" | "last_repeat"
//            | "T_combined"              -- final was composed from strokes
//   SLOT    := "L" | "V" | "T"
//   JAMO    := a compatibility jamo (ㅗ), a conjoining jamo, or U+XXXX
//
// `last` is the slot of the most recently entered jamo of the syllable.

#ifndef MOZC_HANGUL_CONDITION_H_
#define MOZC_HANGUL_CONDITION_H_

#include <cstdint>
#include <optional>
#include <string_view>
#include <vector>

#include "absl/status/statusor.h"
#include "hangul/jamo.h"

namespace mozc::hangul {

// What a condition can see. slot[i] is 0 when empty.
struct ConditionInput {
  char32_t slot[3] = {0, 0, 0};
  Role last = Role::kNone;
  std::optional<uint32_t> last_key;
  bool repeat = false;
  bool last_repeat = false;
  bool final_combined = false;
};

class Condition {
 public:
  // The empty string parses to "true".
  static absl::StatusOr<Condition> Parse(std::string_view text);

  bool Eval(const ConditionInput& in) const;
  std::optional<bool> constant() const;

 private:
  enum class Op {
    kTrue,
    kFalse,
    kFilled,
    kSlotIs,
    kLastIs,
    kLastKeyIs,
    kRepeat,
    kLastRepeat,
    kFinalCombined,
    kNot,
    kAnd,
    kOr
  };
  struct Node {
    Op op;
    int a = -1, b = -1;  // children (node indices)
    Role slot = Role::kNone;
    char32_t jamo = 0;   // kSlotIs: 0 means "none"
    std::optional<uint32_t> key;  // kLastKeyIs: nullopt means "none"
  };
  class Parser;

  bool EvalNode(int i, const ConditionInput& in) const;
  std::optional<bool> ConstantNode(int i) const;

  std::vector<Node> nodes_;
  int root_ = -1;
};

}  // namespace mozc::hangul

#endif  // MOZC_HANGUL_CONDITION_H_
