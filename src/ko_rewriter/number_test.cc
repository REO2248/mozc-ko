// SPDX-License-Identifier: BSD-3-Clause
#include "ko_rewriter/number.h"

#include <array>
#include <string>
#include <string_view>
#include <utility>

#include "gtest/gtest.h"

namespace mozc::ko_rewriter {
namespace {

TEST(NumberTest, CardinalGroupsAndSpacing) {
  struct Case {
    std::string_view input;
    std::string_view expected;
  };
  constexpr Case kCases[] = {
      {"0", "영"},
      {"0000", "영"},
      {"00042", "사십이"},
      {"10", "십"},
      {"101", "백일"},
      {"1010", "천십"},
      {"9999", "구천구백구십구"},
      {"10000", "만"},
      {"10001", "만 일"},
      {"11000", "만 천"},
      {"100000", "십만"},
      {"1000000", "백만"},
      {"10000000", "천만"},
      {"100000000", "일억"},
      {"100010000", "일억 일만"},
      {"100000001", "일억 일"},
      {"1234567890", "십이억 삼천사백오십육만 칠천팔백구십"},
      {"1000000000000", "일조"},
      {"1000000000001", "일조 일"},
      {"10000000000000000", "일경"},
      {"99999999999999999999",
       "구천구백구십구경 구천구백구십구조 구천구백구십구억 "
       "구천구백구십구만 구천구백구십구"},
  };
  for (const auto& [input, expected] : kCases) {
    EXPECT_EQ(ReadSinoNumber(input), expected) << input;
  }
  EXPECT_FALSE(ReadSinoNumber("100000000000000000000"));
}

TEST(NumberTest, AllFourDigitBlocks) {
  constexpr std::array<std::string_view, 10> kDigits = {
      "영", "일", "이", "삼", "사", "오", "육", "칠", "팔", "구"};
  constexpr std::array<std::string_view, 10> kThousands = {
      "", "천", "이천", "삼천", "사천", "오천", "육천", "칠천", "팔천", "구천"};
  constexpr std::array<std::string_view, 10> kHundreds = {
      "", "백", "이백", "삼백", "사백", "오백", "육백", "칠백", "팔백", "구백"};
  constexpr std::array<std::string_view, 10> kTens = {
      "", "십", "이십", "삼십", "사십", "오십", "육십", "칠십", "팔십", "구십"};
  for (int i = 1; i <= 9999; ++i) {
    std::string expected(kThousands[i / 1000]);
    expected += kHundreds[i / 100 % 10];
    expected += kTens[i / 10 % 10];
    if (i % 10 != 0) {
      expected += kDigits[i % 10];
    }
    EXPECT_EQ(ReadSinoNumber(std::to_string(i)), expected) << i;
  }
}

TEST(NumberTest, SignedDecimalsAndGrouping) {
  EXPECT_EQ(ReadSinoNumber("3.05"), "삼점영오");
  EXPECT_EQ(ReadSinoNumber("-00012.30"), "마이너스 십이점삼영");
  EXPECT_EQ(ReadSinoNumber("+0.001"), "플러스 영점영영일");
  EXPECT_EQ(ReadSinoNumber("-0"), "마이너스 영");
  EXPECT_EQ(GroupDigits("1234567890"), "1,234,567,890");
  EXPECT_EQ(GroupDigits("+001234.050"), "+001,234.050");
  EXPECT_EQ(GroupDigits("-123"), "-123");
  EXPECT_EQ(GroupDigits("0000"), "0,000");
  EXPECT_EQ(ReadDigits("0010203040506070809"),
            "영영일영이영삼영사영오영육영칠영팔영구");
}

TEST(NumberTest, RejectsInvalidOrOversizedTokens) {
  for (const std::string_view invalid :
       {"", "+", "-", "++4", "+-4", "１２", " 4", "4 ", "4e2", "1,234", "1.",
        ".1", "1.2.3", "1/2", "4원"}) {
    EXPECT_FALSE(ReadSinoNumber(invalid)) << invalid;
    EXPECT_FALSE(GroupDigits(invalid)) << invalid;
    EXPECT_FALSE(ReadDigits(invalid)) << invalid;
  }
  EXPECT_FALSE(ReadDigits("+1"));
  EXPECT_FALSE(ReadDigits("1.0"));
  EXPECT_TRUE(ReadDigits(std::string(128, '9')));
  EXPECT_TRUE(GroupDigits(std::string(128, '9')));
  EXPECT_FALSE(ReadDigits(std::string(129, '9')));
  EXPECT_FALSE(GroupDigits(std::string(129, '9')));
  EXPECT_FALSE(ReadSinoNumber(std::string(129, '0')));
}

TEST(NumberTest, EveryNativeNumberAndCounterForm) {
  constexpr std::string_view kStandalone[] = {
      "하나",     "둘",       "셋",       "넷",       "다섯",     "여섯",
      "일곱",     "여덟",     "아홉",     "열",       "열하나",   "열둘",
      "열셋",     "열넷",     "열다섯",   "열여섯",   "열일곱",   "열여덟",
      "열아홉",   "스물",     "스물하나", "스물둘",   "스물셋",   "스물넷",
      "스물다섯", "스물여섯", "스물일곱", "스물여덟", "스물아홉", "서른",
      "서른하나", "서른둘",   "서른셋",   "서른넷",   "서른다섯", "서른여섯",
      "서른일곱", "서른여덟", "서른아홉", "마흔",     "마흔하나", "마흔둘",
      "마흔셋",   "마흔넷",   "마흔다섯", "마흔여섯", "마흔일곱", "마흔여덟",
      "마흔아홉", "쉰",       "쉰하나",   "쉰둘",     "쉰셋",     "쉰넷",
      "쉰다섯",   "쉰여섯",   "쉰일곱",   "쉰여덟",   "쉰아홉",   "예순",
      "예순하나", "예순둘",   "예순셋",   "예순넷",   "예순다섯", "예순여섯",
      "예순일곱", "예순여덟", "예순아홉", "일흔",     "일흔하나", "일흔둘",
      "일흔셋",   "일흔넷",   "일흔다섯", "일흔여섯", "일흔일곱", "일흔여덟",
      "일흔아홉", "여든",     "여든하나", "여든둘",   "여든셋",   "여든넷",
      "여든다섯", "여든여섯", "여든일곱", "여든여덟", "여든아홉", "아흔",
      "아흔하나", "아흔둘",   "아흔셋",   "아흔넷",   "아흔다섯", "아흔여섯",
      "아흔일곱", "아흔여덟", "아흔아홉",
  };
  constexpr std::pair<std::string_view, std::string_view> kChanges[] = {
      {"하나", "한"}, {"둘", "두"}, {"셋", "세"}, {"넷", "네"}};
  for (int i = 1; i <= 99; ++i) {
    const std::string digit = std::to_string(i);
    std::string_view standalone = kStandalone[i - 1];
    EXPECT_EQ(ReadNativeNumber(digit), standalone) << i;
    std::string expected(standalone);
    for (const auto& [before, after] : kChanges) {
      if (standalone.ends_with(before)) {
        expected.replace(expected.size() - before.size(), before.size(), after);
      }
    }
    EXPECT_EQ(ReadNativeNumber(digit, NativeForm::kBeforeCounter),
              i == 20 ? "스무" : expected)
        << i;
  }
  EXPECT_EQ(ReadNativeNumber("00012"), "열둘");
  for (auto invalid : {"0", "100", "-1", "+1", "1.0", ""}) {
    EXPECT_FALSE(ReadNativeNumber(invalid)) << invalid;
  }
}

TEST(NumberTest, CounterMeaningAndNativeFallback) {
  EXPECT_EQ(ReadCounter("3", Counter::kItem), "세 개");
  EXPECT_EQ(ReadCounter("20", Counter::kPerson), "스무 명");
  EXPECT_EQ(ReadCounter("22", Counter::kAnimal), "스물두 마리");
  EXPECT_EQ(ReadCounter("1", Counter::kBook), "한 권");
  EXPECT_EQ(ReadCounter("4", Counter::kGlass), "네 잔");
  EXPECT_EQ(ReadCounter("7", Counter::kAge), "일곱 살");
  EXPECT_EQ(ReadCounter("3", Counter::kOccurrence), "세 번");
  EXPECT_EQ(ReadCounter("3", Counter::kNumber), "삼 번");
  EXPECT_EQ(ReadCounter("1", Counter::kOrdinal), "첫 번째");
  EXPECT_EQ(ReadCounter("3", Counter::kOrdinal), "세 번째");
  EXPECT_EQ(ReadCounter("12", Counter::kClockHour), "열두 시");
  EXPECT_EQ(ReadCounter("13", Counter::kClockHour), "십삼 시");
  EXPECT_EQ(ReadCounter("23", Counter::kClockHour), "이십삼 시");
  EXPECT_EQ(ReadCounter("0", Counter::kClockHour), "영 시");
  EXPECT_EQ(ReadCounter("13", Counter::kDurationHour), "열세 시간");
  EXPECT_EQ(ReadCounter("5", Counter::kMinute), "오 분");
  EXPECT_EQ(ReadCounter("5", Counter::kSecond), "오 초");
  EXPECT_EQ(ReadCounter("3", Counter::kYear), "삼 년");
  EXPECT_EQ(ReadCounter("6", Counter::kMonth), "유월");
  EXPECT_EQ(ReadCounter("10", Counter::kMonth), "시월");
  EXPECT_EQ(ReadCounter("12", Counter::kMonth), "십이월");
  EXPECT_EQ(ReadCounter("2", Counter::kDay), "이 일");
  EXPECT_EQ(ReadCounter("100", Counter::kPerson), "백 명");
  EXPECT_EQ(ReadCounter("10000", Counter::kPerson), "만 명");
  EXPECT_EQ(ReadCounter("0000", Counter::kPerson), "영 명");
  EXPECT_FALSE(ReadCounter("24", Counter::kClockHour));
  EXPECT_FALSE(ReadCounter("0", Counter::kMonth));
  EXPECT_FALSE(ReadCounter("13", Counter::kMonth));
  EXPECT_FALSE(ReadCounter("-3", Counter::kItem));
  EXPECT_FALSE(ReadCounter("1.5", Counter::kItem));
  EXPECT_FALSE(ReadCounter("3", static_cast<Counter>(-1)));
}

TEST(NumberTest, WonFormats) {
  const auto won = FormatWon("15000");
  ASSERT_TRUE(won);
  EXPECT_EQ(won->with_suffix, "15,000원");
  EXPECT_EQ(won->with_symbol, "₩15,000");
  EXPECT_EQ(won->reading, "만 오천 원");
  EXPECT_EQ(won->financial_reading, "일만오천원");

  const auto signed_won = FormatWon("-0010011");
  ASSERT_TRUE(signed_won);
  EXPECT_EQ(signed_won->with_suffix, "-10,011원");
  EXPECT_EQ(signed_won->with_symbol, "-₩10,011");
  ASSERT_TRUE(FormatWon("+10011"));
  EXPECT_EQ(FormatWon("+10011")->with_symbol, "+₩10,011");
  EXPECT_EQ(signed_won->reading, "마이너스 만 십일 원");
  EXPECT_EQ(signed_won->financial_reading, "마이너스 일만일십일원");
  EXPECT_EQ(FormatWon("0")->reading, "영 원");
  EXPECT_EQ(FormatWon("0")->financial_reading, "영원");
  EXPECT_FALSE(FormatWon("1.00"));
  EXPECT_FALSE(FormatWon("15000원"));
  EXPECT_FALSE(FormatWon("100000000000000000000"));
}

}  // namespace
}  // namespace mozc::ko_rewriter
