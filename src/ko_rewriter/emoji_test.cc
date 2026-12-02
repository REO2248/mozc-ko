// SPDX-License-Identifier: BSD-3-Clause
#include "ko_rewriter/emoji.h"

#include <algorithm>
#include <fstream>
#include <map>
#include <memory>
#include <set>
#include <sstream>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "gtest/gtest.h"
#include "ko_rewriter/nfc.h"
#include "rules_cc/cc/runfiles/runfiles.h"

namespace mozc::ko_rewriter {
namespace {

TEST(EmojiTest, KoreanKeywordsAndNames) {
  const auto apple = LookupEmoji("사과");
  EXPECT_NE(std::ranges::find(apple, "🍎", &EmojiCandidate::value),
            apple.end());
  const auto dog = LookupEmoji("강아지");
  EXPECT_NE(std::ranges::find(dog, "🐶", &EmojiCandidate::value), dog.end());
  const auto named = LookupEmoji("빨간 사과", EmojiMatch::kExact, 1);
  ASSERT_EQ(named.size(), 1);
  EXPECT_EQ(named.front().value, "🍎");
  EXPECT_EQ(named.front().name, "빨간 사과");
  const auto laughing = LookupEmoji("ㅎㅎ");
  EXPECT_NE(std::ranges::find(laughing, "😄", &EmojiCandidate::value),
            laughing.end());
}

TEST(EmojiTest, CanonicallyEquivalentKeywords) {
  const auto exact = LookupEmoji("사과");
  ASSERT_FALSE(exact.empty());
  const auto decomposed = LookupEmoji("사과");
  const auto mixed = LookupEmoji("사과");
  ASSERT_EQ(decomposed.size(), exact.size());
  ASSERT_EQ(mixed.size(), exact.size());
  for (size_t i = 0; i < exact.size(); ++i) {
    EXPECT_EQ(decomposed[i].value, exact[i].value);
    EXPECT_EQ(decomposed[i].name, exact[i].name);
    EXPECT_EQ(mixed[i].value, exact[i].value);
  }
  const auto prefix = LookupEmoji("빨간 사", EmojiMatch::kIncludePrefix);
  EXPECT_NE(std::ranges::find(prefix, "🍎", &EmojiCandidate::value),
            prefix.end());
  const auto palette = LookupEmoticons("표정");
  ASSERT_EQ(palette.size(), 6);
  EXPECT_EQ(palette.front().value, "(^_^)");
}

TEST(EmojiTest, NfcCanonicalOrderAndCompositionExclusions) {
  EXPECT_EQ(internal::NormalizeNfc("D\u0307\u0323"), "\u1E0C\u0307");
  EXPECT_EQ(internal::NormalizeNfc("\u212B"), "\u00C5");
  EXPECT_EQ(internal::NormalizeNfc("\u0958"), "\u0915\u093C");
  EXPECT_EQ(internal::NormalizeNfc("ㄱㅏＡ"), "ㄱㅏＡ");
  EXPECT_FALSE(internal::NormalizeNfc("\xC0\xAF"));
}

TEST(EmojiTest, FullPresentationAndComposedSequences) {
  const auto heart = LookupEmoji("빨간색 하트", EmojiMatch::kExact, 1);
  ASSERT_EQ(heart.size(), 1);
  EXPECT_EQ(heart.front().value, "❤️");
  const auto firefighter = LookupEmoji("불 난 하트", EmojiMatch::kExact, 1);
  ASSERT_EQ(firefighter.size(), 1);
  EXPECT_EQ(firefighter.front().value, "❤️‍🔥");
  const auto technologist =
      LookupEmoji("여자 기술 전문가: 갈색 피부", EmojiMatch::kExact, 1);
  ASSERT_EQ(technologist.size(), 1);
  EXPECT_EQ(technologist.front().value, "👩🏽‍💻");
  const auto keycap = LookupEmoji("키 캡: #", EmojiMatch::kExact, 1);
  ASSERT_EQ(keycap.size(), 1);
  EXPECT_EQ(keycap.front().value, "#️⃣");
}

TEST(EmojiTest, ExactBeforePrefixAndUniqueLimitedResults) {
  EXPECT_TRUE(LookupEmoji("빨간 사").empty());
  const auto partial = LookupEmoji("빨간 사", EmojiMatch::kIncludePrefix);
  EXPECT_NE(std::ranges::find(partial, "🍎", &EmojiCandidate::value),
            partial.end());
  const auto name = LookupEmoji("빨간 사과", EmojiMatch::kIncludePrefix);
  ASSERT_FALSE(name.empty());
  EXPECT_EQ(name.front().value, "🍎");
  const auto exact = LookupEmoji("사과");
  const auto prefixed = LookupEmoji("사과", EmojiMatch::kIncludePrefix);
  ASSERT_GE(prefixed.size(), exact.size());
  for (size_t i = 0; i < exact.size(); ++i) {
    EXPECT_EQ(prefixed[i].value, exact[i].value);
  }
  std::set<std::string_view> glyphs;
  for (const auto& candidate : prefixed) {
    EXPECT_TRUE(glyphs.insert(candidate.value).second);
  }
  EXPECT_EQ(LookupEmoji("하얀 피부").size(), 32);
  EXPECT_EQ(LookupEmoji("하얀 피부", EmojiMatch::kExact, 999).size(), 64);
  EXPECT_EQ(LookupEmoji("하얀 피부", EmojiMatch::kIncludePrefix, 1).size(), 1);
}

TEST(EmojiTest, EverySnapshotKeywordMatchesInOrder) {
  using ::rules_cc::cc::runfiles::Runfiles;
  std::string error;
  const std::unique_ptr<Runfiles> runfiles(Runfiles::CreateForTest(&error));
  ASSERT_TRUE(runfiles) << error;
  std::ifstream input(
      runfiles->Rlocation("_main/ko_rewriter/data/emoji-ko-48.tsv"));
  ASSERT_TRUE(input);
  struct Row {
    std::string glyph;
    std::string name;
  };
  std::vector<Row> rows;
  std::map<std::string, std::vector<size_t>> matches;
  std::string line;
  while (std::getline(input, line)) {
    if (line.starts_with("# ")) {
      continue;
    }
    std::istringstream fields(line);
    std::string glyph;
    std::string name;
    ASSERT_TRUE(std::getline(fields, glyph, '\t'));
    ASSERT_TRUE(std::getline(fields, name, '\t'));
    std::set<std::string> keys{name};
    std::string keyword;
    while (std::getline(fields, keyword, '\t')) {
      keys.insert(keyword);
    }
    for (const auto& key : keys) {
      matches[key].push_back(rows.size());
    }
    rows.push_back({std::move(glyph), std::move(name)});
  }
  ASSERT_EQ(rows.size(), 3944);
  ASSERT_EQ(matches.size(), 7923);
  for (auto& [keyword, expected] : matches) {
    std::ranges::stable_partition(
        expected, [&](size_t i) { return rows[i].name == keyword; });
    const auto candidates = LookupEmoji(keyword, EmojiMatch::kExact, 64);
    ASSERT_EQ(candidates.size(), std::min<size_t>(expected.size(), 64))
        << keyword;
    for (size_t i = 0; i < candidates.size(); ++i) {
      EXPECT_EQ(candidates[i].value, rows[expected[i]].glyph) << keyword;
      EXPECT_EQ(candidates[i].name, rows[expected[i]].name) << keyword;
    }
  }
}

TEST(EmojiTest, EmoticonNamesAndPalette) {
  const auto palette = LookupEmoticons("표정");
  const auto alias = LookupEmoticons("얼굴문자");
  ASSERT_EQ(palette.size(), 6);
  ASSERT_EQ(alias.size(), palette.size());
  for (size_t i = 0; i < palette.size(); ++i) {
    const auto named = LookupEmoticons(palette[i].name);
    ASSERT_EQ(named.size(), 1);
    EXPECT_EQ(named.front().value, palette[i].value);
    EXPECT_EQ(alias[i].value, palette[i].value);
  }
  EXPECT_EQ(LookupEmoticons("미소").front().value, "(^_^)");
  EXPECT_EQ(LookupEmoticons("표정", 2).size(), 2);
}

TEST(EmojiTest, InvalidOrEmptyQueriesAndZeroLimit) {
  for (const std::string query :
       {std::string(), std::string("   "), std::string(129, 'a'),
        std::string("미존재#"), std::string("ㅠㅠㅠㅠ"), std::string("\xff")}) {
    EXPECT_TRUE(LookupEmoji(query, EmojiMatch::kIncludePrefix).empty())
        << query;
    EXPECT_TRUE(LookupEmoticons(query).empty()) << query;
  }
  EXPECT_TRUE(LookupEmoji("사과", EmojiMatch::kIncludePrefix, 0).empty());
  EXPECT_TRUE(LookupEmoticons("표정", 0).empty());
}

}  // namespace
}  // namespace mozc::ko_rewriter
