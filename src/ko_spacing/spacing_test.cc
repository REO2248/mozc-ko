#include "ko_spacing/spacing.h"

#include <string>

#include "gmock/gmock.h"
#include "gtest/gtest.h"

namespace mozc::ko_spacing {
namespace {

using ::testing::ElementsAre;
using ::testing::IsEmpty;

TEST(SpacingTest, ReturnsByteOffsetsAndPathMargins) {
  // Verified by enumerating all 128 gap assignments with the pinned weights.
  const auto boundaries = SuggestBoundaries("오늘밥을먹었어요");
  ASSERT_TRUE(boundaries);
  EXPECT_THAT(*boundaries, ElementsAre(Boundary{6, 139}, Boundary{12, 276}));
}

TEST(SpacingTest, ExistingSpacesConstrainPathAndChangeConfidence) {
  const auto boundaries = SuggestBoundaries("오  늘밥을먹었어요");
  ASSERT_TRUE(boundaries);
  EXPECT_THAT(*boundaries, ElementsAre(Boundary{8, 57}, Boundary{14, 276}));
  const auto constrained = SuggestBoundaries("학교 에갑니다");
  ASSERT_TRUE(constrained);
  EXPECT_THAT(*constrained, IsEmpty());
}

TEST(SpacingTest, MixedTextUsesIndependentRunsAndOriginalOffsets) {
  const auto boundaries =
      SuggestBoundaries("😀학교에갑니다,\tㄱ 학교에갑니다!");
  ASSERT_TRUE(boundaries);
  EXPECT_THAT(*boundaries, ElementsAre(Boundary{13, 67}, Boundary{37, 67}));
}

TEST(SpacingTest, AlreadySpacedAndShortInputsNeedNoInsertions) {
  for (const auto text :
       {"", "   ", "ㄱ", "가", "가 가 가", "  학교에  갑니다  "}) {
    const auto boundaries = SuggestBoundaries(text);
    ASSERT_TRUE(boundaries);
    EXPECT_THAT(*boundaries, IsEmpty());
  }
}

TEST(SpacingTest, Accepts64SyllablesWithSpacesAndIsDeterministic) {
  std::string text;
  for (int i = 0; i < 32; ++i) {
    text += "오늘 ";
  }
  const auto first = SuggestBoundaries(text);
  ASSERT_TRUE(first);
  EXPECT_EQ(first, SuggestBoundaries(text));
  for (const auto& boundary : *first) {
    EXPECT_EQ(boundary.byte_offset % 7, 3);
    EXPECT_GE(boundary.confidence, 0);
  }
  EXPECT_FALSE(SuggestBoundaries(text + ".가"));
}

TEST(SpacingTest, RejectsInvalidUtf8AndOversizedByteInput) {
  EXPECT_FALSE(SuggestBoundaries("\xed\xa0\x80"));
  EXPECT_FALSE(SuggestBoundaries("학교\xe1"));
  EXPECT_TRUE(SuggestBoundaries(std::string(kMaxInputBytes, ' ')));
  EXPECT_FALSE(SuggestBoundaries(std::string(kMaxInputBytes + 1, ' ')));
}

}  // namespace
}  // namespace mozc::ko_spacing
