// Copyright 2010-2021, Google Inc.
// All rights reserved.
//
// Redistribution and use in source and binary forms, with or without
// modification, are permitted provided that the following conditions are
// met:
//
//     * Redistributions of source code must retain the above copyright
// notice, this list of conditions and the following disclaimer.
//     * Redistributions in binary form must reproduce the above
// copyright notice, this list of conditions and the following disclaimer
// in the documentation and/or other materials provided with the
// distribution.
//     * Neither the name of Google Inc. nor the names of its
// contributors may be used to endorse or promote products derived from
// this software without specific prior written permission.
//
// THIS SOFTWARE IS PROVIDED BY THE COPYRIGHT HOLDERS AND CONTRIBUTORS
// "AS IS" AND ANY EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT
// LIMITED TO, THE IMPLIED WARRANTIES OF MERCHANTABILITY AND FITNESS FOR
// A PARTICULAR PURPOSE ARE DISCLAIMED. IN NO EVENT SHALL THE COPYRIGHT
// OWNER OR CONTRIBUTORS BE LIABLE FOR ANY DIRECT, INDIRECT, INCIDENTAL,
// SPECIAL, EXEMPLARY, OR CONSEQUENTIAL DAMAGES (INCLUDING, BUT NOT
// LIMITED TO, PROCUREMENT OF SUBSTITUTE GOODS OR SERVICES; LOSS OF USE,
// DATA, OR PROFITS; OR BUSINESS INTERRUPTION) HOWEVER CAUSED AND ON ANY
// THEORY OF LIABILITY, WHETHER IN CONTRACT, STRICT LIABILITY, OR TORT
// (INCLUDING NEGLIGENCE OR OTHERWISE) ARISING IN ANY WAY OUT OF THE USE
// OF THIS SOFTWARE, EVEN IF ADVISED OF THE POSSIBILITY OF SUCH DAMAGE.

#include "client/user_dictionary/user_dictionary_importer.h"

#include <algorithm>
#include <cstddef>
#include <string>
#include <vector>

#include "absl/log/log_entry.h"
#include "absl/log/log_sink.h"
#include "absl/log/log_sink_registry.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/string_view.h"
#include "base/file_util.h"
#include "base/vlog.h"
#include "client/user_dictionary/user_dictionary_storage.h"
#include "dictionary/user_dictionary_util.h"
#include "protocol/user_dictionary_storage.pb.h"
#include "testing/gmock.h"
#include "testing/gunit.h"
#include "testing/mozctest.h"

namespace mozc {
namespace user_dictionary {
namespace {

class TestInputIterator : public InputIteratorInterface {
 public:
  TestInputIterator() : index_(0), is_available_(false), entries_(nullptr) {}

  bool IsAvailable() const override { return is_available_; }

  bool Next(RawEntry* entry) override {
    if (!is_available_) {
      return false;
    }
    if (index_ >= entries_->size()) {
      return false;
    }
    entry->key = (*entries_)[index_].key;
    entry->value = (*entries_)[index_].value;
    entry->pos = (*entries_)[index_].pos;
    entry->comment = (*entries_)[index_].comment;
    ++index_;
    return true;
  }

  void set_entries(const std::vector<RawEntry>* entries) { entries_ = entries; }

  void set_available(bool is_available) { is_available_ = is_available; }

 public:
  int index_;
  bool is_available_;
  const std::vector<RawEntry>* entries_;
};

}  // namespace

TEST(UserDictionaryImporter, KoreanNalgaesetCompactAndGrouped) {
  StringTextLineIterator iter(
      "한\t韓漢𠮷\r\n"
      "학교\r\n"
      "\t學校\t한자\r\n"
      "\t배움터");
  UserDictionary dictionary;
  ASSERT_OK(ImportFromTextLineIterator(NALGAESET, &iter, &dictionary));
  ASSERT_EQ(dictionary.entries_size(), 5);
  EXPECT_EQ(dictionary.entries(0).value(), "韓");
  EXPECT_EQ(dictionary.entries(1).value(), "漢");
  EXPECT_EQ(dictionary.entries(2).value(), "𠮷");
  EXPECT_EQ(dictionary.entries(3).key(), "학교");
  EXPECT_EQ(dictionary.entries(3).value(), "學校");
  EXPECT_EQ(dictionary.entries(3).comment(), "한자");
  EXPECT_EQ(dictionary.entries(4).value(), "배움터");
}

TEST(UserDictionaryImporter, KoreanTsvNormalizesAndRejectsInvalidEntries) {
  EXPECT_EQ(GuessEncodingType("학교\t학교\n"), UTF8);
  StringTextLineIterator iter(
      "학교\t學校\tNNP\t뜻\n"
      "학교\t學校\tNNP\t뜻\n"
      "학교 축제\t학교 祝祭\n"
      "がっこう\tSchool\tNNG\n"
      "학교\t school \tNOT_A_POS\n"
      "학교\tbad\x01\tNNG");
  UserDictionary dictionary;
  EXPECT_EQ(
      ImportFromTextLineIterator(KOREAN_TSV, &iter, &dictionary).raw_code(),
      ExtendedErrorCode::IMPORT_INVALID_ENTRIES);
  ASSERT_EQ(dictionary.entries_size(), 2);
  EXPECT_EQ(dictionary.entries(0).key(), "학교");
  EXPECT_EQ(dictionary.entries(0).korean_pos(), "NNP");
  EXPECT_EQ(dictionary.entries(1).value(), "학교 祝祭");
  EXPECT_EQ(dictionary.entries(1).korean_pos(), "NNG");
}

TEST(UserDictionaryImporter, RejectsOversizedAndExtraColumnsBeforeApplying) {
  const std::string input = "학교\t學校\tNNG\t뜻\textra\n" +
                            std::string(40000, 'x') + "\n학교\t배움터\tNNG";
  StringTextLineIterator iter(input);
  UserDictionary dictionary;
  ImportSummary summary;
  EXPECT_EQ(
      ImportFromTextLineIterator(IME_AUTO_DETECT, &iter, &dictionary, &summary)
          .raw_code(),
      ExtendedErrorCode::IMPORT_INVALID_ENTRIES);
  EXPECT_EQ(summary.invalid_rows, 2);
  EXPECT_EQ(summary.first_invalid_line, 1);
  ASSERT_EQ(dictionary.entries_size(), 1);
  EXPECT_EQ(dictionary.entries(0).value(), "배움터");

  const std::string compact = "한\t" + std::string(4097, 'a');
  StringTextLineIterator nalgaeset(compact);
  EXPECT_EQ(
      ImportFromTextLineIterator(NALGAESET, &nalgaeset, &dictionary).raw_code(),
      ExtendedErrorCode::IMPORT_INVALID_ENTRIES);
  EXPECT_EQ(dictionary.entries_size(), 1);
}

TEST(UserDictionaryImporter, ReadsUnicodeFilesAndRejectsBrokenInput) {
  const auto file = testing::MakeTempFileOrDie();
  const auto verify = [&](std::string_view bytes, EncodingType encoding,
                          EncodingType detected) {
    ASSERT_OK(FileUtil::SetContents(file.path(), bytes));
    ASSERT_OK_AND_ASSIGN(auto decoded, ReadDictionaryTextFile(
                                           file.path(), KOREAN_TSV, encoding));
    EXPECT_EQ(decoded.encoding, detected);
    StringTextLineIterator iter(decoded.text);
    UserDictionary dictionary;
    ASSERT_OK(ImportFromTextLineIterator(KOREAN_TSV, &iter, &dictionary));
    ASSERT_EQ(dictionary.entries_size(), 1);
    EXPECT_EQ(dictionary.entries(0).key(), "학교");
    EXPECT_EQ(dictionary.entries(0).value(), "𠮷");
  };
  verify("\xef\xbb\xbf학교\t𠮷", ENCODING_AUTO_DETECT, UTF8);
  const auto as_utf16 = [](bool big_endian) {
    std::string result;
    for (const char16_t unit : std::u16string_view(u"\ufeff학교\t𠮷")) {
      result.push_back(static_cast<char>(big_endian ? unit >> 8 : unit & 0xff));
      result.push_back(static_cast<char>(big_endian ? unit & 0xff : unit >> 8));
    }
    return result;
  };
  verify(as_utf16(false), ENCODING_AUTO_DETECT, UTF16);
  verify(as_utf16(true), ENCODING_AUTO_DETECT, UTF16_BE);
  verify(as_utf16(false).substr(2), UTF16, UTF16);
  verify(as_utf16(true).substr(2), UTF16_BE, UTF16_BE);

  for (const std::string bytes :
       {std::string("\xff\xfe\x01", 3), std::string("\xff\xfe\x00\xd8", 4)}) {
    ASSERT_OK(FileUtil::SetContents(file.path(), bytes));
    EXPECT_TRUE(absl::IsInvalidArgument(
        ReadDictionaryTextFile(file.path(), KOREAN_TSV, ENCODING_AUTO_DETECT)
            .status()));
  }
  ASSERT_OK(FileUtil::SetContents(
      file.path(), std::string(kMaxDictionaryLineBytes + 1, 'x')));
  EXPECT_TRUE(absl::IsResourceExhausted(
      ReadDictionaryTextFile(file.path(), KOREAN_TSV, UTF8).status()));
  ASSERT_OK(FileUtil::SetContents(
      file.path(), std::string(kMaxDictionaryTextBytes + 1, 'x')));
  EXPECT_TRUE(absl::IsResourceExhausted(
      ReadDictionaryTextFile(file.path(), KOREAN_TSV, UTF8).status()));
}

#ifdef _WIN32
TEST(UserDictionaryImporter, KoreanFilesDetectAndSelectCp949) {
  const auto file = testing::MakeTempFileOrDie();
  ASSERT_OK(
      FileUtil::SetContents(file.path(), "\xc7\xd0\xb1\xb3\t\xc7\xd0\xb1\xb3"));
  for (const auto encoding : {ENCODING_AUTO_DETECT, CP949}) {
    ASSERT_OK_AND_ASSIGN(auto decoded, ReadDictionaryTextFile(
                                           file.path(), KOREAN_TSV, encoding));
    EXPECT_EQ(decoded.encoding, CP949);
    EXPECT_EQ(decoded.text, "학교\t학교");
  }
  ASSERT_OK(FileUtil::SetContents(
      file.path(), "# \xc1\xd6\xbc\xae\n\xc7\xd0\xb1\xb3\t\xc7\xd0\xb1\xb3"));
  ASSERT_OK_AND_ASSIGN(
      const auto korean,
      ReadDictionaryTextFile(file.path(), IME_AUTO_DETECT, ENCODING_AUTO_DETECT,
                             LegacyEncodingDefault::kKorean));
  EXPECT_EQ(korean.encoding, CP949);
  EXPECT_EQ(korean.text, "# 주석\n학교\t학교");
  StringTextLineIterator lines(korean.text);
  UserDictionary dictionary;
  ASSERT_OK(ImportFromTextLineIterator(IME_AUTO_DETECT, &lines, &dictionary));
  ASSERT_EQ(dictionary.entries_size(), 1);
  EXPECT_EQ(dictionary.entries(0).key(), "학교");
  ASSERT_OK(FileUtil::SetContents(file.path(), "\xc7"));
  EXPECT_TRUE(absl::IsInvalidArgument(
      ReadDictionaryTextFile(file.path(), KOREAN_TSV, CP949).status()));
}

TEST(UserDictionaryImporter, JapaneseModeUsesShiftJisForAmbiguousLegacyText) {
  const auto file = testing::MakeTempFileOrDie();
  ASSERT_OK(FileUtil::SetContents(file.path(),
                                  "\x82\xaa\x82\xc1\x82\xb1\x82\xa4\t"
                                  "\x8a\x77\x8d\x5a\t\x96\xbc\x8e\x8c"));
  ASSERT_OK_AND_ASSIGN(
      const auto japanese,
      ReadDictionaryTextFile(file.path(), IME_AUTO_DETECT, ENCODING_AUTO_DETECT,
                             LegacyEncodingDefault::kJapanese));
  EXPECT_EQ(japanese.encoding, SHIFT_JIS);
  EXPECT_EQ(japanese.text, "がっこう\t学校\t名詞");
  ASSERT_OK_AND_ASSIGN(
      const auto explicit_choice,
      ReadDictionaryTextFile(file.path(), IME_AUTO_DETECT, SHIFT_JIS,
                             LegacyEncodingDefault::kKorean));
  EXPECT_EQ(explicit_choice.text, japanese.text);
  StringTextLineIterator lines(japanese.text);
  UserDictionary dictionary;
  ASSERT_OK(ImportFromTextLineIterator(IME_AUTO_DETECT, &lines, &dictionary));
  ASSERT_EQ(dictionary.entries_size(), 1);
  EXPECT_EQ(dictionary.entries(0).value(), "学校");
}
#endif

TEST(UserDictionaryImporter, DoesNotLogEntryTextAtVerboseLevel) {
  class Sink : public absl::LogSink {
   public:
    void Send(const absl::LogEntry& entry) override {
      messages.emplace_back(entry.text_message());
    }
    std::vector<std::string> messages;
  } sink;
  const int verbosity = internal::GetVLogLevel();
  internal::SetConfigVLogLevel(2);
  absl::AddLogSink(&sink);
  StringTextLineIterator iter(
      "학교\tPRIVATE_VALID_SURFACE\tNNG\tPRIVATE_COMMENT\n"
      "학교\tPRIVATE_INVALID_SURFACE\tPRIVATE_BAD_TAG");
  UserDictionary dictionary;
  const auto status = ImportFromTextLineIterator(MOZC, &iter, &dictionary);
  absl::RemoveLogSink(&sink);
  internal::SetConfigVLogLevel(verbosity);
  EXPECT_EQ(status.raw_code(), ExtendedErrorCode::IMPORT_INVALID_ENTRIES);
  EXPECT_EQ(dictionary.entries_size(), 1);
  for (const auto& message : sink.messages) {
    EXPECT_EQ(message.find("PRIVATE_"), std::string::npos);
    EXPECT_EQ(message.find("학교"), std::string::npos);
  }
}

TEST(UserDictionaryImporter, ImportFromNormalTextTest) {
  constexpr absl::string_view kInput =
      "きょうと\t京都\t名詞\n"
      "おおさか\t大阪\t地名*\n"  // suffix "*" is removed.
      "とうきょう\t東京\t地名\tコメント\n"
      "すずき\t鈴木\t人名\n"
      "あめりか\tアメリカ\t地名:en";

  StringTextLineIterator iter(kInput);
  user_dictionary::UserDictionary user_dic;

  EXPECT_OK(ImportFromTextLineIterator(MOZC, &iter, &user_dic));

  ASSERT_EQ(user_dic.entries_size(), 5);

  EXPECT_EQ(user_dic.entries(0).key(), "きょうと");
  EXPECT_EQ(user_dic.entries(0).value(), "京都");
  EXPECT_EQ(user_dic.entries(0).pos(), user_dictionary::UserDictionary::NOUN);
  EXPECT_EQ(user_dic.entries(0).comment(), "");
  EXPECT_EQ(user_dic.entries(0).locale(), "");

  EXPECT_EQ(user_dic.entries(1).key(), "おおさか");
  EXPECT_EQ(user_dic.entries(1).value(), "大阪");
  EXPECT_EQ(user_dic.entries(1).pos(),
            user_dictionary::UserDictionary::PLACE_NAME);
  EXPECT_EQ(user_dic.entries(1).comment(), "");
  EXPECT_EQ(user_dic.entries(1).locale(), "");

  EXPECT_EQ(user_dic.entries(2).key(), "とうきょう");
  EXPECT_EQ(user_dic.entries(2).value(), "東京");
  EXPECT_EQ(user_dic.entries(2).pos(),
            user_dictionary::UserDictionary::PLACE_NAME);
  EXPECT_EQ(user_dic.entries(2).comment(), "コメント");
  EXPECT_EQ(user_dic.entries(2).locale(), "");

  EXPECT_EQ(user_dic.entries(3).key(), "すずき");
  EXPECT_EQ(user_dic.entries(3).value(), "鈴木");
  EXPECT_EQ(user_dic.entries(3).pos(),
            user_dictionary::UserDictionary::PERSONAL_NAME);
  EXPECT_EQ(user_dic.entries(3).comment(), "");
  EXPECT_EQ(user_dic.entries(3).locale(), "");

  EXPECT_EQ(user_dic.entries(4).key(), "あめりか");
  EXPECT_EQ(user_dic.entries(4).value(), "アメリカ");
  EXPECT_EQ(user_dic.entries(4).pos(),
            user_dictionary::UserDictionary::PLACE_NAME);
  EXPECT_EQ(user_dic.entries(4).comment(), "");
  EXPECT_EQ(user_dic.entries(4).locale(), "en");
}

TEST(UserDictionaryImporter, ImportFromGboardTextTest) {
  constexpr absl::string_view kInput =
      "# Gboard Dictionary Version:1\n"
      "きょうと\t京都\tja-JP\n"
      "せかい\t世界\t\n"
      "あめりか\tアメリカ\ten\n";

  StringTextLineIterator iter(kInput);
  user_dictionary::UserDictionary user_dic;

  EXPECT_OK(ImportFromTextLineIterator(GBOARD_V1, &iter, &user_dic));

  ASSERT_EQ(user_dic.entries_size(), 3);

  EXPECT_EQ(user_dic.entries(0).key(), "きょうと");
  EXPECT_EQ(user_dic.entries(0).value(), "京都");
  EXPECT_EQ(user_dic.entries(0).pos(), user_dictionary::UserDictionary::NO_POS);
  EXPECT_EQ(user_dic.entries(0).comment(), "");
  EXPECT_EQ(user_dic.entries(0).locale(), "ja-JP");

  EXPECT_EQ(user_dic.entries(1).key(), "せかい");
  EXPECT_EQ(user_dic.entries(1).value(), "世界");
  EXPECT_EQ(user_dic.entries(1).pos(), user_dictionary::UserDictionary::NO_POS);
  EXPECT_EQ(user_dic.entries(1).comment(), "");
  EXPECT_EQ(user_dic.entries(1).locale(), "");

  EXPECT_EQ(user_dic.entries(2).key(), "あめりか");
  EXPECT_EQ(user_dic.entries(2).value(), "アメリカ");
  EXPECT_EQ(user_dic.entries(2).pos(), user_dictionary::UserDictionary::NO_POS);
  EXPECT_EQ(user_dic.entries(2).comment(), "");
  EXPECT_EQ(user_dic.entries(2).locale(), "en");
}

TEST(UserDictionaryImporter, ImportFromKotoeriTextTest) {
  constexpr absl::string_view kInput =
      "\"きょうと\","
      "\"京都\",\"名詞\"\n"
      "\"おおさか\","
      "\"大阪\",\"地名\"\n"
      "// last line";
  {
    StringTextLineIterator iter(kInput);
    user_dictionary::UserDictionary user_dic;

    EXPECT_EQ(ImportFromTextLineIterator(MOZC, &iter, &user_dic).raw_code(),
              IMPORT_NOT_SUPPORTED);

    EXPECT_EQ(user_dic.entries_size(), 0);
  }
  {
    StringTextLineIterator iter(kInput);
    user_dictionary::UserDictionary user_dic;

    EXPECT_OK(ImportFromTextLineIterator(KOTOERI, &iter, &user_dic));

    ASSERT_EQ(user_dic.entries_size(), 2);

    EXPECT_EQ(user_dic.entries(0).key(), "きょうと");
    EXPECT_EQ(user_dic.entries(0).value(), "京都");
    EXPECT_EQ(user_dic.entries(0).pos(), user_dictionary::UserDictionary::NOUN);

    EXPECT_EQ(user_dic.entries(1).key(), "おおさか");
    EXPECT_EQ(user_dic.entries(1).value(), "大阪");
    EXPECT_EQ(user_dic.entries(1).pos(),
              user_dictionary::UserDictionary::PLACE_NAME);
  }
}

TEST(UserDictionaryImporter, ImportSpecialPosTagTest) {
  constexpr absl::string_view kInput =
      "きょうと\t京都\tサジェストのみ\n"
      "おおさか\t大阪\t短縮よみ\n"
      "すずき\t鈴木\t品詞なし\n";
  {
    StringTextLineIterator iter(kInput);
    user_dictionary::UserDictionary user_dic;

    EXPECT_OK(ImportFromTextLineIterator(MOZC, &iter, &user_dic));

    ASSERT_EQ(user_dic.entries_size(), 3);

    EXPECT_EQ(user_dic.entries(0).key(), "きょうと");
    EXPECT_EQ(user_dic.entries(0).value(), "京都");
    EXPECT_EQ(user_dic.entries(0).pos(),
              user_dictionary::UserDictionary::SUGGESTION_ONLY);

    EXPECT_EQ(user_dic.entries(1).key(), "おおさか");
    EXPECT_EQ(user_dic.entries(1).value(), "大阪");
    EXPECT_EQ(user_dic.entries(1).pos(),
              user_dictionary::UserDictionary::ABBREVIATION);

    EXPECT_EQ(user_dic.entries(2).key(), "すずき");
    EXPECT_EQ(user_dic.entries(2).value(), "鈴木");
    EXPECT_EQ(user_dic.entries(2).pos(),
              user_dictionary::UserDictionary::NO_POS);
  }
}

TEST(UserDictionaryImporter, ImportFromCommentTextTest) {
  constexpr absl::string_view kInput =
      "きょうと\t京都\t名詞\n"
      "!おおさか\t大阪\t地名\n"
      "\n"
      "#とうきょう\t東京\t地名\tコメント\n"
      "すずき\t鈴木\t人名\n";
  {
    const std::string kMsImeInput(absl::StrCat("!Microsoft IME\n", kInput));
    StringTextLineIterator iter(kMsImeInput);
    user_dictionary::UserDictionary user_dic;

    EXPECT_OK(ImportFromTextLineIterator(MSIME, &iter, &user_dic));

    ASSERT_EQ(user_dic.entries_size(), 3);

    EXPECT_EQ(user_dic.entries(0).key(), "きょうと");
    EXPECT_EQ(user_dic.entries(0).value(), "京都");
    EXPECT_EQ(user_dic.entries(0).pos(), user_dictionary::UserDictionary::NOUN);

    EXPECT_EQ(user_dic.entries(1).key(), "#とうきょう");
    EXPECT_EQ(user_dic.entries(1).value(), "東京");
    EXPECT_EQ(user_dic.entries(1).pos(),
              user_dictionary::UserDictionary::PLACE_NAME);

    EXPECT_EQ(user_dic.entries(2).key(), "すずき");
    EXPECT_EQ(user_dic.entries(2).value(), "鈴木");
    EXPECT_EQ(user_dic.entries(2).pos(),
              user_dictionary::UserDictionary::PERSONAL_NAME);
  }
  {
    StringTextLineIterator iter(kInput);
    user_dictionary::UserDictionary user_dic;

    EXPECT_OK(ImportFromTextLineIterator(MOZC, &iter, &user_dic));

    ASSERT_EQ(user_dic.entries_size(), 3);

    EXPECT_EQ(user_dic.entries(0).key(), "きょうと");
    EXPECT_EQ(user_dic.entries(0).value(), "京都");
    EXPECT_EQ(user_dic.entries(0).pos(), user_dictionary::UserDictionary::NOUN);

    EXPECT_EQ(user_dic.entries(1).key(), "!おおさか");
    EXPECT_EQ(user_dic.entries(1).value(), "大阪");
    EXPECT_EQ(user_dic.entries(1).pos(),
              user_dictionary::UserDictionary::PLACE_NAME);

    EXPECT_EQ(user_dic.entries(2).key(), "すずき");
    EXPECT_EQ(user_dic.entries(2).value(), "鈴木");
    EXPECT_EQ(user_dic.entries(2).pos(),
              user_dictionary::UserDictionary::PERSONAL_NAME);
  }
}

TEST(UserDictionaryImporter, ImportFromInvalidTextTest) {
  constexpr absl::string_view kInput =
      "a"
      "\n"
      "東京\t\t地名\tコメント\n"
      "すずき\t鈴木\t人名\n";

  StringTextLineIterator iter(kInput);
  user_dictionary::UserDictionary user_dic;

  EXPECT_EQ(ImportFromTextLineIterator(MOZC, &iter, &user_dic).raw_code(),
            IMPORT_INVALID_ENTRIES);

  ASSERT_EQ(user_dic.entries_size(), 1);

  EXPECT_EQ(user_dic.entries(0).key(), "すずき");
  EXPECT_EQ(user_dic.entries(0).value(), "鈴木");
  EXPECT_EQ(user_dic.entries(0).pos(),
            user_dictionary::UserDictionary::PERSONAL_NAME);
}

TEST(UserDictionaryImporter, ImportFromIteratorInvalidTest) {
  TestInputIterator iter;
  user_dictionary::UserDictionary user_dic;
  EXPECT_FALSE(iter.IsAvailable());
  EXPECT_OK(ImportFromIterator(&iter, &user_dic));
}

TEST(UserDictionaryImporter, ImportFromIteratorAlreadyFullTest) {
  TestInputIterator iter;
  iter.set_available(true);
  user_dictionary::UserDictionary user_dic;

  std::vector<RawEntry> entries;
  {
    RawEntry entry;
    entry.key = "aa";
    entry.value = "aa";
    entry.pos = "名詞";
    entries.push_back(entry);
  }

  for (int i = 0; i < ::mozc::UserDictionaryStorage::max_entry_size(); ++i) {
    user_dic.add_entries();
  }

  iter.set_available(true);
  iter.set_entries(&entries);

  EXPECT_EQ(user_dic.entries_size(),
            ::mozc::UserDictionaryStorage::max_entry_size());

  EXPECT_TRUE(iter.IsAvailable());
  EXPECT_EQ(ImportFromIterator(&iter, &user_dic).raw_code(),
            IMPORT_TOO_MANY_WORDS);

  EXPECT_EQ(user_dic.entries_size(),
            ::mozc::UserDictionaryStorage::max_entry_size());
}

TEST(UserDictionaryImporter, ImportFromIteratorNormalTest) {
  TestInputIterator iter;
  user_dictionary::UserDictionary user_dic;

  static constexpr size_t kSizes[] = {10, 100, 1000, 5000, 12000};
  for (const size_t size : kSizes) {
    std::vector<RawEntry> entries;
    entries.reserve(size);
    for (size_t i = 0; i < size; ++i) {
      entries.push_back({
          .key = absl::StrCat("key", i),
          .value = absl::StrCat("value", i),
          .pos = "名詞",
      });
    }

    iter.set_available(true);
    iter.set_entries(&entries);

    if (size <= ::mozc::UserDictionaryStorage::max_entry_size()) {
      EXPECT_OK(ImportFromIterator(&iter, &user_dic));
    } else {
      EXPECT_EQ(ImportFromIterator(&iter, &user_dic).raw_code(),
                IMPORT_TOO_MANY_WORDS);
    }

    const size_t valid_size =
        std::min(::mozc::UserDictionaryStorage::max_entry_size(), size);
    ASSERT_EQ(user_dic.entries_size(), valid_size);
    for (size_t i = 0; i < valid_size; ++i) {
      EXPECT_EQ(user_dic.entries(i).key(), entries[i].key);
      EXPECT_EQ(user_dic.entries(i).value(), entries[i].value);
      EXPECT_EQ(user_dic.entries(i).pos(),
                user_dictionary::UserDictionary::NOUN);
    }
  }
}

TEST(UserDictionaryImporter, ImportFromIteratorInvalidEntriesTest) {
  TestInputIterator iter;
  user_dictionary::UserDictionary user_dic;

  static constexpr size_t kSizes[] = {10, 100, 1000};
  for (const size_t size : kSizes) {
    std::vector<RawEntry> entries;
    entries.reserve(size);
    for (size_t i = 0; i < size; ++i) {
      absl::string_view pos;
      if (i % 2 == 0) {
        pos = "名詞";
      }
      entries.push_back({
          .key = absl::StrCat("key", i),
          .value = absl::StrCat("value", i),
          .pos = std::string(pos),
      });
    }

    iter.set_available(true);
    iter.set_entries(&entries);

    EXPECT_EQ(ImportFromIterator(&iter, &user_dic).raw_code(),
              IMPORT_INVALID_ENTRIES);
    EXPECT_EQ(user_dic.entries_size(), size / 2);
  }
}

TEST(UserDictionaryImporter, ImportFromIteratorDupTest) {
  TestInputIterator iter;
  iter.set_available(true);
  user_dictionary::UserDictionary user_dic;

  {
    auto* entry = user_dic.add_entries();
    entry->set_key("aa");
    entry->set_value("aa");
    entry->set_pos(user_dictionary::UserDictionary::NOUN);
  }

  std::vector<RawEntry> entries;

  {
    RawEntry entry;
    entry.key = "aa";
    entry.value = "aa";
    entry.pos = "名詞";
    entries.push_back(entry);
  }

  iter.set_entries(&entries);

  EXPECT_OK(ImportFromIterator(&iter, &user_dic));

  EXPECT_EQ(user_dic.entries_size(), 1);

  {
    RawEntry entry;
    entry.key = "bb";
    entry.value = "bb";
    entry.pos = "名詞";
    entries.push_back(entry);
  }

  iter.set_entries(&entries);

  EXPECT_OK(ImportFromIterator(&iter, &user_dic));

  EXPECT_EQ(user_dic.entries_size(), 2);

  EXPECT_OK(ImportFromIterator(&iter, &user_dic));

  EXPECT_EQ(user_dic.entries_size(), 2);
}

TEST(UserDictionaryImporter, GuessIMETypeTest) {
  EXPECT_EQ(GuessIMEType(""), NUM_IMES);

  EXPECT_EQ(GuessIMEType("!Microsoft IME Dictionary Tool"), MSIME);

  EXPECT_EQ(GuessIMEType("!!ATOK_TANGO_TEXT_HEADER_1"), ATOK);

  EXPECT_EQ(GuessIMEType("!!DICUT10"), NUM_IMES);

  EXPECT_EQ(GuessIMEType("!!DICUT"), NUM_IMES);

  EXPECT_EQ(GuessIMEType("!!DICUT11"), ATOK);

  EXPECT_EQ(GuessIMEType("!!DICUT17"), ATOK);

  EXPECT_EQ(GuessIMEType("!!DICUT20"), ATOK);

  EXPECT_EQ(GuessIMEType("\"foo\",\"bar\",\"buz\""), KOTOERI);

  EXPECT_EQ(GuessIMEType("\"comment\""), KOTOERI);

  EXPECT_EQ(GuessIMEType("foo\tbar\tbuz"), MOZC);

  EXPECT_EQ(GuessIMEType("foo\tbar"), MOZC);

  EXPECT_EQ(GuessIMEType("# Gboard Dictionary Version:1"), GBOARD_V1);

  EXPECT_EQ(GuessIMEType("foo"), NUM_IMES);
}

TEST(UserDictionaryImporter, DetermineFinalIMETypeTest) {
  EXPECT_EQ(DetermineFinalIMEType(IME_AUTO_DETECT, MSIME), MSIME);

  EXPECT_EQ(DetermineFinalIMEType(IME_AUTO_DETECT, ATOK), ATOK);

  EXPECT_EQ(DetermineFinalIMEType(IME_AUTO_DETECT, KOTOERI), KOTOERI);

  EXPECT_EQ(DetermineFinalIMEType(IME_AUTO_DETECT, GBOARD_V1), GBOARD_V1);

  EXPECT_EQ(DetermineFinalIMEType(IME_AUTO_DETECT, NUM_IMES), NUM_IMES);

  EXPECT_EQ(DetermineFinalIMEType(MOZC, MSIME), MOZC);

  EXPECT_EQ(DetermineFinalIMEType(MOZC, ATOK), MOZC);

  EXPECT_EQ(DetermineFinalIMEType(MOZC, KOTOERI), NUM_IMES);

  EXPECT_EQ(DetermineFinalIMEType(MSIME, MSIME), MSIME);

  EXPECT_EQ(DetermineFinalIMEType(ATOK, MSIME), NUM_IMES);

  EXPECT_EQ(DetermineFinalIMEType(ATOK, KOTOERI), NUM_IMES);
}

TEST(UserDictionaryImporter, GuessEncodingTypeTest) {
  {
    constexpr absl::string_view kStr = "これはテストです。";
    EXPECT_EQ(GuessEncodingType(kStr), UTF8);
  }
  {
    constexpr absl::string_view kStr = "私の名前は中野ですABC";
    EXPECT_EQ(GuessEncodingType(kStr), UTF8);
  }
  {
    constexpr absl::string_view kStr = "ABCDEFG abcdefg";
    EXPECT_EQ(GuessEncodingType(kStr), UTF8);
  }
  {
    constexpr absl::string_view kStr = "ハロー";
    EXPECT_EQ(GuessEncodingType(kStr), UTF8);
  }

  {
    // "よろしくお願いします" in Shift-JIS
    constexpr absl::string_view kStr =
        "\x82\xE6\x82\xEB\x82\xB5\x82\xAD"
        "\x82\xA8\x8A\xE8\x82\xA2\x82\xB5\x82\xDC\x82\xB7";
    EXPECT_EQ(GuessEncodingType(kStr), SHIFT_JIS);
  }

  {
    // "東京" in Shift-JIS
    constexpr absl::string_view kStr = "\x93\x8C\x8B\x9E";
    EXPECT_EQ(GuessEncodingType(kStr), SHIFT_JIS);
  }

  {
    // BOM of UTF-16
    constexpr absl::string_view kStr = "\xFF\xFE";
    EXPECT_EQ(GuessEncodingType(kStr), UTF16);
  }

  {
    // BOM of UTF-16
    constexpr absl::string_view kStr = "\xFE\xFF";
    EXPECT_EQ(GuessEncodingType(kStr), UTF16);
  }

  {
    // BOM of UTF-8
    constexpr absl::string_view kStr = "\xEF\xBB\xBF";
    EXPECT_EQ(GuessEncodingType(kStr), UTF8);
  }
}

TEST(UserDictionaryImporter, StringTextLineIterator) {
  std::string line;
  constexpr absl::string_view kTestData[] = {
      // Test for LF.
      "abcde\n"
      "fghij\n"
      "klmno",

      // Test for CR.
      "abcde\r"
      "fghij\r"
      "klmno",

      // Test for CRLF.
      "abcde\r\n"
      "fghij\r\n"
      "klmno",
  };

  for (const absl::string_view data : kTestData) {
    StringTextLineIterator iter(data);
    ASSERT_TRUE(iter.IsAvailable());
    ASSERT_TRUE(iter.Next(&line));
    EXPECT_EQ(line, "abcde");
    ASSERT_TRUE(iter.IsAvailable());
    ASSERT_TRUE(iter.Next(&line));

    EXPECT_EQ(line, "fghij");
    ASSERT_TRUE(iter.IsAvailable());
    ASSERT_TRUE(iter.Next(&line));
    EXPECT_EQ(line, "klmno");
    EXPECT_FALSE(iter.IsAvailable());
  }

  // Test empty line with CR.
  {
    constexpr absl::string_view kInput = "\r\rabcde";
    StringTextLineIterator iter(kInput);
    ASSERT_TRUE(iter.IsAvailable());
    ASSERT_TRUE(iter.Next(&line));
    EXPECT_EQ(line, "");
    ASSERT_TRUE(iter.IsAvailable());
    ASSERT_TRUE(iter.Next(&line));
    EXPECT_EQ(line, "");
    ASSERT_TRUE(iter.IsAvailable());
    ASSERT_TRUE(iter.Next(&line));
    EXPECT_EQ(line, "abcde");
    EXPECT_FALSE(iter.IsAvailable());
  }

  // Test empty line with LF.
  {
    constexpr absl::string_view kInput = "\n\nabcde";
    StringTextLineIterator iter(kInput);
    ASSERT_TRUE(iter.IsAvailable());
    ASSERT_TRUE(iter.Next(&line));
    EXPECT_EQ(line, "");
    ASSERT_TRUE(iter.IsAvailable());
    ASSERT_TRUE(iter.Next(&line));
    EXPECT_EQ(line, "");
    ASSERT_TRUE(iter.IsAvailable());
    ASSERT_TRUE(iter.Next(&line));
    EXPECT_EQ(line, "abcde");
    EXPECT_FALSE(iter.IsAvailable());
  }

  // Test empty line with CRLF.
  {
    constexpr absl::string_view kInput = "\r\n\r\nabcde";
    StringTextLineIterator iter(kInput);
    ASSERT_TRUE(iter.IsAvailable());
    ASSERT_TRUE(iter.Next(&line));
    EXPECT_EQ(line, "");
    ASSERT_TRUE(iter.IsAvailable());
    ASSERT_TRUE(iter.Next(&line));
    EXPECT_EQ(line, "");
    ASSERT_TRUE(iter.IsAvailable());
    ASSERT_TRUE(iter.Next(&line));
    EXPECT_EQ(line, "abcde");
    EXPECT_FALSE(iter.IsAvailable());
  }

  // Invalid empty line.
  // At the moment, \n\r is processed as two empty lines.
  {
    constexpr absl::string_view kInput = "\n\rabcde";
    StringTextLineIterator iter(kInput);
    ASSERT_TRUE(iter.IsAvailable());
    ASSERT_TRUE(iter.Next(&line));
    EXPECT_EQ(line, "");
    ASSERT_TRUE(iter.IsAvailable());
    ASSERT_TRUE(iter.Next(&line));
    EXPECT_EQ(line, "");
    ASSERT_TRUE(iter.IsAvailable());
    ASSERT_TRUE(iter.Next(&line));
    EXPECT_EQ(line, "abcde");
    EXPECT_FALSE(iter.IsAvailable());
  }
}

}  // namespace user_dictionary
}  // namespace mozc
