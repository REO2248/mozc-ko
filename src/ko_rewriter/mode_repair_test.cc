// SPDX-License-Identifier: BSD-3-Clause
#include "ko_rewriter/mode_repair.h"

#include <string>
#include <string_view>

#include "base/strings/unicode.h"
#include "gtest/gtest.h"

namespace mozc::ko_rewriter {
namespace {

TEST(ModeRepairTest, BothRepairDirections) {
  EXPECT_EQ(QwertyToHangul("dkssud"), "안녕");
  EXPECT_EQ(HangulToQwerty("안녕"), "dkssud");
  EXPECT_EQ(QwertyToHangul("hello"), "ㅗ디ㅣㅐ");
  EXPECT_EQ(HangulToQwerty("ㅗ디ㅣㅐ"), "hello");
  EXPECT_EQ(QwertyToHangul("dkssudgktpdy"), "안녕하세요");
  EXPECT_EQ(HangulToQwerty("안녕하세요"), "dkssudgktpdy");
}

TEST(ModeRepairTest, EveryQwertyLetterAndItsShiftForm) {
  constexpr std::u32string_view kLower =
      U"ㅁㅠㅊㅇㄷㄹㅎㅗㅑㅓㅏㅣㅡㅜㅐㅔㅂㄱㄴㅅㅕㅍㅈㅌㅛㅋ";
  constexpr std::u32string_view kUpper =
      U"ㅁㅠㅊㅇㄸㄹㅎㅗㅑㅓㅏㅣㅡㅜㅒㅖㅃㄲㄴㅆㅕㅍㅉㅌㅛㅋ";
  for (size_t i = 0; i < kLower.size(); ++i) {
    const std::string lower(1, 'a' + i);
    const std::string upper(1, 'A' + i);
    const std::string lower_jamo = strings::Char32ToUtf8(kLower[i]);
    const std::string upper_jamo = strings::Char32ToUtf8(kUpper[i]);
    EXPECT_EQ(QwertyToHangul(lower), lower_jamo) << lower;
    EXPECT_EQ(QwertyToHangul(upper), upper_jamo) << upper;
    EXPECT_EQ(HangulToQwerty(lower_jamo), lower);
    EXPECT_EQ(HangulToQwerty(upper_jamo),
              kUpper[i] == kLower[i] ? lower : upper);
  }
}

TEST(ModeRepairTest, EveryModernSyllableRoundTrips) {
  for (char32_t syllable = 0xAC00; syllable <= 0xD7A3; ++syllable) {
    const std::string text = strings::Char32ToUtf8(syllable);
    const std::string keys = HangulToQwerty(text);
    EXPECT_GE(keys.size(), 2) << text;
    EXPECT_EQ(keys.find_first_not_of(
                  "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ"),
              std::string::npos)
        << text;
    EXPECT_EQ(QwertyToHangul(keys), text) << text;
  }
}

TEST(ModeRepairTest, CompoundVowelsFinalsAndResyllabification) {
  EXPECT_EQ(QwertyToHangul("rhk"), "과");
  EXPECT_EQ(QwertyToHangul("hk"), "ㅘ");
  EXPECT_EQ(QwertyToHangul("rkhk"), "가ㅘ");
  EXPECT_EQ(QwertyToHangul("dksl"), "아니");
  EXPECT_EQ(QwertyToHangul("rkqt"), "값");
  EXPECT_EQ(QwertyToHangul("rkqtk"), "갑사");
  EXPECT_EQ(QwertyToHangul("rkrtk"), "각사");
  EXPECT_EQ(QwertyToHangul("rkRk"), "가까");
  EXPECT_EQ(QwertyToHangul("rrk"), "ㄱ가");
  EXPECT_EQ(QwertyToHangul("rkEk"), "가따");
  EXPECT_EQ(HangulToQwerty("안녕"), "dkssud");
  EXPECT_EQ(HangulToQwerty("ㅘㄳㄺㅄ"), "hkrtfrqt");
  EXPECT_EQ(HangulToQwerty("왃"), "dhkrt");
}

TEST(ModeRepairTest, IsolatedCompoundConsonantsUseDefaultLayout) {
  EXPECT_EQ(QwertyToHangul("rt"), "ㄳ");
  EXPECT_EQ(QwertyToHangul("rtk"), "ㄱ사");
  EXPECT_EQ(HangulToQwerty("ㄳ"), "rt");
  EXPECT_EQ(QwertyToHangul(HangulToQwerty("ㄳ")), "ㄳ");
}

TEST(ModeRepairTest, OversizedInputIsPreservedInBothDirections) {
  const std::string exact_forward(kMaxRepairInputBytes, 'r');
  EXPECT_EQ(QwertyToHangul(exact_forward).size(), kMaxRepairInputBytes * 3);
  const std::string too_many_keys = exact_forward + "r";
  EXPECT_EQ(QwertyToHangul(too_many_keys), too_many_keys);
  const std::string exact_reverse =
      "ㄳ" +
      std::string(kMaxRepairInputBytes - std::string_view("ㄳ").size(), '!');
  EXPECT_EQ(HangulToQwerty(exact_reverse), "rt" + exact_reverse.substr(3));
  const std::string too_many_bytes = exact_reverse + "!";
  EXPECT_EQ(HangulToQwerty(too_many_bytes), too_many_bytes);
}

TEST(ModeRepairTest, PreservesSeparatorsAndOtherText) {
  EXPECT_EQ(QwertyToHangul("dkssud!\t123🙂hello"), "안녕!\t123🙂ㅗ디ㅣㅐ");
  EXPECT_EQ(QwertyToHangul("rk-rk 한"), "가-가 한");
  EXPECT_EQ(HangulToQwerty("안녕!\t123🙂hello 한字"),
            "dkssud!\t123🙂hello gks字");
  EXPECT_EQ(HangulToQwerty("ᄓᆞㅿﾡ"), "ᄓᆞㅿﾡ");
  EXPECT_EQ(QwertyToHangul(""), "");
  EXPECT_EQ(HangulToQwerty(""), "");
  const std::string separator("\0\xff", 2);
  EXPECT_EQ(QwertyToHangul("r" + separator + "k"), "ㄱ" + separator + "ㅏ");
  EXPECT_EQ(HangulToQwerty("ㄱ" + separator + "ㅏ"), "r" + separator + "k");
}

}  // namespace
}  // namespace mozc::ko_rewriter
