// Copyright 2026, the mozc-ko Authors.
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#include "ko_morph/segmenter.h"

#include <fstream>
#include <iterator>
#include <memory>
#include <string>
#include <string_view>
#include <utility>

#include "gtest/gtest.h"
#include "rules_cc/cc/runfiles/runfiles.h"

namespace mozc::ko_morph {
namespace {

using rules_cc::cc::runfiles::Runfiles;

const char* fixture_path;
const char* production_path;

std::string ReadModel(const char* path) {
  const std::unique_ptr<Runfiles> runfiles(Runfiles::CreateForTest());
  if (!runfiles) return {};
  std::ifstream input(runfiles->Rlocation(path), std::ios::binary);
  return {std::istreambuf_iterator<char>(input),
          std::istreambuf_iterator<char>()};
}

std::string ReadFixture() { return ReadModel(fixture_path); }

TEST(SegmenterTest, HanjaNounWithLocativeParticle) {
  const auto model = Segmenter::Load(ReadFixture());
  ASSERT_TRUE(model);
  const auto result = model->Analyze("학교에서").morphemes;
  ASSERT_EQ(result.size(), 2);
  EXPECT_EQ(result[0].lemma, "학교");
  EXPECT_EQ(result[0].pos, Pos::NNG);
  EXPECT_TRUE(result[0].hanja_noun);
  EXPECT_EQ(result[0].begin, 0);
  EXPECT_EQ(result[0].end, 6);
  EXPECT_EQ(result[1].lemma, "에서");
  EXPECT_EQ(result[1].pos, Pos::JKB);
  EXPECT_FALSE(result[1].hanja_noun);
  EXPECT_EQ(result[1].begin, 6);
  EXPECT_EQ(result[1].end, 12);
}

TEST(SegmenterTest, CodaChoosesValidParticleAllomorph) {
  const auto model = Segmenter::Load(ReadFixture());
  ASSERT_TRUE(model);
  for (const char* word : {"집으로", "길로", "학교로"}) {
    const auto result = model->Analyze(word).morphemes;
    ASSERT_EQ(result.size(), 2) << word;
    EXPECT_EQ(result.back().pos, Pos::JKB) << word;
  }
  for (const char* word : {"집로", "길으로", "학교으로"}) {
    const auto result = model->Analyze(word).morphemes;
    ASSERT_FALSE(result.empty()) << word;
    // A shorter suffix such as 로 can still follow the unknown prefix
    // 집으/길으.
    EXPECT_EQ(result.front().pos, Pos::UNK) << word;
  }
}

TEST(SegmenterTest, IrregularAndFusedFormsOwnOneRange) {
  const auto model = Segmenter::Load(ReadFixture());
  ASSERT_TRUE(model);
  for (const auto& [word, lemma] : {std::pair{"걸어", "걷"},
                                    {"도와", "돕"},
                                    {"몰라", "모르"},
                                    {"지어", "짓"},
                                    {"써", "쓰"},
                                    {"파래", "파랗"}}) {
    const auto result = model->Analyze(word).morphemes;
    ASSERT_EQ(result.size(), 2) << word;
    EXPECT_EQ(result.front().lemma, lemma);
    EXPECT_EQ(result.front().begin, 0);
    EXPECT_EQ(result.back().begin, 0);
    EXPECT_EQ(result.front().end, std::string_view(word).size());
    EXPECT_EQ(result.back().end, result.front().end);
    EXPECT_FALSE(result.front().hanja_noun);
  }
  const auto result = model->Analyze("갔다.").morphemes;
  ASSERT_EQ(result.size(), 4);
  EXPECT_EQ(result[0].lemma, "가");
  EXPECT_EQ(result[1].pos, Pos::EP);
  EXPECT_EQ(result[2].begin, 3);
  EXPECT_EQ(result[3].pos, Pos::SF);
  EXPECT_EQ(result[3].begin, 6);
}

TEST(SegmenterTest, UnknownAndInvalidInput) {
  const auto model = Segmenter::Load(ReadFixture());
  ASSERT_TRUE(model);
  const auto result = model->Analyze("🦫").morphemes;
  ASSERT_EQ(result.size(), 1);
  EXPECT_EQ(result.front().lemma, "🦫");
  EXPECT_EQ(result.front().end, 4);
  EXPECT_EQ(result.front().pos, Pos::UNK);
  EXPECT_FALSE(result.front().hanja_noun);
  EXPECT_TRUE(model->Analyze("").morphemes.empty());
  EXPECT_TRUE(model->Analyze("도와 주세요").morphemes.empty());
  EXPECT_TRUE(model->Analyze("\xED\xA0\x80").morphemes.empty());
  EXPECT_TRUE(model->Analyze(std::string(256, 'a')).morphemes.empty());
}

TEST(SegmenterTest, UnknownPrefixRetainsKnownParticle) {
  const auto model = Segmenter::Load(ReadFixture());
  ASSERT_TRUE(model);
  const auto result = model->Analyze("한글로").morphemes;
  ASSERT_EQ(result.size(), 2);
  EXPECT_EQ(result[0].lemma, "한글");
  EXPECT_EQ(result[0].pos, Pos::UNK);
  EXPECT_FALSE(result[0].hanja_noun);
  EXPECT_EQ(result[1].lemma, "로");
  EXPECT_EQ(result[1].pos, Pos::JKB);
}

TEST(SegmenterTest, ProductionModelKeepsBothReadingsOfIl) {
  const auto model = Segmenter::Load(ReadModel(production_path));
  ASSERT_TRUE(model);
  const Analysis analysis = model->Analyze("일부터");
  ASSERT_EQ(analysis.morphemes.size(), 2);
  EXPECT_EQ(analysis.morphemes[0].lemma, "일");
  EXPECT_FALSE(analysis.morphemes[0].hanja_noun);
  EXPECT_EQ(analysis.morphemes[1].lemma, "부터");
  EXPECT_EQ(analysis.morphemes[1].pos, Pos::JX);

  ASSERT_EQ(analysis.ambiguous_hanja.size(), 1);
  const auto& readings = analysis.ambiguous_hanja.front().readings;
  ASSERT_EQ(readings.size(), 2);
  bool work = false;
  bool date = false;
  for (const auto& reading : readings) {
    ASSERT_EQ(reading.size(), 1);
    EXPECT_EQ(reading[0].lemma, "일");
    EXPECT_EQ(reading[0].begin, 0);
    EXPECT_EQ(reading[0].end, 3);
    work |= reading[0].pos == Pos::NNG && !reading[0].hanja_noun;
    date |= reading[0].pos == Pos::NNB && reading[0].hanja_noun;
  }
  EXPECT_TRUE(work);
  EXPECT_TRUE(date);
}

TEST(SegmenterTest, ProductionModelPreservesMixedWordByteRanges) {
  const auto model = Segmenter::Load(ReadModel(production_path));
  ASSERT_TRUE(model);
  for (const std::string word : {"회사에서🙂", "ABC회사에서", "ABC회사에서🙂"}) {
    const Analysis analysis = model->Analyze(word);
    const bool has_prefix = word.starts_with("ABC");
    const bool has_suffix = word.ends_with("🙂");
    ASSERT_EQ(analysis.morphemes.size(), 2 + has_prefix + has_suffix) << word;
    const Morpheme& noun = analysis.morphemes[has_prefix];
    const Morpheme& particle = analysis.morphemes[has_prefix + 1];
    const size_t start = has_prefix ? 3 : 0;
    EXPECT_EQ(noun.lemma, "회사");
    EXPECT_TRUE(noun.hanja_noun);
    EXPECT_EQ(noun.begin, start);
    EXPECT_EQ(noun.end, start + 6);
    EXPECT_EQ(particle.lemma, "에서");
    EXPECT_EQ(particle.begin, start + 6);
    EXPECT_EQ(particle.end, start + 12);
    if (has_prefix) {
      const auto& prefix = analysis.morphemes.front();
      EXPECT_EQ(prefix.pos, Pos::UNK);
      EXPECT_EQ(prefix.lemma, "ABC");
      EXPECT_EQ(prefix.begin, 0);
      EXPECT_EQ(prefix.end, 3);
    }
    if (has_suffix) {
      const auto& suffix = analysis.morphemes.back();
      EXPECT_EQ(suffix.pos, Pos::UNK);
      EXPECT_EQ(suffix.lemma, "🙂");
      EXPECT_EQ(suffix.begin, start + 12);
      EXPECT_EQ(suffix.end, word.size());
    }
  }
}

TEST(SegmenterTest, FallbackRequiresACompleteNominalSuffix) {
  const auto model = Segmenter::Load(ReadModel(production_path));
  ASSERT_TRUE(model);
  const auto copula = model->AnalyzeHanjaNounPrefix("생활이라면");
  ASSERT_TRUE(copula);
  EXPECT_EQ(copula->lemma, "생활");
  EXPECT_EQ(copula->begin, 0);
  EXPECT_EQ(copula->end, std::string_view("생활").size());
  const auto plural = model->AnalyzeHanjaNounPrefix("학생들에게");
  ASSERT_TRUE(plural);
  EXPECT_EQ(plural->lemma, "학생");
  EXPECT_FALSE(model->AnalyzeHanjaNounPrefix("생활이똠"));
  EXPECT_FALSE(model->AnalyzeHanjaNounPrefix("생활겠다"));
  EXPECT_FALSE(model->AnalyzeHanjaNounPrefix("일부터"));
}

TEST(SegmenterTest, CanRecoverACompletePredicateAnalysis) {
  const auto model = Segmenter::Load(ReadModel(production_path));
  ASSERT_TRUE(model);
  for (const auto word : {"확인했다", "확인했어요"}) {
    const auto result = model->AnalyzeKnownWord(word);
    ASSERT_FALSE(result.morphemes.empty()) << word;
    EXPECT_EQ(result.morphemes.front().lemma, "확인");
    EXPECT_EQ(result.morphemes.front().pos, Pos::NNG);
  }
  EXPECT_TRUE(model->AnalyzeKnownWord("쀍했어요").morphemes.empty());
}

TEST(SegmenterTest, ViterbiUsesContextForAmbiguousSurface) {
  const auto model = Segmenter::Load(ReadFixture());
  ASSERT_TRUE(model);
  const auto nominal = model->Analyze("학교가").morphemes;
  const auto verbal = model->Analyze("가다.").morphemes;
  ASSERT_EQ(nominal.size(), 2);
  ASSERT_EQ(verbal.size(), 3);
  EXPECT_EQ(nominal[1].lemma, "가");
  EXPECT_EQ(verbal[0].lemma, "가");
  EXPECT_EQ(nominal[1].pos, Pos::JKS);
  EXPECT_EQ(verbal[0].pos, Pos::VV);
}

TEST(SegmenterTest, RejectsMalformedModel) {
  const std::string data = ReadFixture();
  ASSERT_TRUE(Segmenter::Load(data));
  for (size_t size = 0; size < data.size(); ++size) {
    EXPECT_FALSE(Segmenter::Load(std::string_view(data).substr(0, size)));
  }
  EXPECT_FALSE(Segmenter::Load(data + "x"));
  std::string corrupt = data;
  corrupt[0] = 'X';
  EXPECT_FALSE(Segmenter::Load(corrupt));
  corrupt = data;
  corrupt[4] = 0;
  EXPECT_FALSE(Segmenter::Load(corrupt));
}

}  // namespace
}  // namespace mozc::ko_morph

int main(int argc, char** argv) {
  if (argc < 3) return 2;
  mozc::ko_morph::fixture_path = argv[1];
  mozc::ko_morph::production_path = argv[2];
  // Consume the runfiles paths before passing remaining options to GoogleTest.
  argc -= 2;
  for (int i = 1; i <= argc; ++i) argv[i] = argv[i + 2];
  testing::InitGoogleTest(&argc, argv);
  return RUN_ALL_TESTS();
}
