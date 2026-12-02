#include "ko_spacing/spacing.h"

#include <algorithm>
#include <array>
#include <ranges>
#include <string>

#include "base/embedded_file.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "ko_spacing/model_checksum.h"

namespace mozc::ko_spacing {
namespace {

#include "ko_spacing/embedded_model.inc"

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

TEST(SpacingTest, ProtectsUrlsEmailsPathsAndNumberUnits) {
  for (const auto text : {
           "https://예쁜고양이사진.example/학교에갑니다",
           "예쁜고양이사진.example",
           "예쁜고양이사진@학교에갑니다.example",
           R"(C:\예쁜고양이사진\학교에갑니다)",
           R"("C:\파일 이름 학교에갑니다 사진.txt")",
           "이거5만원이야",
           "５만원이야",
           "5 만원이야",
           "ABC-012_{}",
       }) {
    SCOPED_TRACE(text);
    const auto boundaries = SuggestBoundaries(text);
    ASSERT_TRUE(boundaries);
    EXPECT_THAT(*boundaries, IsEmpty());
  }
  const auto mixed = SuggestBoundaries(
      "학교에갑니다 https://예쁜고양이사진.example/학교에갑니다");
  ASSERT_TRUE(mixed);
  EXPECT_THAT(*mixed, ElementsAre(Boundary{9, 67}));
}

TEST(SpacingTest, ProtectsCallerSpansAndRejectsMisalignedOffsets) {
  std::string text = "😀학교에갑니다 학교에갑니다";
  constexpr std::array spans{ProtectedSpan{4, 22}};
  const auto boundaries = SuggestBoundaries(text, {.protected_spans = spans});
  ASSERT_TRUE(boundaries);
  EXPECT_THAT(*boundaries, ElementsAre(Boundary{32, 67}));
  constexpr std::array misaligned{ProtectedSpan{5, 22}};
  EXPECT_FALSE(SuggestBoundaries(text, {.protected_spans = misaligned}));
  constexpr std::array overlapping{ProtectedSpan{4, 13}, ProtectedSpan{10, 22}};
  EXPECT_FALSE(SuggestBoundaries(text, {.protected_spans = overlapping}));
}

TEST(SpacingTest, PinsAUserJoinAndChangesViterbiPath) {
  constexpr std::string_view text = "뭐 먹을지 너희끼리 먼저 정해";
  auto original = SuggestBoundaries(text);
  ASSERT_TRUE(original);
  EXPECT_TRUE(std::ranges::any_of(
      *original, [](Boundary boundary) { return boundary.byte_offset == 20; }));
  constexpr std::array<size_t, 1> fixed{20};
  const auto boundaries = SuggestBoundaries(text, {.fixed_joins = fixed});
  ASSERT_TRUE(boundaries);
  EXPECT_TRUE(std::ranges::none_of(*boundaries, [](Boundary boundary) {
    return boundary.byte_offset == 20;
  }));

  constexpr std::array<size_t, 1> ambiguity{12};
  const auto changed =
      SuggestBoundaries("아버지가방에들어간다", {.fixed_joins = ambiguity});
  ASSERT_TRUE(changed);
  EXPECT_TRUE(std::ranges::any_of(
      *changed, [](Boundary boundary) { return boundary.byte_offset == 9; }));
  constexpr std::array<size_t, 1> after_space{4};
  EXPECT_FALSE(SuggestBoundaries(text, {.fixed_joins = after_space}));
}

TEST(SpacingTest, KeepsVisiblePreviewStableAsSyllablesAreAppended) {
  constexpr SpacingOptions preview{.mode = SpacingMode::kPreview};
  std::string text = "비용을줄이되정기점검횟";
  auto previous = SuggestBoundaries(text, preview);
  ASSERT_TRUE(previous);
  ASSERT_FALSE(previous->empty());
  for (const char* next : {"수", "를", "확", "인", "해", "요"}) {
    const size_t visible_until = text.size() - 5 * 3;
    text += next;
    const auto current = SuggestBoundaries(text, preview);
    ASSERT_TRUE(current);
    auto visible_end = std::ranges::find_if(*current, [&](Boundary boundary) {
      return boundary.byte_offset > visible_until;
    });
    EXPECT_TRUE(std::ranges::equal(
        *previous, std::ranges::subrange(current->begin(), visible_end)));
    previous = current;
  }
  const auto short_preview = SuggestBoundaries("비용을줄이", preview);
  ASSERT_TRUE(short_preview);
  EXPECT_THAT(*short_preview, IsEmpty());
}

TEST(SpacingTest, RejectsSameSizeCorruptionOfEmbeddedModel) {
  const auto model = LoadEmbeddedFile(kSpacingModel);
  ASSERT_TRUE(internal::HasExpectedModelChecksum(model));
  std::string corrupted(model);
  corrupted[10] ^= 1;
  EXPECT_FALSE(internal::HasExpectedModelChecksum(corrupted));
  corrupted.assign(model.size(), '\0');
  EXPECT_FALSE(internal::HasExpectedModelChecksum(corrupted));
}

}  // namespace
}  // namespace mozc::ko_spacing
