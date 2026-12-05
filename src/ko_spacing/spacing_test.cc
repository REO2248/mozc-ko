#include "ko_spacing/spacing.h"

#include <algorithm>
#include <array>
#include <iterator>
#include <random>
#include <ranges>
#include <string>
#include <string_view>

#include "base/embedded_file.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "hangul/jamo.h"
#include "ko_spacing/model_checksum.h"

namespace mozc::ko_spacing {
namespace {

#include "ko_spacing/embedded_model.inc"

using ::testing::ElementsAre;
using ::testing::IsEmpty;

void ExpectSpaced(std::string_view input, std::string_view expected) {
  SCOPED_TRACE(input);
  const auto boundaries = SuggestBoundaries(input);
  ASSERT_TRUE(boundaries);
  std::string result(input);
  for (const auto& boundary : *boundaries | std::views::reverse) {
    result.insert(boundary.byte_offset, 1, ' ');
  }
  EXPECT_EQ(result, expected);
}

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

TEST(SpacingTest, SeededMixedInputAndConstraints) {
  constexpr unsigned kSeed = 0x53504143;
  constexpr std::string_view kParts[] = {
      "오늘", "밥을", "먹었어요",         "학교에", "갑니다", "12kg",
      " ",    "🙂",   "name@example.org", "/",      "한",   "ㄱ",
  };
  std::mt19937 random(kSeed);
  for (int trial = 0; trial < 512; ++trial) {
    SCOPED_TRACE(kSeed);
    SCOPED_TRACE(trial);
    std::string text = "한국어 ID ";
    const size_t first_run = text.size();
    const size_t gap = std::string_view("학교에").size();
    const std::array fixed{first_run + gap};
    text += "학교에갑니다";
    const size_t first_end = text.size();
    text += ", ";
    const size_t second_gap = text.size() + gap;
    text += "학교에갑니다, ";
    const bool protect_run = trial % 8 >= 4;
    const std::array spans{protect_run ? ProtectedSpan{first_run, first_end}
                                       : ProtectedSpan{0, first_run}};
    const size_t terms = random() % 24;
    for (size_t i = 0; i < terms; ++i) {
      text += kParts[random() % std::size(kParts)];
    }
    // Make all well-formed generated samples fit both the byte and syllable
    // limits. Alternate malformed UTF-8 and spans that bisect a code point.
    std::array invalid_spans{ProtectedSpan{0, 1}};
    SpacingOptions options{
        .protected_spans = spans,
        .mode = trial % 2 == 0 ? SpacingMode::kComplete : SpacingMode::kPreview,
        .max_syllables = kMaxCompositionSyllables,
    };
    if (!protect_run) options.fixed_joins = fixed;
    if (trial % 8 == 0) text += "\xed\xa0\x80";
    if (trial % 8 == 1) options.protected_spans = invalid_spans;
    const auto boundaries = SuggestBoundaries(text, options);
    if (trial % 8 < 2) {
      ASSERT_FALSE(boundaries);
      continue;
    }
    ASSERT_TRUE(boundaries);
    if (options.mode == SpacingMode::kComplete) {
      const auto unconstrained =
          SuggestBoundaries(text, {.max_syllables = kMaxCompositionSyllables});
      ASSERT_TRUE(unconstrained);
      EXPECT_NE(std::ranges::find(*unconstrained, fixed.front(),
                                  &Boundary::byte_offset),
                unconstrained->end());
      EXPECT_NE(
          std::ranges::find(*boundaries, second_gap, &Boundary::byte_offset),
          boundaries->end());
    }
    size_t previous = 0;
    std::string spaced;
    for (const auto& [offset, confidence] : *boundaries) {
      ASSERT_GT(offset, previous);
      ASSERT_LT(offset, text.size());
      ASSERT_FALSE(offset > spans.front().begin && offset < spans.front().end);
      ASSERT_NE(offset, fixed.front());
      ASSERT_GE(confidence, 0);
      ASSERT_TRUE(hangul::DecodeUtf8(
          std::string_view(text).substr(previous, offset - previous)));
      spaced.append(text, previous, offset - previous);
      spaced.push_back(' ');
      previous = offset;
    }
    spaced.append(text, previous);
    ASSERT_TRUE(hangul::DecodeUtf8(spaced));
    if (!protect_run) ASSERT_TRUE(spaced.starts_with("한국어"));
  }
}

TEST(SpacingTest, LongerCompositionWindowRequiresOptIn) {
  std::string text;
  for (size_t i = 0; i < kMaxCompositionSyllables / 2; ++i) text += "오늘";
  EXPECT_FALSE(SuggestBoundaries(text));
  for (const auto mode : {SpacingMode::kComplete, SpacingMode::kPreview}) {
    const SpacingOptions options{.mode = mode,
                                 .max_syllables = kMaxCompositionSyllables};
    const auto boundaries = SuggestBoundaries(text, options);
    ASSERT_TRUE(boundaries);
    ASSERT_FALSE(boundaries->empty());
    EXPECT_GT(boundaries->back().byte_offset, kMaxSyllables * 3);
    EXPECT_FALSE(SuggestBoundaries(text + "가", options));
  }
}

TEST(SpacingTest, RejectsInvalidUtf8AndOversizedByteInput) {
  EXPECT_FALSE(SuggestBoundaries("\xed\xa0\x80"));
  EXPECT_FALSE(SuggestBoundaries("학교\xe1"));
  EXPECT_TRUE(SuggestBoundaries(std::string(kMaxInputBytes, ' ')));
  EXPECT_FALSE(SuggestBoundaries(std::string(kMaxInputBytes + 1, ' ')));
}

TEST(SpacingTest, ProtectsUrlsEmailsPathsAndLatinTokenInteriors) {
  for (const auto text : {
           "https://예쁜고양이사진.example/학교에갑니다",
           "예쁜고양이사진.example",
           "예쁜고양이사진@학교에갑니다.example",
           R"(C:\예쁜고양이사진\학교에갑니다)",
           R"("C:\파일 이름 학교에갑니다 사진.txt")",
           R"(~/파일\ 예쁜고양이사진.txt)",
           "ABC-012_{}",
           "version2.0-beta",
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

TEST(SpacingTest, SuggestsSpacesAtUnambiguousProtectedTokenEdges) {
  ExpectSpaced("주소는https://예쁜고양이사진.example/학교에갑니다",
               "주소는 https://예쁜고양이사진.example/학교에갑니다");
  ExpectSpaced("주소는<예쁜고양이사진@학교에갑니다.example>확인해",
               "주소는 <예쁜고양이사진@학교에갑니다.example> 확인해");
  ExpectSpaced(R"(경로는"C:\파일 이름.txt"확인해)",
               R"(경로는 "C:\파일 이름.txt" 확인해)");
  ExpectSpaced(R"(경로는C:\예쁜고양이사진\학교에갑니다)",
               R"(경로는 C:\예쁜고양이사진\학교에갑니다)");
}

TEST(SpacingTest, SeparatesLatinAndKoreanWordsWhileKeepingParticles) {
  ExpectSpaced("오늘Windows업데이트를했다", "오늘 Windows 업데이트를 했다");
  ExpectSpaced("USB케이블을꽂아줘", "USB 케이블을 꽂아 줘");
  ExpectSpaced("CPU가식을때까지", "CPU가 식을 때까지");
  ExpectSpaced("새SSD로바꿨어", "새 SSD로 바꿨어");
  ExpectSpaced("Wi-Fi비밀번호", "Wi-Fi 비밀번호");
  ExpectSpaced("café메뉴", "café 메뉴");
  constexpr std::array<size_t, 1> join{7};
  const auto fixed =
      SuggestBoundaries("Windows업데이트를", {.fixed_joins = join});
  ASSERT_TRUE(fixed);
  EXPECT_THAT(*fixed, IsEmpty());
}

TEST(SpacingTest, AppliesKoreanNumberAndCounterSpacing) {
  ExpectSpaced("3개월만에", "3개월 만에");
  ExpectSpaced("3 개월만에", "3 개월 만에");
  ExpectSpaced("3개만더줘", "3개만 더 줘");
  ExpectSpaced("이거5만원이야", "이거 5만 원이야");
  ExpectSpaced("５만원이야", "５만 원이야");
  ExpectSpaced("5 만원이야", "5 만 원이야");
  ExpectSpaced("5천만원", "5천만 원");
  ExpectSpaced("3억5000만원", "3억 5000만 원");
  ExpectSpaced("기온은−3.5도", "기온은 −3.5도");
  ExpectSpaced("12킬로그램", "12킬로그램");
  ExpectSpaced("12g을", "12g을");
  ExpectSpaced("제3조", "제3조");
  ExpectSpaced("어제3개", "어제 3개");
  ExpectSpaced("한개", "한 개");
  ExpectSpaced("삼십오그램", "삼십오 그램");
  ExpectSpaced("한편", "한편");
  ExpectSpaced("세대", "세대");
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

TEST(SpacingTest, PreviewUsesCalibratedConfidenceBeforeMaximumRightContext) {
  constexpr SpacingOptions preview{.mode = SpacingMode::kPreview};
  const auto boundaries = SuggestBoundaries("비용을줄이", preview);
  ASSERT_TRUE(boundaries);
  EXPECT_THAT(*boundaries, ElementsAre(Boundary{9, 167}));

  const auto analysis = AnalyzePreview("비용을줄이", preview);
  ASSERT_TRUE(analysis);
  ASSERT_EQ(analysis->size(), 4);
  EXPECT_TRUE((*analysis)[2].decided);
  EXPECT_TRUE((*analysis)[2].space);
  EXPECT_EQ((*analysis)[2].calibrated_error, 1);
}

TEST(SpacingTest, PreviewWaitsForUncertainGapsUntilMaximumRightContext) {
  constexpr SpacingOptions preview{.mode = SpacingMode::kPreview};
  const std::string base = "첫";
  const auto uncertain = AnalyzePreview(base, preview);
  ASSERT_TRUE(uncertain);
  EXPECT_TRUE(uncertain->empty());

  for (const auto [text, right, decided] :
       {std::tuple{"첫차", 0, false}, std::tuple{"첫차를", 1, false},
        std::tuple{"첫차를놓", 2, false}, std::tuple{"첫차를놓쳐", 3, true}}) {
    const auto analysis = AnalyzePreview(text, preview);
    ASSERT_TRUE(analysis);
    ASSERT_FALSE(analysis->empty());
    EXPECT_EQ(analysis->front().byte_offset, 3);
    EXPECT_EQ(analysis->front().decided, decided) << text;
    if (right < static_cast<int>(kPreviewMaxRightSyllables)) {
      EXPECT_GT(analysis->front().calibrated_error, kPreviewMaxErrorScaled);
    }
  }
}

TEST(SpacingTest, RespaceRanksDifferentPathsAndCanRemoveAnOldSpace) {
  const auto rows = Respace("학교에갑니다");
  ASSERT_EQ(rows.size(), 2);
  EXPECT_EQ(rows.front(), "학교에 갑니다");
  EXPECT_NE(rows.front(), rows.back());
  EXPECT_THAT(Respace("학 교"), ElementsAre("학교"));
  EXPECT_THAT(Respace("학교"), ElementsAre("학 교"));
}

TEST(SpacingTest, RespacePreservesPunctuationAndHardWhitespace) {
  EXPECT_THAT(Respace("  학교.  가\t나\n "),
              ElementsAre("  학 교.  가\t나\n "));
  EXPECT_THAT(Respace("학  교"), IsEmpty());
  EXPECT_THAT(Respace("https://example.com/학교"), IsEmpty());
  EXPECT_THAT(Respace("학교\xff"), IsEmpty());
  std::string large;
  for (size_t i = 0; i <= kMaxCompositionSyllables; ++i) large += "가";
  EXPECT_THAT(Respace(large), IsEmpty());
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
