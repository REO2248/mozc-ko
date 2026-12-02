// Copyright 2026, mozc-ko contributors.
// SPDX-License-Identifier: BSD-3-Clause

#include "ko_typo/corrector.h"

#include <map>
#include <memory>
#include <set>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "hangul/engine.h"
#include "hangul/keycode.h"
#include "hangul/layout.h"
#include "hangul/layout.pb.h"
#include "ko_typo/edits.h"
#include "ko_typo/replay.h"
#include "testing/gunit.h"

namespace mozc::ko_typo {
namespace {

using hangul::KeyStroke;
using internal::Edit;

std::vector<KeyStroke> Keys(std::string_view us) {
  std::vector<KeyStroke> keys;
  for (unsigned char c : us) keys.push_back(hangul::FromUsChar(c).value());
  return keys;
}

std::string Us(std::span<const KeyStroke> keys) {
  std::string us;
  for (auto key : keys) us.push_back(hangul::UsChar(key).value());
  return us;
}

TEST(KeyboardEditsTest, ModelsFiveSingleKeyErrors) {
  const auto layout = hangul::LoadBuiltinLayout("dubeolsik").value();
  const internal::KeyboardEdits edits(*layout);
  std::map<Edit, std::set<std::string>> seen;
  EXPECT_TRUE(
      edits.Visit(Keys("rk"), [&](const auto edited, Edit edit, size_t) {
        EXPECT_TRUE(seen[edit].insert(Us(edited)).second);
        return true;
      }));
  EXPECT_TRUE(seen[Edit::kSubstitute].contains("tk"));  // Same row.
  EXPECT_TRUE(seen[Edit::kSubstitute].contains("dk"));  // Staggered next row.
  EXPECT_FALSE(seen[Edit::kSubstitute].contains("zk"));
  EXPECT_TRUE(seen[Edit::kInsert].contains("rks"));
  EXPECT_TRUE(seen[Edit::kInsert].contains("ark"));
  EXPECT_TRUE(seen[Edit::kDelete].contains("k"));
  EXPECT_TRUE(seen[Edit::kDelete].contains("r"));
  EXPECT_TRUE(seen[Edit::kTranspose].contains("kr"));
  EXPECT_TRUE(seen[Edit::kShift].contains("Rk"));

  int visits = 0;
  EXPECT_FALSE(edits.Visit(Keys("rk"), [&](auto, Edit, size_t) {
    ++visits;
    return false;
  }));
  EXPECT_EQ(visits, 1);
}

TEST(KeyboardEditsTest, Uses390NumberAndPunctuationKeys) {
  const auto layout = hangul::LoadBuiltinLayout("sebeolsik-390").value();
  const internal::KeyboardEdits edits(*layout);
  std::map<Edit, std::set<std::string>> seen;
  edits.Visit(Keys("k;4"), [&](const auto edited, Edit edit, size_t) {
    seen[edit].insert(Us(edited));
    return true;
  });
  EXPECT_TRUE(seen[Edit::kSubstitute].contains("kl4"));
  EXPECT_TRUE(seen[Edit::kSubstitute].contains("k;5"));
  EXPECT_FALSE(seen[Edit::kShift].contains("k:4"));  // No Hangul output.
  EXPECT_TRUE(seen[Edit::kInsert].contains("k;41"));
}

TEST(CorrectorTest, ReplaysFinalMigration390RolesAndOptions) {
  const auto dubeolsik = hangul::LoadBuiltinLayout("dubeolsik").value();
  hangul::Engine two(dubeolsik);
  EXPECT_EQ(internal::Replay(two, Keys("rksk")), "가나");
  hangul::Options options;
  options.set_move_final(false);
  const auto vocab = Vocabulary::FromTsv("가나\t5\n간\t6\n");
  ASSERT_NE(vocab, nullptr);
  const Corrector default_corrector(dubeolsik, vocab);
  const Corrector different_options(dubeolsik, vocab, options);
  EXPECT_TRUE(default_corrector.Suggest(Keys("rksk")).empty());
  two.SetOptions(options);
  EXPECT_EQ(internal::Replay(two, Keys("rksk")), "간ㅏ");
  const auto with_options = different_options.Suggest(Keys("rksk"));
  ASSERT_EQ(with_options.size(), 1);
  EXPECT_EQ(with_options.front().word, "간");

  const auto sebeolsik = hangul::LoadBuiltinLayout("sebeolsik-390").value();
  hangul::Engine three(sebeolsik);
  EXPECT_EQ(internal::Replay(three, Keys("mfsjea")), "한영");
  const Corrector three_corrector(sebeolsik, Vocabulary::FromTsv("한글\t8\n"));
  const auto candidates = three_corrector.Suggest(Keys("mfskgw7"));
  ASSERT_FALSE(candidates.empty());
  EXPECT_EQ(candidates.front().word, "한글");
}

TEST(CorrectorTest, RanksByFrequencyAndEditCostAndLimitsOutput) {
  const auto layout = hangul::LoadBuiltinLayout("dubeolsik").value();
  const auto vocabulary = Vocabulary::FromTsv("가\t8\n까\t8\n다\t2\n각\t32\n");
  ASSERT_NE(vocabulary, nullptr);
  const Corrector corrector(layout, vocabulary);
  const auto ranked = corrector.Suggest(Keys("zrk"), 10);  // ㅋ가
  ASSERT_FALSE(ranked.empty());
  EXPECT_EQ(ranked.front().word, "가");
  EXPECT_EQ(ranked.front().frequency, 8);
  EXPECT_EQ(ranked.front().edit_cost, internal::Cost(Edit::kDelete));

  const Corrector compare(layout, Vocabulary::FromTsv("까\t8\n차\t8\n"));
  const auto tied = compare.Suggest(Keys("wk"));
  // Substitution preserves Shift, and never substitutes a distant key.
  EXPECT_TRUE(tied.empty());
  const Corrector by_cost(layout,
                          Vocabulary::FromTsv("까\t8\n다\t8\n각\t32\n"));
  const auto candidates = by_cost.Suggest(Keys("rk"), 10);
  ASSERT_EQ(candidates.size(), 3);
  EXPECT_EQ(candidates[0].word, "각");
  EXPECT_EQ(candidates[1].word, "까");
  EXPECT_EQ(candidates[2].word, "다");
  EXPECT_GT(candidates[0].score, candidates[1].score);
  EXPECT_GT(candidates[1].score, candidates[2].score);
  EXPECT_EQ(by_cost.Suggest(Keys("rk"), 1).size(), 1);
  EXPECT_TRUE(by_cost.Suggest(Keys("rk"), 0).empty());
}

TEST(CorrectorTest, FrequentInputNeverProducesSuggestions) {
  const auto layout = hangul::LoadBuiltinLayout("dubeolsik").value();
  const Corrector frequent(layout, Vocabulary::FromTsv("가\t5\n까\t100\n"));
  EXPECT_TRUE(frequent.Suggest(Keys("rk")).empty());
  const Corrector uncommon(layout, Vocabulary::FromTsv("가\t1\n까\t100\n"));
  const auto candidates = uncommon.Suggest(Keys("rk"));
  ASSERT_EQ(candidates.size(), 1);
  EXPECT_EQ(candidates.front().word, "까");
  const Corrector weak_evidence(layout, Vocabulary::FromTsv("가\t3\n까\t4\n"));
  EXPECT_TRUE(weak_evidence.Suggest(Keys("rk")).empty());
  EXPECT_TRUE(uncommon.Suggest(Keys("r k")).empty());
  EXPECT_TRUE(uncommon.Suggest({}).empty());
  EXPECT_TRUE(uncommon.Suggest(Keys(std::string(33, 'r'))).empty());
}

TEST(CorrectorTest, BreaksScoreTiesByWord) {
  const auto layout = hangul::LoadBuiltinLayout("dubeolsik").value();
  const Corrector corrector(layout, Vocabulary::FromTsv("다\t4\n라\t4\n"));
  const auto candidates = corrector.Suggest(Keys("rk"));
  ASSERT_EQ(candidates.size(), 2);
  EXPECT_EQ(candidates[0].score, candidates[1].score);
  EXPECT_EQ(candidates[0].word, "다");
  EXPECT_EQ(candidates[1].word, "라");
}

TEST(CorrectorTest, RecoversAnUnmappedShiftSlip) {
  const auto layout = hangul::LoadBuiltinLayout("sebeolsik-390").value();
  const Corrector corrector(layout, Vocabulary::FromTsv("하\t8\n"));
  const auto candidates = corrector.Suggest(Keys("Mf"));
  ASSERT_EQ(candidates.size(), 1);
  EXPECT_EQ(candidates.front().word, "하");
  EXPECT_EQ(candidates.front().edit_cost, internal::Cost(Edit::kShift));
}

TEST(CorrectorTest, RecoversAllFiveEditsThroughComposition) {
  const auto layout = hangul::LoadBuiltinLayout("dubeolsik").value();
  const Corrector corrector(layout, Vocabulary::FromTsv("한글\t8\n"));
  for (const std::string_view typo :
       {"hksrmf", "ksrmf", "ggksrmf", "kgsrmf", "gksRmf"}) {
    SCOPED_TRACE(typo);
    const auto candidates = corrector.Suggest(Keys(typo));
    ASSERT_EQ(candidates.size(), 1);
    EXPECT_EQ(candidates.front().word, "한글");
  }
}

TEST(VocabularyTest, RejectsInvalidData) {
  const auto vocabulary = Vocabulary::FromTsv("# CC0\r\n가\t3\r\n");
  ASSERT_NE(vocabulary, nullptr);
  EXPECT_EQ(vocabulary->Frequency("가"), 3);
  EXPECT_EQ(vocabulary->Frequency("나"), 0);
  EXPECT_EQ(Vocabulary::FromTsv("가\t1\n가\t2\n"), nullptr);
  EXPECT_EQ(Vocabulary::FromTsv("가\t4294967296\n"), nullptr);
  EXPECT_EQ(Vocabulary::FromTsv("가\t0\n"), nullptr);
  EXPECT_EQ(Vocabulary::FromTsv("가\t1\n"), nullptr);
}

}  // namespace
}  // namespace mozc::ko_typo
