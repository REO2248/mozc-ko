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
#include "absl/strings/str_cat.h"
#include "testing/gunit.h"

namespace mozc::hangul {
namespace {

// Loads a keymap on the 두벌식 automaton; returns the error ("" if none).
std::string KeymapError(std::string_view keymap) {
  const auto layout =
      LoadLayout(absl::StrCat(keymap, "\nautomaton: \"dubeolsik\""));
  return layout.ok() ? "" : std::string(layout.status().message());
}

// Loads the 두벌식 keymap on `automaton`; returns the error ("" if none).
std::string AutomatonError(std::string_view automaton) {
  const DataResolver resolver =
      [&](DataKind kind, std::string_view id) -> std::optional<std::string> {
    if (kind == DataKind::kAutomaton && id == "t") return std::string(automaton);
    return BuiltinText(kind, id);
  };
  const auto layout =
      LoadLayout(*BuiltinText(DataKind::kKeymap, "dubeolsik"), resolver, "t");
  return layout.ok() ? "" : std::string(layout.status().message());
}

bool Has(const std::string& error, std::string_view part) {
  return absl::StrContains(error, part);
}

TEST(LayoutTest, BuiltinsLoad) {
  EXPECT_EQ(BuiltinIds(DataKind::kKeymap).size(), 5);
  EXPECT_EQ(BuiltinIds(DataKind::kAutomaton).size(), 4);
  for (const std::string& id : BuiltinIds(DataKind::kKeymap)) {
    const auto layout = LoadBuiltinLayout(id);
    ASSERT_TRUE(layout.ok()) << id << ": " << layout.status();
    EXPECT_EQ((*layout)->id, id);
    EXPECT_FALSE((*layout)->keys.empty());
    EXPECT_FALSE((*layout)->combine.empty());
  }
  EXPECT_EQ((*LoadBuiltinLayout("sebeolsik-390"))->automaton_id, "sebeolsik");
  EXPECT_EQ((*LoadBuiltinLayout("sebeolsik-final"))->automaton_id, "sebeolsik");
  EXPECT_EQ((*LoadBuiltinLayout("dubeolsik", "sebeolsik"))->automaton_id,
            "sebeolsik");
  EXPECT_FALSE(LoadBuiltinLayout("nope").ok());
  EXPECT_FALSE(LoadBuiltinLayout("dubeolsik", "nope").ok());
}

TEST(LayoutTest, OptionDefaults) {
  const Options two = (*LoadBuiltinLayout("dubeolsik"))->options;
  EXPECT_EQ(two.order(), Options::STRICT);
  EXPECT_TRUE(two.move_final());
  EXPECT_FALSE(two.tense_by_double_stroke());
  EXPECT_TRUE(two.compound_final_by_strokes());
  const Options three = (*LoadBuiltinLayout("sebeolsik-390"))->options;
  EXPECT_FALSE(three.move_final());
  EXPECT_TRUE(three.tense_by_double_stroke());
  // Unset in a file: the proto default.
  EXPECT_TRUE(Options().compound_vowel_by_strokes());
  EXPECT_FALSE(Options().non_choseong_combine());
}

TEST(LayoutTest, KeymapInheritance) {
  const auto layout = LoadLayout(R"(
    id: "child" base: "dubeolsik"
    key { key: "KeyQ" jamo: "Vㅏ" })");
  ASSERT_TRUE(layout.ok()) << layout.status();
  const CompiledLayout& l = **layout;
  EXPECT_EQ(l.id, "child");
  EXPECT_EQ(l.name, "두벌식 (KS X 5002)");     // inherited
  EXPECT_EQ(l.automaton_id, "dubeolsik");     // inherited
  EXPECT_EQ(l.keys.at(PackKey(CodeIndex("KeyQ"), 0))[0].jamo.jamo,
            0x1161);  // overridden
  EXPECT_TRUE(l.keys.at(PackKey(CodeIndex("KeyW"), 0))[0].jamo.either);
  EXPECT_FALSE(l.keys.contains(PackKey(CodeIndex("KeyQ"), kAltGr)));
}

TEST(LayoutTest, RequiresEffectiveKeysAfterInheritance) {
  EXPECT_TRUE(Has(KeymapError(R"(id: "empty" name: "Empty")"),
                  "no effective key mappings"));
  const auto inherited = LoadLayout(R"(id: "child" base: "dubeolsik")");
  ASSERT_TRUE(inherited.ok()) << inherited.status();
  EXPECT_FALSE((*inherited)->keys.empty());
}

TEST(LayoutTest, LimitsTextOutputByUtf8Bytes) {
  const std::string prefix = R"(key { key: "KeyA" text: ")";
  const std::string suffix = R"(" })";
  const std::string limit =
      std::string(kMaxLayoutTextBytes - std::string_view("한").size(), 'a') +
      "한";
  EXPECT_TRUE(KeymapError(prefix + limit + suffix).empty());
  EXPECT_TRUE(Has(KeymapError(prefix + limit + "a" + suffix),
                  "text exceeds 8192 UTF-8 bytes"));
  EXPECT_TRUE(Has(KeymapError(prefix + std::string(20 * 1024, 'a') + suffix),
                  "text exceeds 8192 UTF-8 bytes"));
}

TEST(LayoutTest, AutomatonInheritance) {
  const DataResolver resolver =
      [](DataKind kind, std::string_view id) -> std::optional<std::string> {
    if (kind == DataKind::kAutomaton && id == "child") {
      return R"(id: "child" base: "dubeolsik"
                combine { a: "Tㄱ" b: "Tㅅ" result: "Tㄲ" }
                options { order: FILL })";
    }
    return BuiltinText(kind, id);
  };
  const auto layout = LoadLayout(*BuiltinText(DataKind::kKeymap, "dubeolsik"),
                                 resolver, "child");
  ASSERT_TRUE(layout.ok()) << layout.status();
  const CompiledLayout& l = **layout;
  EXPECT_EQ(l.combine.at({0x11A8, 0x11BA}).size(), 1);
  EXPECT_EQ(l.combine.at({0x11A8, 0x11BA})[0].result, 0x11A9);  // replaced
  EXPECT_EQ(l.combine.at({0x11AF, 0x11A8})[0].result, 0x11B0);  // inherited
  EXPECT_EQ(l.options.order(), Options::FILL);
  EXPECT_TRUE(l.options.move_final());  // inherited
}

TEST(LayoutTest, KeymapErrors) {
  EXPECT_TRUE(Has(KeymapError("key { key: \"KeyQ\" jamo: \"Lㄱ\" }\nnonsense: 1"),
                  "line 2"));
  EXPECT_TRUE(Has(KeymapError(R"(combine { a: "Vㅗ" b: "Vㅏ" result: "Vㅘ" })"),
                  "combine"));  // automaton field in a keymap
  EXPECT_TRUE(Has(
      KeymapError(R"(key { key: "KeyQ" jamo: "Lㄱ" } key { key: "KeyQ" jamo: "Lㄴ" })"),
      "defined twice"));
  EXPECT_TRUE(Has(KeymapError(R"(key { key: "q" jamo: "Lㄱ" })"),
                  "not a KeyboardEvent.code"));
  EXPECT_TRUE(Has(KeymapError(R"(key { key: "Ctrl+KeyQ" jamo: "Lㄱ" })"),
                  "not a KeyboardEvent.code"));
  EXPECT_TRUE(Has(KeymapError(R"(key { key: "KeyQ" })"),
                  "either jamo/text or case"));
  EXPECT_TRUE(Has(KeymapError(R"(key { key: "KeyQ" jamo: "Lㄱ" text: "x" })"),
                  "exactly one"));
  EXPECT_TRUE(Has(KeymapError(R"(key { key: "KeyQ" jamo: "Vㄱ" })"),
                  "not a jamo of role V"));
  EXPECT_TRUE(Has(
      KeymapError(
          R"(key { key: "KeyQ" case { jamo: "Lㄱ" } case { when: "L" jamo: "Lㄴ" } })"),
      "must be last"));
  EXPECT_TRUE(Has(
      KeymapError(R"(key { key: "KeyQ" case { when: "L &&" jamo: "Lㄱ" } })"),
      "condition"));
  EXPECT_TRUE(Has(KeymapError(R"(base: "missing")"), "unknown base keymap"));
  const auto no_automaton = LoadLayout(R"(id: "x" key { key: "KeyQ" jamo: "Lㄱ" })");
  ASSERT_FALSE(no_automaton.ok());
  EXPECT_TRUE(Has(std::string(no_automaton.status().message()), "names no automaton"));
}

TEST(LayoutTest, AutomatonErrors) {
  EXPECT_TRUE(Has(AutomatonError(R"(key { key: "KeyQ" jamo: "Lㄱ" })"), "key"));
  // A combination may not change roles (libhangul issue #96 shape).
  EXPECT_TRUE(Has(AutomatonError(R"(combine { a: "Lㄱ" b: "Lㅅ" result: "Tㄳ" })"),
                  "must be a L jamo"));
  EXPECT_TRUE(Has(AutomatonError(R"(combine { a: "Cㄱ" b: "Cㅅ" result: "Tㄳ" })"),
                  "role-fixed"));
  EXPECT_TRUE(Has(AutomatonError(R"(combine { a: "Vㅗ" b: "Vㅏ" result: "Vㅘ" }
                                    combine { a: "Vㅗ" b: "Vㅏ" result: "Vㅙ" })"),
                  "unreachable"));
  EXPECT_EQ(AutomatonError(R"(combine { a: "Vㅗ" b: "Vㅏ" result: "Vㅘ" when: "L" }
                              combine { a: "Vㅗ" b: "Vㅏ" result: "Vㅙ" })"),
            "");
  // A switchable rule may be followed by a fallback for the same pair.
  EXPECT_EQ(AutomatonError(R"(
      combine { a: "Vㅗ" b: "Vㅏ" result: "Vㅘ" group: COMPOUND_VOWEL_BY_STROKES }
      combine { a: "Vㅗ" b: "Vㅏ" result: "Vㅙ" })"),
            "");
  EXPECT_TRUE(Has(AutomatonError(R"(split { jamo: "Tㄺ" keep: "Tㄹ" move: "Tㄱ" })"),
                  "must be a L jamo"));
  EXPECT_TRUE(Has(AutomatonError(R"(base: "missing")"), "unknown base automaton"));
}

TEST(LayoutTest, RejectsSelfLoop) {
  const std::string error =
      AutomatonError(R"(combine { a: "Lㄱ" b: "Lㄱ" result: "Lㄱ" })");
  EXPECT_TRUE(Has(error, "combine Lㄱ + Lㄱ -> Lㄱ: self-loop")) << error;
}

TEST(LayoutTest, RejectsUnreachableRules) {
  for (std::string_view when : {"", "   \\t", "(true || L)"}) {
    const std::string error = KeymapError(
        absl::StrCat("key { key: \"KeyR\" case { when: \"", when,
                     "\" jamo: \"Lㄱ\" } case { jamo: \"Lㄴ\" } }"));
    EXPECT_TRUE(Has(error, "key \"KeyR\": unconditional case 1")) << error;
  }
  EXPECT_TRUE(Has(KeymapError(R"(key {
    key: "KeyR" case { when: "L && !true" jamo: "Lㄱ" } })"),
                  "always-false"));
  EXPECT_TRUE(Has(AutomatonError(R"(
    combine { a: "Lㄱ" b: "Lㄱ" result: "Lㄲ" when: " " }
    combine { a: "Lㄱ" b: "Lㄱ" result: "Lㄴ" when: "L" })"),
                  "unreachable"));
  EXPECT_TRUE(Has(AutomatonError(R"(
    combine { a: "Lㄱ" b: "Lㄱ" result: "Lㄲ" when: ""
              group: TENSE_BY_DOUBLE_STROKE }
    combine { a: "Lㄱ" b: "Lㄱ" result: "Lㄴ" when: "L"
              group: COMPOUND_FINAL_BY_STROKES }
    combine { a: "Lㄱ" b: "Lㄱ" result: "Lㄴ"
              group: TENSE_BY_DOUBLE_STROKE })"),
                  "unreachable"));
}

TEST(LayoutTest, BaseLoopIsAnError) {
  const DataResolver resolver =
      [](DataKind kind, std::string_view id) -> std::optional<std::string> {
    if (id == "a") return R"(id: "a" base: "b")";
    if (id == "b") return R"(id: "b" base: "a")";
    return BuiltinText(kind, id);
  };
  auto error = [&](std::string_view text) {
    const auto l = LoadLayout(text, resolver);
    return l.ok() ? std::string() : std::string(l.status().message());
  };
  EXPECT_TRUE(Has(error(R"(id: "c" base: "a" automaton: "dubeolsik")"), "base loop"));
  EXPECT_TRUE(Has(error(R"(id: "c" base: "c" automaton: "dubeolsik")"), "base loop"));
  EXPECT_TRUE(Has(error(R"(id: "c" base: "dubeolsik" automaton: "a")"), "base loop"));
}

}  // namespace
}  // namespace mozc::hangul
