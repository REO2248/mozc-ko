#include "hanja/dictionary.h"

#include <algorithm>
#include <iostream>
#include <memory>
#include <optional>
#include <string>
#include <string_view>

#include "gtest/gtest.h"
#include "hanja/data_file.h"
#include "rules_cc/cc/runfiles/runfiles.h"

namespace mozc::hanja {
namespace {

std::string hanja_data;
std::string symbol_data;
std::optional<Dictionary> dictionary;
std::optional<SymbolTable> symbols;

TEST(DictionaryTest, ExactWordCandidatesFollowSourceOrder) {
  const auto matches = dictionary->LookupExact("사과");
  ASSERT_EQ(matches.size(), 8);
  EXPECT_EQ(matches[0].reading, "사과");
  EXPECT_EQ(matches[0].text, "沙果");
  EXPECT_EQ(matches[1].text, "謝過");
  EXPECT_EQ(matches.back().text, "史科");
  EXPECT_TRUE(matches[0].annotation.empty());
  EXPECT_FALSE(matches[0].is_variant);

  const auto school = dictionary->LookupExact("학교");
  ASSERT_EQ(school.size(), 2);
  EXPECT_EQ(school[0].text, "學校");
  EXPECT_EQ(school[1].text, "學敎");
}

TEST(DictionaryTest, ExactSingleCharacterWithAnnotation) {
  const auto matches = dictionary->LookupExact("학");
  ASSERT_FALSE(matches.empty());
  EXPECT_EQ(matches[0].text, "學");
  EXPECT_EQ(matches[0].annotation, "배울 학");
}

TEST(DictionaryTest, CompletionUsesDictionaryKeysAndHonorsLimit) {
  const auto exact = dictionary->LookupExact("한국");
  const auto matches = dictionary->LookupPrefix("한국", 128);
  ASSERT_GT(matches.size(), exact.size());
  for (size_t i = 0; i < exact.size(); ++i) {
    EXPECT_EQ(matches[i].reading, "한국");
    EXPECT_EQ(matches[i].text, exact[i].text);
  }
  EXPECT_TRUE(std::ranges::is_sorted(matches, {}, &Candidate::reading));
  EXPECT_TRUE(std::ranges::any_of(matches, [](const Candidate& candidate) {
    return candidate.reading == "한국어" && candidate.text == "韓國語";
  }));
  const auto limited = dictionary->LookupPrefix("한국", 2);
  ASSERT_EQ(limited.size(), 2);
  EXPECT_EQ(limited[1].text, exact[1].text);
}

TEST(DictionaryTest, AppendsOnlyEligibleWordInitialAliases) {
  const auto original = dictionary->LookupExact("녀");
  ASSERT_FALSE(original.empty());
  EXPECT_EQ(original.front().text, "女");
  EXPECT_EQ(original.front().annotation, "계집 녀");

  const auto written = dictionary->LookupExact("여");
  const auto initial =
      dictionary->LookupExact("여", ReadingContext::kWordInitial);
  ASSERT_GT(initial.size(), written.size());
  for (size_t i = 0; i < written.size(); ++i) {
    EXPECT_EQ(initial[i].text, written[i].text);
    EXPECT_FALSE(initial[i].is_variant);
  }
  EXPECT_EQ(std::ranges::count(initial, "女", &Candidate::text), 1);
  EXPECT_TRUE(std::ranges::any_of(initial, [](const Candidate& candidate) {
    return candidate.text == "䋈" && candidate.is_variant;
  }));
  EXPECT_FALSE(std::ranges::any_of(written, [](const Candidate& candidate) {
    return candidate.text == "䋈";
  }));
  EXPECT_EQ(
      dictionary->LookupExact("여", ReadingContext::kWordInitial, 1).size(), 1);
  EXPECT_TRUE(std::ranges::none_of(dictionary->LookupPrefix("여", 256),
                                   &Candidate::is_variant));
}

TEST(DictionaryTest, PreservesAttestedWholeWordReadings) {
  for (const std::string_view reading : {"여자", "녀자", "남녀"}) {
    const auto written = dictionary->LookupExact(reading);
    const auto initial =
        dictionary->LookupExact(reading, ReadingContext::kWordInitial);
    ASSERT_FALSE(written.empty());
    ASSERT_EQ(initial.size(), written.size());
    EXPECT_TRUE(std::ranges::none_of(initial, &Candidate::is_variant));
    EXPECT_TRUE(std::ranges::equal(written, initial, {}, &Candidate::text,
                                   &Candidate::text));
    const std::string_view expected = reading == "남녀" ? "男女" : "女子";
    EXPECT_EQ(std::ranges::count(written, expected, &Candidate::text), 1);
  }
}

TEST(DictionaryTest, KeepsFinalConsonantInWordInitialAliases) {
  struct VariantCase {
    std::string_view reading;
    std::string_view text;
  };
  for (const VariantCase& variant : {
           VariantCase{"연", "碾"},  // 년 → 연
           {"율", "嵂"},             // 률 → 율
           {"낙", "絡"},             // 락 → 낙
       }) {
    SCOPED_TRACE(variant.reading);
    const auto written = dictionary->LookupExact(variant.reading);
    EXPECT_EQ(std::ranges::count(written, variant.text, &Candidate::text), 0);
    const auto initial =
        dictionary->LookupExact(variant.reading, ReadingContext::kWordInitial);
    const auto match =
        std::ranges::find(initial, variant.text, &Candidate::text);
    ASSERT_NE(match, initial.end());
    EXPECT_TRUE(match->is_variant);
    EXPECT_EQ(match->reading, variant.reading);
  }
}

TEST(DictionaryTest,
     PreservesExplicitDependentNounReadingsWithoutDerivingAliases) {
  struct ExceptionCase {
    std::string_view reading;
    std::string_view initial;
    std::string_view text;
    bool has_explicit_initial_reading;
  };
  for (const ExceptionCase& exception : {
           ExceptionCase{"냥", "양", "兩", true},
           {"년", "연", "年", true},
           {"량", "양", "輛", false},
           {"량", "양", "輌", false},
           {"량", "양", "辆", false},
           {"리", "이", "理", true},
           {"리", "이", "里", true},
           {"리", "이", "厘", false},
           {"리", "이", "釐", false},
       }) {
    SCOPED_TRACE(exception.text);
    for (ReadingContext context :
         {ReadingContext::kAsWritten, ReadingContext::kWordInitial}) {
      const auto original = dictionary->LookupExact(exception.reading, context);
      const auto match =
          std::ranges::find(original, exception.text, &Candidate::text);
      EXPECT_NE(match, original.end());
      if (match != original.end()) {
        EXPECT_FALSE(match->is_variant);
      }
    }

    const auto initial = dictionary->LookupExact(exception.initial,
                                                 ReadingContext::kWordInitial);
    const auto matches_text = [&](const Candidate& candidate) {
      return candidate.text == exception.text;
    };
    EXPECT_EQ(std::ranges::count_if(initial, matches_text),
              exception.has_explicit_initial_reading ? 1 : 0);
    EXPECT_TRUE(std::ranges::none_of(initial, [&](const Candidate& candidate) {
      return matches_text(candidate) && candidate.is_variant;
    }));
  }
  // 냥쭝 (兩-) is outside the single-character alias rule.
  for (std::string_view reading : {"냥쭝", "양쭝"}) {
    EXPECT_TRUE(std::ranges::none_of(
        dictionary->LookupExact(reading, ReadingContext::kWordInitial),
        &Candidate::is_variant));
  }
}

TEST(DictionaryTest, AppendsSupplementalNyangAfterSourceCandidates) {
  const auto matches = dictionary->LookupExact("냥");
  ASSERT_EQ(matches.size(), 3);
  EXPECT_EQ(matches[0].text, "娘");
  EXPECT_EQ(matches[1].text, "孃");
  EXPECT_EQ(matches[2].text, "兩");
  EXPECT_FALSE(matches[2].is_variant);
}

TEST(DictionaryTest, PreservesOriginalReadingsAndLabelsInAnnotationLookup) {
  const auto school = dictionary->LookupAnnotations("學");
  ASSERT_EQ(school.size(), 1);
  EXPECT_EQ(school[0].reading, "학");
  EXPECT_EQ(school[0].text, "배울 학");

  const auto woman = dictionary->LookupAnnotations("女");
  ASSERT_GE(woman.size(), 2);
  EXPECT_EQ(woman[0].reading, "녀");
  EXPECT_EQ(woman[0].text, "계집 녀");
  EXPECT_EQ(woman[1].reading, "여");
  EXPECT_EQ(woman[1].text, "계집 녀, 시집보낼 녀");

  EXPECT_TRUE(dictionary->LookupAnnotations("䋈").empty());
  EXPECT_TRUE(dictionary->LookupAnnotations("學校").empty());
}

TEST(DictionaryTest, HandlesMissingAndEmptyQueries) {
  EXPECT_TRUE(dictionary->LookupExact("").empty());
  EXPECT_TRUE(dictionary->LookupExact("no such key").empty());
  EXPECT_TRUE(
      dictionary->LookupExact("학교", ReadingContext::kAsWritten, 0).empty());
  EXPECT_TRUE(dictionary->LookupPrefix("", 32).empty());
  EXPECT_TRUE(dictionary->LookupPrefix("학교", 0).empty());
  EXPECT_TRUE(dictionary->LookupPrefix("학교에서", 32).empty());
  EXPECT_TRUE(dictionary->LookupPrefix(std::string_view("학").substr(0, 2), 32)
                  .empty());
}

TEST(SymbolTableTest, CoversAll18ConsonantsInSourceOrder) {
  struct SymbolCase {
    std::string_view consonant;
    size_t count;
    std::string_view first;
  };
  for (const SymbolCase& symbol : {
           SymbolCase{"ㄱ", 38, "　"},
           {"ㄴ", 23, "＂"},
           {"ㄷ", 48, "＋"},
           {"ㄹ", 94, "＄"},
           {"ㅁ", 76, "＃"},
           {"ㅂ", 68, "─"},
           {"ㅅ", 56, "㉠"},
           {"ㅇ", 82, "ⓐ"},
           {"ㅈ", 30, "０"},
           {"ㅊ", 18, "½"},
           {"ㅋ", 51, "ㄱ"},
           {"ㅌ", 42, "ㅥ"},
           {"ㅍ", 52, "Ａ"},
           {"ㅎ", 48, "Α"},
           {"ㄲ", 27, "Æ"},
           {"ㄸ", 83, "ぁ"},
           {"ㅃ", 86, "ァ"},
           {"ㅆ", 66, "А"},
       }) {
    SCOPED_TRACE(symbol.consonant);
    const auto matches = symbols->Lookup(symbol.consonant);
    ASSERT_EQ(matches.size(), symbol.count);
    EXPECT_EQ(matches.front(), symbol.first);
  }
  EXPECT_EQ(symbols->Lookup("ㄱ")[1], "！");
  EXPECT_EQ(symbols->Lookup("ㄱ")[37], "ː");
  EXPECT_EQ(symbols->Lookup("ㅁ")[5], "※");
  EXPECT_EQ(symbols->Lookup("ㅁ")[7], "★");
  EXPECT_TRUE(symbols->Lookup("ㅉ").empty());
  EXPECT_TRUE(symbols->Lookup("ㄱㄴ").empty());
  EXPECT_TRUE(symbols->Lookup("ᄀ").empty());
}

TEST(BinaryFormatTest, RejectsWrongTypeAndTruncation) {
  EXPECT_FALSE(Dictionary::Open(symbol_data));
  EXPECT_FALSE(SymbolTable::Open(hanja_data));
  EXPECT_FALSE(Dictionary::Open(std::string_view(hanja_data).substr(0, 8)));
  EXPECT_FALSE(Dictionary::Open(
      std::string_view(hanja_data).substr(0, hanja_data.size() - 1)));
  EXPECT_FALSE(SymbolTable::Open(
      std::string_view(symbol_data).substr(0, symbol_data.size() - 1)));
}

TEST(BinaryFormatTest, RejectsOutOfBoundsOffsetsAndRecords) {
  std::string invalid = symbol_data;
  invalid[15] = '\xff';  // Corrupt the first candidate block's start offset.
  EXPECT_FALSE(SymbolTable::Open(invalid));

  invalid = symbol_data;
  // Header + count + 19 offset pairs + 18 three-byte compatibility jamo.
  constexpr size_t kFirstSymbolRecord = 4 + 4 + 19 * 8 + 18 * 3;
  invalid[kFirstSymbolRecord] = '\xff';
  invalid[kFirstSymbolRecord + 1] = '\xff';
  EXPECT_FALSE(SymbolTable::Open(invalid));
}

TEST(BinaryFormatTest, RejectsMalformedUtf8InSymbolKey) {
  std::string invalid = symbol_data;
  constexpr size_t kFirstKey = 4 + 4 + 19 * 8;
  invalid[kFirstKey + 2] =
      '\x7f';  // Break ㄱ while keeping it first in key order.
  EXPECT_FALSE(SymbolTable::Open(invalid));
}

TEST(BinaryFormatTest, RejectsMalformedUtf8InSymbolValue) {
  const auto matches = symbols->Lookup("ㄱ");
  ASSERT_FALSE(matches.empty());
  const size_t offset = matches[0].data() - symbol_data.data();
  std::string invalid = symbol_data;
  invalid[offset] = '\xff';
  EXPECT_FALSE(SymbolTable::Open(invalid));
}

TEST(BinaryFormatTest, RejectsMalformedUtf8InBothHanjaAnnotationFields) {
  const auto matches = dictionary->LookupExact("학");
  ASSERT_FALSE(matches.empty());
  ASSERT_FALSE(matches[0].annotation.empty());
  const auto labels = dictionary->LookupAnnotations("學");
  ASSERT_FALSE(labels.empty());
  ASSERT_FALSE(labels[0].text.empty());
  for (std::string_view label : {matches[0].annotation, labels[0].text}) {
    const size_t offset = label.data() - hanja_data.data();
    std::string invalid = hanja_data;
    // Encode an isolated UTF-16 surrogate in the first three bytes.
    invalid.replace(offset, 3, "\xed\xa0\x80");
    EXPECT_FALSE(Dictionary::Open(invalid));
  }
}

}  // namespace

int RunTests(int argc, char** argv) {
  testing::InitGoogleTest(&argc, argv);
  using rules_cc::cc::runfiles::Runfiles;
  const std::unique_ptr<Runfiles> runfiles(Runfiles::CreateForTest());
  if (!runfiles || argc != 3) {
    std::cerr << "Expected two table runfile paths\n";
    return 1;
  }
  hanja_data = ReadDataFile(*runfiles, argv[1]);
  symbol_data = ReadDataFile(*runfiles, argv[2]);
  dictionary = Dictionary::Open(hanja_data);
  symbols = SymbolTable::Open(symbol_data);
  if (!dictionary || !symbols) {
    std::cerr << "Could not open generated table data\n";
    return 1;
  }
  return RUN_ALL_TESTS();
}

}  // namespace mozc::hanja

int main(int argc, char** argv) { return mozc::hanja::RunTests(argc, argv); }
