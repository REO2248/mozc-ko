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

std::string ReadFixture() {
  const std::unique_ptr<Runfiles> runfiles(Runfiles::CreateForTest());
  if (!runfiles) return {};
  std::ifstream input(runfiles->Rlocation(fixture_path), std::ios::binary);
  return {std::istreambuf_iterator<char>(input),
          std::istreambuf_iterator<char>()};
}

TEST(SegmenterTest, HanjaNounWithLocativeParticle) {
  const auto model = Segmenter::Load(ReadFixture());
  ASSERT_TRUE(model);
  const auto result = model->Analyze("학교에서");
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
    const auto result = model->Analyze(word);
    ASSERT_EQ(result.size(), 2) << word;
    EXPECT_EQ(result.back().pos, Pos::JKB) << word;
  }
  for (const char* word : {"집로", "길으로", "학교으로"}) {
    const auto result = model->Analyze(word);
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
    const auto result = model->Analyze(word);
    ASSERT_EQ(result.size(), 2) << word;
    EXPECT_EQ(result.front().lemma, lemma);
    EXPECT_EQ(result.front().begin, 0);
    EXPECT_EQ(result.back().begin, 0);
    EXPECT_EQ(result.front().end, std::string_view(word).size());
    EXPECT_EQ(result.back().end, result.front().end);
    EXPECT_FALSE(result.front().hanja_noun);
  }
  const auto result = model->Analyze("갔다.");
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
  const auto result = model->Analyze("🦫");
  ASSERT_EQ(result.size(), 1);
  EXPECT_EQ(result.front().lemma, "🦫");
  EXPECT_EQ(result.front().end, 4);
  EXPECT_EQ(result.front().pos, Pos::UNK);
  EXPECT_FALSE(result.front().hanja_noun);
  EXPECT_TRUE(model->Analyze("").empty());
  EXPECT_TRUE(model->Analyze("도와 주세요").empty());
  EXPECT_TRUE(model->Analyze("\xED\xA0\x80").empty());
  EXPECT_TRUE(model->Analyze(std::string(256, 'a')).empty());
}

TEST(SegmenterTest, UnknownPrefixRetainsKnownParticle) {
  const auto model = Segmenter::Load(ReadFixture());
  ASSERT_TRUE(model);
  const auto result = model->Analyze("한글로");
  ASSERT_EQ(result.size(), 2);
  EXPECT_EQ(result[0].lemma, "한글");
  EXPECT_EQ(result[0].pos, Pos::UNK);
  EXPECT_FALSE(result[0].hanja_noun);
  EXPECT_EQ(result[1].lemma, "로");
  EXPECT_EQ(result[1].pos, Pos::JKB);
}

TEST(SegmenterTest, ViterbiUsesContextForAmbiguousSurface) {
  const auto model = Segmenter::Load(ReadFixture());
  ASSERT_TRUE(model);
  const auto nominal = model->Analyze("학교가");
  const auto verbal = model->Analyze("가다.");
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
  if (argc < 2) return 2;
  mozc::ko_morph::fixture_path = argv[1];
  // Consume the runfiles path before passing remaining options to GoogleTest.
  for (int i = 1; i < argc; ++i) argv[i] = argv[i + 1];
  --argc;
  testing::InitGoogleTest(&argc, argv);
  return RUN_ALL_TESTS();
}
