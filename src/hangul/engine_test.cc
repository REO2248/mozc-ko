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

#include "hangul/engine.h"

#include <cstddef>
#include <iostream>
#include <map>
#include <memory>
#include <optional>
#include <random>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/strings/str_cat.h"
#include "absl/strings/str_split.h"
#include "hangul/jamo.h"
#include "hangul/keycode.h"
#include "hangul/layout.h"
#include "hangul/test_case_runner.h"
#include "testing/gunit.h"

namespace mozc::hangul {
namespace {

#include "hangul/testdata/automaton_condition_demo.inc"
#include "hangul/testdata/automaton_old_hangul_demo.inc"
#include "hangul/testdata/keymap_condition_demo.inc"
#include "hangul/testdata/keymap_old_hangul_demo.inc"

struct TestFile {
  DataKind kind;
  std::string_view id;
  std::string_view text;
};
constexpr TestFile kTestFiles[] = {
    {DataKind::kKeymap, "old-hangul-demo", kKeymapOldHangul},
    {DataKind::kAutomaton, "old-hangul-demo", kAutomatonOldHangul},
    {DataKind::kKeymap, "condition-demo", kKeymapCondition},
    {DataKind::kAutomaton, "condition-demo", kAutomatonCondition},
};

// Built-ins plus the files in testdata/.
std::optional<std::string> Resolve(DataKind kind, std::string_view id) {
  for (const TestFile& f : kTestFiles) {
    if (f.kind == kind && f.id == id) return std::string(f.text);
  }
  return BuiltinText(kind, id);
}

std::shared_ptr<const CompiledLayout> Builtin(std::string_view keymap,
                                              std::string_view automaton = "") {
  auto layout = LoadBuiltinLayout(keymap, automaton);
  EXPECT_TRUE(layout.ok()) << layout.status();
  return *layout;
}

// Every built-in keymap on every built-in automaton, and the test keymaps.
std::vector<std::shared_ptr<const CompiledLayout>> AllLayouts() {
  std::vector<std::shared_ptr<const CompiledLayout>> all;
  for (const std::string& k : BuiltinIds(DataKind::kKeymap)) {
    for (const std::string& a : BuiltinIds(DataKind::kAutomaton)) {
      all.push_back(Builtin(k, a));
    }
  }
  for (const TestFile& f : kTestFiles) {
    if (f.kind != DataKind::kKeymap) continue;
    auto layout = LoadLayout(f.text, Resolve);
    EXPECT_TRUE(layout.ok()) << layout.status();
    if (layout.ok()) all.push_back(*layout);
  }
  return all;
}

std::string U8(char32_t c) { return ToUtf8(std::u32string(1, c)); }

// Presses the key that types `c` on US QWERTY.
Result Press(Engine& e, char32_t c) {
  const std::optional<KeyStroke> key = FromUsChar(c);
  EXPECT_TRUE(key.has_value()) << U8(c);
  return e.ProcessKey(*key);
}

// Types `keys` and returns the final preedit.
std::string Type(Engine& e, std::u32string_view keys, std::string* commit) {
  std::string preedit;
  for (char32_t k : keys) {
    const Result r = Press(e, k);
    *commit += r.commit;
    preedit = r.preedit;
  }
  return preedit;
}

// ---------------------------------------------------------------------------
// Data-driven cases carried by the layout files.

TEST(EngineTest, DataFileCases) {
  int cases = 0;
  auto run = [&](DataKind kind, std::string_view text) {
    int n = 0;
    for (const std::string& failure : RunFileTests(kind, text, Resolve, &n)) {
      ADD_FAILURE() << failure;
    }
    EXPECT_GT(n, 0);
    cases += n;
  };
  for (DataKind kind : {DataKind::kKeymap, DataKind::kAutomaton}) {
    for (const std::string& id : BuiltinIds(kind)) {
      run(kind, *BuiltinText(kind, id));
    }
  }
  for (const TestFile& f : kTestFiles) {
    if (f.kind == DataKind::kKeymap) run(f.kind, f.text);
  }
  EXPECT_GE(cases, 100);
  std::cout << "data file cases: " << cases << std::endl;
}

TEST(EngineTest, AutomatonCaseNeedsKeymap) {
  const std::vector<std::string> f = RunFileTests(
      DataKind::kAutomaton,
      R"(id: "x" test { name: "no keymap" keys: "r" expect: "–｜ㄱ" })");
  ASSERT_EQ(f.size(), 1);
  EXPECT_NE(f[0].find("unknown keymap"), std::string::npos) << f[0];
}

TEST(EngineTest, UserOptionsOverrideAutomatonDefaults) {
  Options user;
  user.set_move_final(false);
  Engine e(Builtin("dubeolsik"), user);
  EXPECT_FALSE(e.options().move_final());
  EXPECT_EQ(e.options().order(), Options::STRICT);  // automaton default kept
  std::string commit;
  EXPECT_EQ(Type(e, U"rksk", &commit), "ㅏ");
  EXPECT_EQ(commit, "간");
  // SetOptions applies from the next key and keeps the composition.
  e.Reset();
  commit.clear();
  Type(e, U"rks", &commit);
  e.SetOptions(Options());
  EXPECT_TRUE(e.options().move_final());
  EXPECT_EQ(Type(e, U"k", &commit), "나");
  EXPECT_EQ(commit, "가");
}

TEST(EngineTest, RunnerReportsMismatch) {
  TestCase t;
  t.set_name("wrong on purpose");
  t.set_keys("r k");
  t.set_expect("–｜ㄱ → –｜거");
  const std::string f = RunTestCase(Builtin("dubeolsik"), t);
  EXPECT_NE(f.find("actual:   –｜ㄱ → –｜가"), std::string::npos) << f;
  t.set_keys("r");
  EXPECT_NE(RunTestCase(Builtin("dubeolsik"), t).find("2 expected steps"),
            std::string::npos);
}

TEST(EngineTest, RunnerDistinguishesPassedAndMappedSpace) {
  const auto mapped = LoadLayout(R"(
    base: "dubeolsik"
    key { key: "Space" text: " " })");
  ASSERT_TRUE(mapped.ok()) << mapped.status();
  const auto builtin = Builtin("dubeolsik");
  TestCase t;
  t.set_keys("r k Space");
  t.set_expect("–｜ㄱ → –｜가 → 가｜–｜pass");
  EXPECT_EQ(RunTestCase(builtin, t), "");
  EXPECT_NE(RunTestCase(*mapped, t).find("가␠｜–"), std::string::npos);
  t.set_expect("–｜ㄱ → –｜가 → 가␠｜–");
  EXPECT_EQ(RunTestCase(*mapped, t), "");
  EXPECT_NE(RunTestCase(builtin, t).find("가｜–｜pass"), std::string::npos);
  t.set_expect("–｜ㄱ → –｜가 → 가｜–");
  EXPECT_NE(RunTestCase(builtin, t), "");  // Only consumed is wrong.
}

TEST(EngineTest, NumpadMappingIsSeparateFromNumberRow) {
  const auto layout = LoadLayout(R"(
    base: "dubeolsik"
    key { key: "Numpad1" text: "1" })");
  ASSERT_TRUE(layout.ok()) << layout.status();
  TestCase t;
  t.set_keys("r k Numpad1 r k Digit1");
  t.set_expect("–｜ㄱ → –｜가 → 가1｜– → –｜ㄱ → –｜가 → 가｜–｜pass");
  EXPECT_EQ(RunTestCase(*layout, t), "");
}

TEST(EngineTest, AutoRepeatDoesNotCountAsDoubleStroke) {
  const auto layout = Builtin("dubeolsik");
  TestCase t;
  t.mutable_options()->set_tense_by_double_stroke(true);
  t.set_keys("KeyR Repeat+KeyR KeyR");
  t.set_expect("–｜ㄱ → ㄱ｜ㄱ → ㄱ｜ㄱ");
  EXPECT_EQ(RunTestCase(layout, t), "");
  t.set_keys("KeyR KeyR");
  t.set_expect("–｜ㄱ → –｜ㄲ");
  EXPECT_EQ(RunTestCase(layout, t), "");
  t.set_keys("k Repeat+k");
  t.set_expect("–｜ㄱ → ㄱ｜ㄱ");
  EXPECT_EQ(RunTestCase(Builtin("sebeolsik-390"), t), "");
  t.set_keys("r k r Repeat+r");
  t.set_expect("–｜ㄱ → –｜가 → –｜각 → 각｜ㄱ");
  EXPECT_EQ(RunTestCase(layout, t), "");
}

TEST(EngineTest, CombinationHistoryIsBounded) {
  // Exercise the exact self-loop against the runtime guard with a layout
  // supplied directly, bypassing the loader's self-loop rejection.
  auto self_loop = std::make_shared<CompiledLayout>();
  self_loop->keys[PackKey(CodeIndex("KeyR"), 0)] = {
      KeyOutput{.jamo = *ParseJamoSpec("Lㄱ")}};
  self_loop->combine[{0x1100, 0x1100}] = {{.result = 0x1100}};
  // A two-rule cycle can also be loaded from a user file.
  const auto cycle =
      LoadLayout(R"(automaton: "cycle" key { key: "KeyR" jamo: "Lㄱ" })",
                 [](DataKind, std::string_view) -> std::optional<std::string> {
                   return R"(
          combine { a: "Lㄱ" b: "Lㄱ" result: "Lㄲ" }
          combine { a: "Lㄲ" b: "Lㄱ" result: "Lㄱ" })";
                 });
  ASSERT_TRUE(cycle.ok()) << cycle.status();
  const std::shared_ptr<const CompiledLayout> layouts[] = {self_loop, *cycle};
  for (const auto& layout : layouts) {
    Engine e(layout);
    for (int i = 0; i < 2048; ++i) {
      const Result r = Press(e, U'r');
      const bool boundary = i > 0 && i % 32 == 0;
      EXPECT_EQ(r.commit, boundary ? (layout == self_loop ? "ㄱ" : "ㄲ") : "")
          << "stroke " << i + 1;
      EXPECT_TRUE(r.consumed);
    }
    for (int i = 0; i < 32; ++i) {
      const Result r = e.Backspace();
      EXPECT_EQ(r.preedit.empty(), i == 31);
      EXPECT_TRUE(r.consumed);
      EXPECT_TRUE(r.commit.empty());
    }
    EXPECT_FALSE(e.Backspace().consumed);
  }
}

constexpr std::string_view kToneMarkKeymap = R"(
    automaton: "sebeolsik"
    key { key: "KeyH" jamo: "LU+1112" }
    key { key: "KeyA" jamo: "VU+119E" }
    key { key: "KeyN" jamo: "TU+11AB" }
    key { key: "KeyL" jamo: "LU+115F" }
    key { key: "KeyV" jamo: "VU+1160" }
    key { key: "Digit1" text: "〮" }
    key { key: "Digit2" text: "〯" })";

TEST(EngineTest, ExplicitFillersAndEditableToneMarks) {
  const auto layout = LoadLayout(kToneMarkKeymap);
  ASSERT_TRUE(layout.ok()) << layout.status();
  TestCase t;
  t.set_keys("h a n 1 BS 2 Flush");
  t.set_expect(
      "–｜ㅎ → –｜ᄒᆞ → –｜ᄒᆞᆫ → –｜ᄒᆞᆫ〮 → –｜ᄒᆞᆫ → "
      "–｜ᄒᆞᆫ〯 → ᄒᆞᆫ〯｜–");
  EXPECT_EQ(RunTestCase(*layout, t), "");
  t.set_keys("1 l v n BS BS BS");
  t.set_expect(
      "–｜–｜pass → –｜{LU+115F} → –｜{LU+115F,VU+1160} → "
      "–｜{LU+115F,VU+1160,Tㄴ} → –｜{LU+115F,VU+1160} → "
      "–｜{LU+115F} → –｜–");
  EXPECT_EQ(RunTestCase(*layout, t), "");
  t.set_keys("h a n 1 2 h");
  t.set_expect(
      "–｜ㅎ → –｜ᄒᆞ → –｜ᄒᆞᆫ → –｜ᄒᆞᆫ〮 → "
      "–｜ᄒᆞᆫ〯 → ᄒᆞᆫ〯｜ㅎ");
  EXPECT_EQ(RunTestCase(*layout, t), "");
  t.mutable_options()->set_commit_isolated_jamo(Options::CONJOINING);
  t.set_keys("h Flush h l");
  t.set_expect("–｜ㅎ → {Lㅎ}｜– → –｜ㅎ → {Lㅎ}｜{LU+115F}");
  EXPECT_EQ(RunTestCase(*layout, t), "");
}

TEST(EngineTest, BackspaceRestoresReplacedToneMark) {
  const auto layout = LoadLayout(kToneMarkKeymap);
  ASSERT_TRUE(layout.ok()) << layout.status();
  TestCase t;
  t.set_keys("h a n 1 2 BS BS BS");
  t.set_expect(
      "–｜ㅎ → –｜ᄒᆞ → –｜ᄒᆞᆫ → –｜ᄒᆞᆫ〮 → –｜ᄒᆞᆫ〯 → "
      "–｜ᄒᆞᆫ〮 → –｜ᄒᆞᆫ → –｜ᄒᆞ");
  EXPECT_EQ(RunTestCase(*layout, t), "");
}

TEST(EngineTest, ToneMarkBackspaceFollowsDeletionMode) {
  const auto layout = LoadLayout(kToneMarkKeymap);
  ASSERT_TRUE(layout.ok()) << layout.status();
  TestCase t;
  t.set_keys("h a n 1 BS");
  t.set_expect("–｜ㅎ → –｜ᄒᆞ → –｜ᄒᆞᆫ → –｜ᄒᆞᆫ〮 → –｜ᄒᆞᆫ");
  t.mutable_options()->set_backspace_by_syllable(false);
  EXPECT_EQ(RunTestCase(*layout, t), "");
  t.set_expect("–｜ㅎ → –｜ᄒᆞ → –｜ᄒᆞᆫ → –｜ᄒᆞᆫ〮 → –｜–");
  t.mutable_options()->set_backspace_by_syllable(true);
  EXPECT_EQ(RunTestCase(*layout, t), "");
}

TEST(EngineTest, ToneMarkReplacementsCountTowardHistoryLimit) {
  const auto layout = LoadLayout(kToneMarkKeymap);
  ASSERT_TRUE(layout.ok()) << layout.status();
  Engine e(*layout);
  std::string commit;
  ASSERT_EQ(Type(e, U"han", &commit), "ᄒᆞᆫ");
  for (int i = 0; i < 29; ++i) {
    const Result r = Press(e, i % 2 == 0 ? U'1' : U'2');
    ASSERT_TRUE(r.commit.empty()) << i;
    ASSERT_TRUE(r.consumed) << i;
  }
  EXPECT_EQ(e.Backspace().preedit, "ᄒᆞᆫ〯");
  EXPECT_EQ(Press(e, U'1').preedit, "ᄒᆞᆫ〮");
  const Result r = Press(e, U'2');
  EXPECT_EQ(r.commit, "ᄒᆞᆫ〯");
  EXPECT_TRUE(r.preedit.empty());
  EXPECT_TRUE(r.consumed);
  EXPECT_FALSE(e.Backspace().consumed);
}

// ---------------------------------------------------------------------------
// Key tables, cross-checked against the tables in the research notes rather
// than against the layout files themselves.

void ExpectLoneJamo(const std::shared_ptr<const CompiledLayout>& layout,
                    std::u32string_view keys, std::u32string_view jamo) {
  ASSERT_EQ(keys.size(), jamo.size());
  for (size_t i = 0; i < keys.size(); ++i) {
    Engine e(layout);
    const Result r = Press(e, keys[i]);
    EXPECT_EQ(r.preedit, U8(jamo[i]))
        << layout->id << " key " << U8(keys[i]);
  }
}

TEST(EngineTest, DubeolsikKeyTable) {
  const auto l = Builtin("dubeolsik");
  ExpectLoneJamo(l, U"qwertyuiopasdfghjklzxcvbnm",
                 U"ㅂㅈㄷㄱㅅㅛㅕㅑㅐㅔㅁㄴㅇㄹㅎㅗㅓㅏㅣㅋㅌㅊㅍㅠㅜㅡ");
  ExpectLoneJamo(l, U"QWERTYUIOPASDFGHJKLZXCVBNM",
                 U"ㅃㅉㄸㄲㅆㅛㅕㅑㅒㅖㅁㄴㅇㄹㅎㅗㅓㅏㅣㅋㅌㅊㅍㅠㅜㅡ");
}

// Checks role and jamo of each key: L alone, V after ㅇ, T after 아.
void ExpectRoles(const std::shared_ptr<const CompiledLayout>& layout,
                 std::u32string_view keys, std::u32string_view jamo,
                 Role role) {
  ASSERT_EQ(keys.size(), jamo.size());
  for (size_t i = 0; i < keys.size(); ++i) {
    Engine e(layout);
    std::string commit;
    const char32_t j = CompatToRole(jamo[i], role);
    ASSERT_NE(j, 0);
    std::string preedit, want;
    switch (role) {
      case Role::kL:
        preedit = Type(e, std::u32string(1, keys[i]), &commit);
        want = U8(jamo[i]);
        break;
      case Role::kV:
        Press(e, U'j');  // Lㅇ on 390 and 최종
        preedit = Type(e, std::u32string(1, keys[i]), &commit);
        want = U8(*ComposeSyllable(0x110B, j, 0));
        break;
      default:
        Press(e, U'j');
        Press(e, U'f');  // 아
        preedit = Type(e, std::u32string(1, keys[i]), &commit);
        want = U8(*ComposeSyllable(0x110B, 0x1161, j));
        break;
    }
    EXPECT_EQ(commit, "") << layout->id << " key " << U8(keys[i]);
    EXPECT_EQ(preedit, want) << layout->id << " key " << U8(keys[i]);
  }
}

TEST(EngineTest, SebeolsikKeyTables) {
  for (const char* id : {"sebeolsik-390", "sebeolsik-final"}) {
    const auto l = Builtin(id);
    ExpectRoles(l, U"khuyi;njlo0'pm", U"ㄱㄴㄷㄹㅁㅂㅅㅇㅈㅊㅋㅌㅍㅎ", Role::kL);
    ExpectRoles(l, U"fr6tce7v4b5g8d/9", U"ㅏㅐㅑㅓㅔㅕㅖㅗㅛㅜㅠㅡㅢㅣㅗㅜ",
                Role::kV);
    ExpectRoles(l, U"xswz3q2a1", U"ㄱㄴㄹㅁㅂㅅㅆㅇㅎ", Role::kT);
  }
  ExpectRoles(Builtin("sebeolsik-390"), U"R", U"ㅒ", Role::kV);
  ExpectRoles(Builtin("sebeolsik-390"), U"A!ZEWQFSDCVX",
              U"ㄷㅈㅊㅋㅌㅍㄲㄶㄺㄻㅀㅄ", Role::kT);
  ExpectRoles(Builtin("sebeolsik-final"), U"G", U"ㅒ", Role::kV);
  ExpectRoles(Builtin("sebeolsik-final"), U"A#ZCWQ!VES@FDT%$RX",
              U"ㄷㅈㅊㅋㅌㅍㄲㄳㄵㄶㄺㄻㄼㄽㄾㄿㅀㅄ", Role::kT);
}

// ---------------------------------------------------------------------------
// 두벌식 re-syllabification, exhaustively.

TEST(EngineTest, DubeolsikMovesEverySimpleFinal) {
  const auto l = Builtin("dubeolsik");
  // 14 simple finals plus one-key ㄲ ㅆ: the whole final moves.
  const std::u32string keys = U"rseafqtdwczxvgRT";
  const std::u32string jamo = U"ㄱㄴㄷㅁㄹㅂㅅㅇㅈㅊㅋㅌㅍㅎㄲㅆ";
  for (size_t i = 0; i < keys.size(); ++i) {
    Engine e(l);
    std::string commit;
    const std::string preedit =
        Type(e, std::u32string(U"rk") + keys[i] + U"k", &commit);
    EXPECT_EQ(commit, "가") << U8(keys[i]);
    EXPECT_EQ(preedit,
              U8(*ComposeSyllable(CompatToRole(jamo[i], Role::kL), 0x1161, 0)))
        << U8(keys[i]);
  }
}

TEST(EngineTest, DubeolsikDoubleFinalKeepsFirstPart) {
  const auto l = Builtin("dubeolsik");
  // first key, second key, compound final
  const std::vector<std::u32string> cases = {
      U"rtㄳ", U"swㄵ", U"sgㄶ", U"frㄺ", U"faㄻ", U"fqㄼ",
      U"ftㄽ", U"fxㄾ", U"fvㄿ", U"fgㅀ", U"qtㅄ"};
  const std::u32string first_jamo = U"ㄱㄴㄴㄹㄹㄹㄹㄹㄹㄹㅂ";
  const std::u32string second_jamo = U"ㅅㅈㅎㄱㅁㅂㅅㅌㅍㅎㅅ";
  for (size_t i = 0; i < cases.size(); ++i) {
    Engine e(l);
    std::string commit;
    const std::u32string& c = cases[i];
    const std::string full = Type(e, std::u32string(U"rk") + c[0] + c[1], &commit);
    EXPECT_EQ(full, U8(*ComposeSyllable(0x1100, 0x1161,
                                        CompatToRole(c[2], Role::kT))));
    const std::string preedit = Type(e, U"k", &commit);
    EXPECT_EQ(commit, U8(*ComposeSyllable(
                          0x1100, 0x1161, CompatToRole(first_jamo[i], Role::kT))));
    EXPECT_EQ(preedit, U8(*ComposeSyllable(
                           CompatToRole(second_jamo[i], Role::kL), 0x1161, 0)));
  }
}

TEST(EngineTest, SplitRuleMovesPartOfOneKeyFinal) {
  // 최종 on a 세벌식 automaton with 도깨비불 and a split rule for one-key ㄺ.
  const DataResolver resolver =
      [](DataKind kind, std::string_view id) -> std::optional<std::string> {
    if (kind == DataKind::kAutomaton && id == "split") {
      return R"(id: "split" base: "sebeolsik"
                options { move_final: true }
                split { jamo: "Tㄺ" keep: "Tㄹ" move: "Lㄱ" })";
    }
    return BuiltinText(kind, id);
  };
  const auto l = LoadLayout(*BuiltinText(DataKind::kKeymap, "sebeolsik-final"),
                            resolver, "split");
  ASSERT_TRUE(l.ok()) << l.status();
  Engine e(*l);
  std::string commit;
  EXPECT_EQ(Type(e, U"uf@f", &commit), "가");
  EXPECT_EQ(commit, "달");
  // Without a split rule (or an L form) a fixed final does not move.
  Engine e2(Builtin("sebeolsik-final"));
  commit.clear();
  EXPECT_EQ(Type(e2, U"uf@f", &commit), "ㅏ");
  EXPECT_EQ(commit, "닭");
}

TEST(EngineTest, ConjoiningIsolatedJamoOption) {
  Options user;
  user.set_isolated_jamo(Options::CONJOINING);
  Engine e(Builtin("dubeolsik"), user);
  EXPECT_EQ(Press(e, U'r').preedit, "ᄀᅠ");
  EXPECT_EQ(Press(e, U'k').preedit, "가");
  e.Reset();
  EXPECT_EQ(Press(e, U'k').preedit, "ᅟᅡ");
}

// ---------------------------------------------------------------------------
// Every modern syllable can be typed on every built-in layout, gives exactly
// that syllable, and backspaces to empty one keystroke at a time.

using KeySeq = std::u32string;

// Shortest fresh-key sequence for each jamo. The engine can combine the
// current slot value with a single new key, so only the left side can be
// assembled from multiple strokes.
std::map<std::pair<Role, char32_t>, KeySeq> JamoKeys(
    const CompiledLayout& layout) {
  std::map<std::pair<Role, char32_t>, KeySeq> out;
  auto add = [&](Role r, char32_t j, KeySeq k) {
    auto [it, inserted] = out.emplace(std::make_pair(r, j), k);
    if (inserted) return true;
    if (k.size() >= it->second.size()) return false;
    it->second = std::move(k);
    return true;
  };
  for (char32_t key = 0x21; key < 0x7F; ++key) {
    const KeyStroke ks = *FromUsChar(key);
    const auto found =
        layout.keys.find(PackKey(CodeIndex(ks.code), ks.modifiers));
    if (found == layout.keys.end()) continue;
    const std::vector<KeyOutput>& outputs = found->second;
    if (outputs.size() != 1 || outputs[0].is_text) continue;
    const JamoSpec& s = outputs[0].jamo;
    if (s.either) {
      if (s.initial) add(Role::kL, s.initial, KeySeq(1, key));
      if (s.final) add(Role::kT, s.final, KeySeq(1, key));
    } else {
      add(s.role, s.jamo, KeySeq(1, key));
    }
  }
  const auto singles = out;
  bool changed;
  do {
    changed = false;
    for (const auto& [pair, rules] : layout.combine) {
      const Role r = RoleOf(pair.first);
      const auto a = out.find({r, pair.first});
      const auto b = singles.find({r, pair.second});
      if (a == out.end() || b == singles.end()) continue;
      for (const CombineRule& rule : rules) {
        if (RuleActive(rule, layout.options) && rule.when.Eval({})) {
          changed |= add(r, rule.result, a->second + b->second);
          break;
        }
      }
    }
  } while (changed);
  return out;
}

// Reference typing sequences for condition-based layouts, in Unicode jamo
// order. A key's action depends on earlier strokes, so the unconditional
// table scanner above cannot recover these sequences.
void AddAlternatingJamoKeys(std::string_view id,
                            std::map<std::pair<Role, char32_t>, KeySeq>& keys) {
  auto add = [&](Role role, char32_t first, std::string_view sequences) {
    for (std::string_view seq : absl::StrSplit(sequences, ' ')) {
      keys[{role, first++}] = KeySeq(seq.begin(), seq.end());
    }
  };
  const bool gong = id == "sebeolsik-2014";
  add(Role::kL, kLBase, gong ? "k kk h u uu y i ; ;; n nn j l ll o 0 ' p m"
                             : "k kk h u uu y i ; ;; n nn j l ll o / ' p m");
  if (id == "shin-sebeolsik-p2") {
    add(Role::kV, kVBase, "f e w q r c t s v /f /e /d x b or oc od a g id d");
    add(Role::kT, kTBase + 1,
        "c cc cq s sv sd g w wc wz we wq wr wf wd z e eq q x a v b t r f d");
  } else if (id == "shin-sebeolsik-2012") {
    add(Role::kV, kVBase, "f t w q r c e s v pf pt pd x b or oc od a g i d");
    add(Role::kT, kTBase + 1,
        "x xx xq s sg sc t w wx wz we wq wr wv wc z e eq q d a g f b r v c");
  } else {
    add(Role::kV, kVBase, "f t 6 T r c e 7 v /f /t /d 4 b 9r 9c 9d 5 g 8 d");
    add(Role::kT, kTBase + 1,
        "x X C s E S d w W Z D R F V Q z 3 A q 2 a e r c f v 1");
  }
}

TEST(EngineTest, EveryModernSyllableOnEveryLayout) {
  for (const std::string& id : BuiltinIds(DataKind::kKeymap)) {
    const auto layout = Builtin(id);
    auto keys = JamoKeys(*layout);
    if (id == "shin-sebeolsik-p2" || id == "shin-sebeolsik-2012" ||
        id == "sebeolsik-2014") {
      AddAlternatingJamoKeys(id, keys);
    }
    Engine e(layout);
    int typed = 0;
    for (char32_t s = kSBase; s < kSBase + kSCount; ++s) {
      const Decomposed d = *DecomposeSyllable(s);
      const auto l = keys.find({Role::kL, d.l});
      const auto v = keys.find({Role::kV, d.v});
      const auto t = keys.find({Role::kT, d.t});
      ASSERT_NE(l, keys.end()) << id << " cannot type L " << std::hex << static_cast<uint32_t>(d.l);
      ASSERT_NE(v, keys.end()) << id << " cannot type V " << std::hex << static_cast<uint32_t>(d.v);
      ASSERT_TRUE(d.t == 0 || t != keys.end())
          << id << " cannot type T " << std::hex << static_cast<uint32_t>(d.t);
      const KeySeq seq = l->second + v->second + (d.t ? t->second : KeySeq());
      std::string commit;
      const std::string preedit = Type(e, seq, &commit);
      ASSERT_EQ(commit, "") << id << " " << U8(s);
      ASSERT_EQ(preedit, U8(s)) << id;
      // Backspace walks back one keystroke at a time to empty.
      for (size_t i = 0; i < seq.size(); ++i) {
        const Result r = e.Backspace();
        ASSERT_TRUE(r.consumed);
        ASSERT_EQ(r.preedit.empty(), i + 1 == seq.size()) << id << " " << U8(s);
      }
      ASSERT_FALSE(e.Backspace().consumed);
      // And typing it again then flushing commits exactly the syllable.
      Type(e, seq, &commit);
      ASSERT_EQ(e.Flush().commit, U8(s));
      ++typed;
    }
    EXPECT_EQ(typed, 11172) << id;
  }
}

TEST(EngineTest, EveryConjoiningJamoOnBothOldHangulLayouts) {
  for (const std::string_view id : {"dubeolsik-old", "sebeolsik-old"}) {
    const auto layout = Builtin(id);
    const auto keys = JamoKeys(*layout);
    Engine e(layout);
    int typed = 0;
    for (char32_t jamo = 0x1100; jamo <= 0xD7FB; ++jamo) {
      const Role role = RoleOf(jamo);
      if (role == Role::kNone) continue;
      SCOPED_TRACE(absl::StrCat(id, " U+", absl::Hex(jamo)));
      const char32_t l = role == Role::kL ? jamo : U'ᄀ';
      const char32_t v = role == Role::kV ? jamo : U'ᅡ';
      const char32_t t = role == Role::kT ? jamo : 0;
      const auto lk = keys.find({Role::kL, l});
      const auto vk = keys.find({Role::kV, v});
      const auto tk = keys.find({Role::kT, t});
      ASSERT_NE(lk, keys.end());
      ASSERT_NE(vk, keys.end());
      ASSERT_TRUE(!t || tk != keys.end());
      const KeySeq seq = lk->second + vk->second + (t ? tk->second : KeySeq());
      std::u32string expected{l, v};
      if (t) expected.push_back(t);
      if (const auto modern = ComposeSyllable(l, v, t)) {
        expected.assign(1, *modern);
      }
      std::vector<std::string> snapshots{""};
      for (char32_t key : seq) {
        const Result r = Press(e, key);
        ASSERT_TRUE(r.consumed);
        ASSERT_TRUE(r.commit.empty());
        snapshots.push_back(r.preedit);
      }
      ASSERT_EQ(e.Preedit(), ToUtf8(expected));
      for (size_t i = seq.size(); i > 0; --i) {
        const Result r = e.Backspace();
        ASSERT_TRUE(r.consumed);
        ASSERT_TRUE(r.commit.empty());
        ASSERT_EQ(r.preedit, snapshots[i - 1]);
      }
      ASSERT_FALSE(e.Backspace().consumed);
      std::string commit;
      Type(e, seq, &commit);
      ASSERT_TRUE(commit.empty());
      ASSERT_EQ(e.Flush().commit, ToUtf8(expected));
      ++typed;
    }
    EXPECT_EQ(typed, 357);
  }
}

TEST(EngineTest, OldHangulRulesHaveAReachablePrefixAndSingleStrokeSuffix) {
  const auto rules =
      ParseAutomaton(*BuiltinText(DataKind::kAutomaton, "sebeolsik-old"));
  ASSERT_TRUE(rules.ok()) << rules.status();
  for (const std::string_view id : {"dubeolsik-old", "sebeolsik-old"}) {
    const auto keys = JamoKeys(*Builtin(id));
    for (const Combine& rule : rules->combine()) {
      SCOPED_TRACE(absl::StrCat(id, " ", rule.a(), " + ", rule.b()));
      const auto a = ParseJamoSpec(rule.a());
      const auto b = ParseJamoSpec(rule.b());
      ASSERT_TRUE(a.ok());
      ASSERT_TRUE(b.ok());
      EXPECT_TRUE(keys.contains({a->role, a->jamo}));
      const auto suffix = keys.find({b->role, b->jamo});
      ASSERT_NE(suffix, keys.end());
      EXPECT_EQ(suffix->second.size(), 1u);
    }
  }
}

TEST(EngineTest, OldDubeolsikCommitsContinuousModernText) {
  Engine e(Builtin("dubeolsik-old"));
  std::string commit;
  EXPECT_TRUE(Type(e, U"dkssudgktpdy~", &commit).empty());
  EXPECT_EQ(commit, "안녕하세요");
}

TEST(EngineTest, OldHangulIntentionallyOverridesShiftedKeys) {
  Engine two(Builtin("dubeolsik"));
  Engine old_two(Builtin("dubeolsik-old"));
  constexpr struct {
    char32_t key;
    std::string_view modern;
    std::string_view old;
  } kTwoSet[] = {{U'K', "ㅏ", "ᅟᆞ"},
                 {U'S', "ㄴ", "ᅀᅠ"},
                 {U'D', "ㅇ", "ᅌᅠ"},
                 {U'G', "ㅎ", "ᅙᅠ"},
                 {U'V', "ㅍ", "ᄫᅠ"}};
  for (const auto& [key, modern, old] : kTwoSet) {
    EXPECT_EQ(Press(two, key).preedit, modern) << U8(key);
    EXPECT_EQ(Press(old_two, key).preedit, old) << U8(key);
    two.Reset();
    old_two.Reset();
  }
  Engine three(Builtin("sebeolsik-final"));
  Engine old_three(Builtin("sebeolsik-old"));
  constexpr struct {
    char32_t key;
    std::string_view modern;
    std::string_view old;
  } kThreeSet[] = {{U'?', "!", "ᅟᆞ"},
                   {U'N', "-", "ᅀᅠ"},
                   {U'J', "1", "ᅌᅠ"},
                   {U'M', "\"", "ᅙᅠ"},
                   {U':', "4", "ᄫᅠ"},
                   {U'&', "“", "ᅟᅠᇫ"},
                   {U'*', "”", "ᅟᅠᇰ"},
                   {U'(', "'", "ᅟᅠᇹ"},
                   {U')', "~", "ᅟᅠᇦ"},
                   {U'>', ".", "ᅔᅠ"}};
  for (const auto& [key, modern, old] : kThreeSet) {
    EXPECT_EQ(Press(three, key).commit, modern) << U8(key);
    EXPECT_EQ(Press(old_three, key).preedit, old) << U8(key);
    old_three.Reset();
  }
}

// ---------------------------------------------------------------------------
// Random key sequences: no crash, valid UTF-8 / Unicode, bounded preedit, and
// Backspace always gets back to empty.

// Include unset fields to exercise inheritance of the automaton defaults.
Options RandomOptions(std::mt19937& gen) {
  Options o;
  auto coin = [&] { return gen() % 2 == 0; };
  if (coin()) o.set_order(coin() ? Options::FILL : Options::STRICT);
  if (coin()) o.set_move_final(coin());
  if (coin()) o.set_isolated_jamo(coin() ? Options::CONJOINING : Options::COMPAT);
  if (coin()) o.set_tense_by_double_stroke(coin());
  if (coin()) o.set_compound_final_by_strokes(coin());
  if (coin()) o.set_compound_vowel_by_strokes(coin());
  if (coin()) o.set_non_choseong_combine(coin());
  if (coin()) o.set_lone_vowel_takes_final(coin());
  if (coin()) o.set_backspace_by_syllable(coin());
  if (coin()) {
    o.set_commit_isolated_jamo(coin() ? Options::CONJOINING : Options::COMPAT);
  }
  return o;
}

bool IsSyllablePreedit(std::u32string_view text, bool allow_compat) {
  if (text.empty()) return true;
  const bool tone = text.back() == 0x302E || text.back() == 0x302F;
  if (tone) text.remove_suffix(1);
  if (text.size() == 1) {
    const char32_t c = text.front();
    return (c >= kSBase && c < kSBase + kSCount) ||
           (!tone && allow_compat &&
            (CompatToRole(c, Role::kL) != 0 || CompatToRole(c, Role::kV) != 0 ||
             CompatToRole(c, Role::kT) != 0));
  }
  return (text.size() == 2 || text.size() == 3) &&
         RoleOf(text[0]) == Role::kL && RoleOf(text[1]) == Role::kV &&
         (text.size() == 2 || RoleOf(text[2]) == Role::kT) &&
         !ComposeSyllable(text[0], text[1], text.size() == 3 ? text[2] : 0);
}

bool IsSyllableCommit(std::u32string_view text, const Options& options) {
  auto policy = options.commit_isolated_jamo();
  if (policy == Options::ISOLATED_JAMO_UNSPECIFIED) {
    policy = options.isolated_jamo();
  }
  if (text.size() == 5) {
    // A missing medial between L and T renders as two filled units.
    return RoleOf(text[0]) == Role::kL && text[0] != kLFiller &&
           text[1] == kVFiller && text[2] == kLFiller && text[3] == kVFiller &&
           RoleOf(text[4]) == Role::kT;
  }
  if (text == std::u32string_view(U"\u115F\u1160") ||
      (text.size() == 3 && text[1] == kVFiller && RoleOf(text[2]) == Role::kT &&
       text[0] != kLFiller)) {
    return false;
  }
  return IsSyllablePreedit(text, policy != Options::CONJOINING);
}

bool IsModernSyllable(std::u32string_view text) {
  return text.size() == 1 && text.front() >= kSBase &&
         text.front() < kSBase + kSCount;
}

TEST(EngineTest, RandomSequences) {
  constexpr unsigned kSeed = 0x48414E47;
  for (const auto& layout : AllLayouts()) {
    SCOPED_TRACE(layout->id + " / " + layout->automaton_id);
    std::mt19937 gen(kSeed);
    std::vector<KeyStroke> pool;  // every key, mapped or not, both layers
    for (char32_t c = 0x20; c < 0x7F; ++c) pool.push_back(*FromUsChar(c));
    for (const char* code : {"IntlRo", "IntlYen", "Lang1", "NonConvert"}) {
      pool.push_back({code, 0});
      pool.push_back({code, kShift});
    }
    pool.push_back({"NoSuchKey", 0});
    for (int run = 0; run < 512; ++run) {
      const Options options = RandomOptions(gen);
      Engine e(layout, options);
      SCOPED_TRACE(absl::StrCat("seed=", kSeed, " run=", run, " ",
                                options.ShortDebugString()));
      constexpr int kLength = 128;
      for (int i = 0; i < kLength; ++i) {
        const int what = gen() % 20;
        KeyStroke key = pool[gen() % pool.size()];
        key.is_repeat = gen() % 8 == 0;
        SCOPED_TRACE(absl::StrCat("step=", i, " op=", what, " ", KeyName(key),
                                  " repeat=", key.is_repeat));
        const std::string before = e.Preedit();
        Result r;
        if (what == 0) {
          r = e.Backspace();
        } else if (what == 1) {
          r = e.Flush();
        } else if (what == 2) {
          r = e.DeleteSyllable();
        } else {
          r = e.ProcessKey(key);
        }
        if (what == 0) {
          ASSERT_TRUE(r.commit.empty());
          ASSERT_EQ(r.consumed, !before.empty());
          if (e.options().backspace_by_syllable()) {
            ASSERT_TRUE(r.preedit.empty());
          }
        }
        const auto commit = DecodeUtf8(r.commit);
        ASSERT_TRUE(commit);
        if (what == 1) {
          const auto previous = DecodeUtf8(before);
          ASSERT_TRUE(previous);
          if (IsModernSyllable(*previous)) ASSERT_EQ(r.commit, before);
          ASSERT_TRUE(IsSyllableCommit(*commit, e.options())) << r.commit;
          ASSERT_TRUE(r.preedit.empty());
          ASSERT_FALSE(e.IsComposing());
        }
        const auto preedit = DecodeUtf8(r.preedit);
        ASSERT_TRUE(preedit);
        ASSERT_TRUE(IsSyllablePreedit(
            *preedit, e.options().isolated_jamo() != Options::CONJOINING))
            << r.preedit;
        ASSERT_EQ(r.preedit, e.Preedit());
        if (what >= 3 && r.consumed && r.commit.empty() && e.IsComposing() &&
            !e.options().backspace_by_syllable()) {
          const auto previous = DecodeUtf8(before);
          ASSERT_TRUE(previous);
          // A completed modern syllable cannot have flushed silently.
          if (previous->empty() || IsModernSyllable(*previous)) {
            Engine snapshot = e;
            const Result undone = snapshot.Backspace();
            ASSERT_TRUE(undone.consumed);
            ASSERT_TRUE(undone.commit.empty());
            ASSERT_EQ(undone.preedit, before);
          }
        }
      }
      // One Backspace per input step is enough to clear the remaining state.
      // The test runner bounds total time, including calls that never return.
      for (int i = 0; i < kLength && e.IsComposing(); ++i) {
        const Result r = e.Backspace();
        ASSERT_TRUE(r.consumed);
        ASSERT_EQ(r.commit, "");
      }
      ASSERT_FALSE(e.IsComposing());
      ASSERT_EQ(e.Preedit(), "");
      ASSERT_FALSE(e.Backspace().consumed);
    }
  }
}

}  // namespace
}  // namespace mozc::hangul
