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

#include "hangul/layout.h"

#include <optional>
#include <string>
#include <string_view>

#include "absl/status/status.h"
#include "absl/strings/match.h"
#include "testing/gunit.h"

namespace mozc::hangul {
namespace {

std::string ErrorOf(std::string_view text, const LayoutResolver& r = nullptr) {
  const auto layout = LoadLayout(text, r);
  return layout.ok() ? "" : std::string(layout.status().message());
}

TEST(LayoutTest, BuiltinsLoad) {
  for (const std::string& id : BuiltinLayoutIds()) {
    const auto layout = LoadBuiltinLayout(id);
    ASSERT_TRUE(layout.ok()) << id << ": " << layout.status();
    EXPECT_EQ((*layout)->id, id);
    EXPECT_FALSE((*layout)->keys.empty());
    EXPECT_FALSE((*layout)->tests.empty());
  }
  EXPECT_FALSE(LoadBuiltinLayout("nope").ok());
}

TEST(LayoutTest, Inheritance) {
  const auto layout = LoadLayout(R"(
    id: "child" base: "dubeolsik"
    key { key: "KeyQ" jamo: "Vㅏ" }
    combine { a: "Tㄱ" b: "Tㅅ" result: "Tㄲ" }
    options { order: FILL }
  )");
  ASSERT_TRUE(layout.ok()) << layout.status();
  const CompiledLayout& l = **layout;
  EXPECT_EQ(l.id, "child");
  EXPECT_EQ(l.name, "두벌식 (KS X 5002)");  // inherited
  EXPECT_EQ(l.keys.at(PackKey(CodeIndex("KeyQ"), 0))[0].jamo.jamo,
            0x1161);  // overridden
  EXPECT_TRUE(l.keys.at(PackKey(CodeIndex("KeyW"), 0))[0].jamo.either);
  EXPECT_FALSE(l.keys.contains(PackKey(CodeIndex("KeyQ"), kAltGr)));
  EXPECT_EQ(l.combine.at({0x11A8, 0x11BA}).size(), 1);
  EXPECT_EQ(l.combine.at({0x11A8, 0x11BA})[0].result, 0x11A9);  // replaced
  EXPECT_EQ(l.options.order(), Options::FILL);
  EXPECT_TRUE(l.options.move_final());  // inherited
  EXPECT_TRUE(l.tests.empty());  // the base's own tests are not copied
}

TEST(LayoutTest, ValidationErrors) {
  EXPECT_TRUE(absl::StrContains(ErrorOf("key { key: \"q\" jamo: \"Lㄱ\" }\n"
                                        "nonsense: 1"),
                                "line 2"));
  EXPECT_TRUE(absl::StrContains(
      ErrorOf(R"(key { key: "KeyQ" jamo: "Lㄱ" } key { key: "KeyQ" jamo: "Lㄴ" })"),
      "defined twice"));
  EXPECT_TRUE(absl::StrContains(ErrorOf(R"(key { key: "q" jamo: "Lㄱ" })"),
                                "not a KeyboardEvent.code"));
  EXPECT_TRUE(absl::StrContains(ErrorOf(R"(key { key: "KeyQ" })"),
                                "either jamo/text or case"));
  EXPECT_TRUE(absl::StrContains(
      ErrorOf(R"(key { key: "KeyQ" jamo: "Lㄱ" text: "x" })"), "exactly one"));
  EXPECT_TRUE(absl::StrContains(ErrorOf(R"(key { key: "KeyQ" jamo: "Vㄱ" })"),
                                "not a jamo of role V"));
  EXPECT_TRUE(absl::StrContains(
      ErrorOf(R"(key { key: "KeyQ" case { jamo: "Lㄱ" } case { when: "L" jamo: "Lㄴ" } })"),
      "must be the last case"));
  EXPECT_TRUE(absl::StrContains(
      ErrorOf(R"(key { key: "KeyQ" case { when: "L &&" jamo: "Lㄱ" } })"),
      "condition"));
  // A combination may not change roles (libhangul issue #96 shape).
  EXPECT_TRUE(absl::StrContains(
      ErrorOf(R"(combine { a: "Lㄱ" b: "Lㅅ" result: "Tㄳ" })"),
      "must be a L jamo"));
  EXPECT_TRUE(absl::StrContains(
      ErrorOf(R"(combine { a: "Cㄱ" b: "Cㅅ" result: "Tㄳ" })"), "role-fixed"));
  EXPECT_TRUE(absl::StrContains(
      ErrorOf(R"(combine { a: "Vㅗ" b: "Vㅏ" result: "Vㅘ" }
                 combine { a: "Vㅗ" b: "Vㅏ" result: "Vㅙ" })"),
      "unreachable"));
  EXPECT_EQ(ErrorOf(R"(combine { a: "Vㅗ" b: "Vㅏ" result: "Vㅘ" when: "L" }
                       combine { a: "Vㅗ" b: "Vㅏ" result: "Vㅙ" })"),
            "");
  EXPECT_TRUE(absl::StrContains(
      ErrorOf(R"(split { jamo: "Tㄺ" keep: "Tㄹ" move: "Tㄱ" })"),
      "must be a L jamo"));
  EXPECT_TRUE(
      absl::StrContains(ErrorOf(R"(base: "missing")"), "unknown base"));
}

TEST(LayoutTest, BaseLoopIsAnError) {
  const LayoutResolver resolver =
      [](std::string_view id) -> std::optional<std::string> {
    if (id == "a") return R"(id: "a" base: "b")";
    if (id == "b") return R"(id: "b" base: "a")";
    return std::nullopt;
  };
  EXPECT_TRUE(absl::StrContains(ErrorOf(R"(id: "c" base: "a")", resolver),
                                "base loop"));
  EXPECT_TRUE(absl::StrContains(ErrorOf(R"(id: "c" base: "c")", resolver),
                                "base loop"));
}

}  // namespace
}  // namespace mozc::hangul
