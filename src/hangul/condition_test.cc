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

#include "hangul/condition.h"

#include <string>

#include "hangul/jamo.h"
#include "testing/gunit.h"

namespace mozc::hangul {
namespace {

bool Eval(const std::string& expr, const ConditionInput& in) {
  absl::StatusOr<Condition> c = Condition::Parse(expr);
  EXPECT_TRUE(c.ok()) << expr << ": " << c.status();
  return c.ok() && c->Eval(in);
}

ConditionInput Go() {  // 고, last jamo ㅗ
  ConditionInput in;
  in.slot[0] = 0x1100;
  in.slot[1] = 0x1169;
  in.last = Role::kV;
  return in;
}

TEST(ConditionTest, Atoms) {
  const ConditionInput go = Go();
  EXPECT_TRUE(Eval("", go));
  EXPECT_TRUE(Eval("true", go));
  EXPECT_FALSE(Eval("false", go));
  EXPECT_TRUE(Eval("L", go));
  EXPECT_TRUE(Eval("V", go));
  EXPECT_FALSE(Eval("T", go));
  EXPECT_TRUE(Eval("V == ㅗ", go));
  EXPECT_TRUE(Eval("V==ㅗ", go));
  EXPECT_FALSE(Eval("V != ㅗ", go));
  EXPECT_TRUE(Eval("V == U+1169", go));
  EXPECT_TRUE(Eval("L == ㄱ", go));
  EXPECT_TRUE(Eval("T == none", go));
  EXPECT_FALSE(Eval("L == none", go));
  EXPECT_TRUE(Eval("last == V", go));
  EXPECT_TRUE(Eval("last != T", go));
  EXPECT_TRUE(Eval("last == none", ConditionInput()));
}

TEST(ConditionTest, Operators) {
  const ConditionInput go = Go();
  EXPECT_TRUE(Eval("L && !T", go));
  EXPECT_FALSE(Eval("!L", go));
  EXPECT_TRUE(Eval("!!L", go));
  EXPECT_TRUE(Eval("T || V", go));
  EXPECT_FALSE(Eval("T || !V", go));
  // && binds tighter than ||.
  EXPECT_TRUE(Eval("V || T && false", go));
  EXPECT_FALSE(Eval("(V || T) && false", go));
  EXPECT_TRUE(Eval("L && !V || last == V && V == ㅗ", go));
}

TEST(ConditionTest, CombinedFinal) {
  ConditionInput in;
  in.slot[2] = U'ᆬ';
  in.last = Role::kT;
  EXPECT_FALSE(Eval("last == T && T_combined", in));
  in.final_combined = true;
  EXPECT_TRUE(Eval("last == T && T_combined", in));
}

TEST(ConditionTest, Errors) {
  for (const char* bad :
       {"X", "L &&", "(L", "L)", "L == ", "V == ㄱ", "last == Q", "L ==== ㄱ",
        "L & V", "L V", "!", "last", "L == U+ZZ"}) {
    EXPECT_FALSE(Condition::Parse(bad).ok()) << bad;
  }
  EXPECT_FALSE(Condition::Parse(std::string(2000, '(')).ok());
}

}  // namespace
}  // namespace mozc::hangul
