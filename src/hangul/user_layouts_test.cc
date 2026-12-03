// Copyright 2026, mozc-ko contributors.
// SPDX-License-Identifier: BSD-3-Clause

#include "hangul/user_layouts.h"

#include <filesystem>
#include <fstream>
#include <random>
#include <string>
#include <string_view>

#ifndef _WIN32
#include <sys/stat.h>
#endif

#include "hangul/engine.h"
#include "hangul/keycode.h"
#include "testing/gmock.h"
#include "testing/gunit.h"
#include "testing/mozctest.h"

namespace mozc::hangul {
namespace {

using ::testing::HasSubstr;
using ::testing::IsEmpty;
using ::testing::UnorderedElementsAre;

constexpr std::string_view kExample = R"pb(
  id: "demo"
  name: "연습 자판"
  automaton: "demo"
  key { key: "KeyA" jamo: "Lㄱ" }
  key { key: "KeyS" jamo: "Vㅗ" }
  key { key: "KeyD" jamo: "Vㅏ" }
)pb";

class UserLayoutsTest : public ::testing::Test {
 protected:
  void Write(std::string_view file, std::string_view content) const {
    std::ofstream out(directory_ / file, std::ios::binary);
    out << content;
    ASSERT_TRUE(out.good());
  }

  const TempDirectory temp_ = testing::MakeTempDirectoryOrDie();
  const std::filesystem::path directory_ =
      std::filesystem::u8path(temp_.path());
};

TEST_F(UserLayoutsTest, DiscoversAndCompilesPair) {
  Write("keymap_demo.textproto", kExample);
  Write("automaton_demo.textproto", R"pb(
    id: "demo"
    combine { a: "Vㅗ" b: "Vㅏ" result: "Vㅘ" }
  )pb");

  const auto result = DiscoverUserLayouts(directory_);
  ASSERT_THAT(result.errors, IsEmpty());
  ASSERT_EQ(result.layouts.size(), 1);
  EXPECT_EQ(result.layouts.front()->name, "연습 자판");
  Engine engine(result.layouts.front());
  for (char c : std::string_view("asd")) {
    engine.ProcessKey(*FromUsChar(c));
  }
  EXPECT_EQ(engine.Preedit(), "과");
}

TEST_F(UserLayoutsTest, InvalidEntriesDoNotHideValidLayout) {
  Write("keymap_demo.textproto", kExample);
  Write("automaton_demo.textproto", R"pb(id: "demo" base: "dubeolsik")pb");
  Write("keymap_syntax.textproto", "no such field");
  Write("keymap_wrong.textproto", R"pb(id: "mismatch" name: "Wrong")pb");
  Write("automaton_dubeolsik.textproto", R"pb(id: "dubeolsik")pb");
  Write("keymap_size.textproto", std::string(65 * 1024, 'x'));
  std::filesystem::create_directory(directory_ / "keymap_directory.textproto");
  Write("keymap_loop.textproto", R"pb(id: "loop" name: "Loop" base: "loop")pb");
  Write("keymap_utf8.textproto", "\xff");
  Write("keymap_missing.textproto",
        R"pb(id: "missing" name: "Missing" automaton: "../missing")pb");
  Write("keymap_bad.textproto",
        R"pb(id: "bad" name: "Bad rule" automaton: "bad")pb");
  Write("automaton_bad.textproto",
        R"pb(id: "bad"
             combine { a: "Vㅏ" b: "Vㅏ" result: "Tㄱ" })pb");
  Write("readme.txt", "ignored");

  const auto result = DiscoverUserLayouts(directory_);
  ASSERT_EQ(result.layouts.size(), 1);
  EXPECT_EQ(result.layouts.front()->id, "demo");
  EXPECT_THAT(
      result.errors,
      UnorderedElementsAre(
          HasSubstr("keymap_syntax.textproto: line 1"),
          HasSubstr("keymap_wrong.textproto: id must match"),
          HasSubstr("automaton_dubeolsik.textproto: invalid or reserved"),
          HasSubstr(
              "keymap_size.textproto: read failed or file exceeds 64 KiB"),
          HasSubstr("keymap_directory.textproto: expected a regular file"),
          HasSubstr("base loop"),
          HasSubstr("keymap_utf8.textproto: expected UTF-8"),
          HasSubstr("unknown automaton \"../missing\""),
          HasSubstr("keymap_bad.textproto: automaton bad: combine"),
          HasSubstr("automaton_bad.textproto: automaton bad: combine")));
}

TEST_F(UserLayoutsTest, MissingDirectoryIsNormal) {
  const auto result = DiscoverUserLayouts(directory_ / "missing");
  EXPECT_THAT(result.layouts, IsEmpty());
  EXPECT_THAT(result.errors, IsEmpty());
}

TEST_F(UserLayoutsTest, ExistingSnapshotSurvivesLayoutReplacement) {
  Write("keymap_demo.textproto", kExample);
  Write("automaton_demo.textproto", R"pb(id: "demo")pb");
  const auto catalog = DiscoverUserLayouts(directory_);
  const auto snapshot = catalog.Find("demo");
  ASSERT_NE(snapshot, nullptr);

  const auto original = directory_ / "keymap_demo.textproto";
  std::filesystem::rename(original, directory_ / "original");
  Write("keymap_demo.textproto", R"pb(
    id: "demo" name: "Empty" automaton: "demo"
  )pb");
  const auto refreshed = DiscoverUserLayouts(directory_);
  EXPECT_EQ(refreshed.Find("demo"), nullptr);
  EXPECT_THAT(refreshed.errors,
              ::testing::ElementsAre(HasSubstr("no effective key mappings")));

  Engine engine(snapshot);
  engine.ProcessKey(*FromUsChar('a'));
  EXPECT_EQ(engine.Preedit(), "ㄱ");
}

#ifndef _WIN32
TEST_F(UserLayoutsTest, RefusesSymlinkAndFifoWithoutAWriter) {
  Write("original", kExample);
  Write("automaton_demo.textproto", R"pb(id: "demo")pb");
  std::filesystem::create_symlink(directory_ / "original",
                                  directory_ / "keymap_demo.textproto");
  ASSERT_EQ(mkfifo((directory_ / "keymap_pipe.textproto").c_str(), 0600), 0);
  const auto catalog = DiscoverUserLayouts(directory_);
  EXPECT_THAT(catalog.layouts, IsEmpty());
  EXPECT_THAT(catalog.errors,
              UnorderedElementsAre(
                  HasSubstr("keymap_demo.textproto: expected a regular file"),
                  HasSubstr("keymap_pipe.textproto: expected a regular file")));
}
#endif

TEST_F(UserLayoutsTest, SupportsUtf8BomAndRejectsExcessLayoutFiles) {
  Write("keymap_demo.textproto", "\xef\xbb\xbf" + std::string(kExample));
  Write("automaton_demo.textproto", R"pb(id: "demo")pb");
  EXPECT_EQ(DiscoverUserLayouts(directory_).layouts.size(), 1);
  for (int i = 0; i < 127; ++i) {
    Write("keymap_" + std::to_string(i) + ".textproto", "");
  }
  const auto result = DiscoverUserLayouts(directory_);
  EXPECT_THAT(result.layouts, IsEmpty());
  EXPECT_THAT(result.errors,
              ::testing::ElementsAre(HasSubstr("more than 128 layout files")));
}

TEST_F(UserLayoutsTest, MutatedKeymapsAndAutomataAreBounded) {
  constexpr std::string_view kAutomaton =
      R"pb(id: "demo"
           base: "sebeolsik"
           combine { a: "Vㅗ" b: "Vㅏ" result: "Vㅘ" when: "L" })pb";
  std::mt19937 random(0x1778);
  for (int i = 0; i < 256; ++i) {
    const bool mutate_keymap = i % 2 == 0;
    std::string content(mutate_keymap ? kExample : kAutomaton);
    content[random() % content.size()] = static_cast<char>(random() & 0xff);
    Write("keymap_demo.textproto",
          mutate_keymap ? std::string_view(content) : kExample);
    Write("automaton_demo.textproto",
          mutate_keymap ? kAutomaton : std::string_view(content));
    const auto result = DiscoverUserLayouts(directory_);
    ASSERT_LE(result.layouts.size(), 1);
    if (result.layouts.empty()) EXPECT_FALSE(result.errors.empty());
  }
}

}  // namespace
}  // namespace mozc::hangul
