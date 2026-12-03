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

#include "client/user_dictionary/user_dictionary_storage.h"

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <ios>
#include <iterator>
#include <random>
#include <string>
#include <string_view>
#include <vector>

#include "absl/log/check.h"
#include "absl/random/random.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "base/file/temp_dir.h"
#include "base/file_stream.h"
#include "base/file_util.h"
#include "base/mmap.h"
#include "base/port.h"
#include "base/random.h"
#include "base/system_util.h"
#include "client/user_dictionary/user_dictionary_importer.h"
#include "dictionary/user_dictionary_util.h"
#include "protocol/user_dictionary_storage.pb.h"
#include "testing/gmock.h"
#include "testing/gunit.h"
#include "testing/mozctest.h"
#include "testing/testing_util.h"

namespace mozc {
namespace {

#define EXPECT_NOT_OK(expr) EXPECT_FALSE((expr).ok())

using ::mozc::user_dictionary::ExtendedErrorCode;
using ::mozc::user_dictionary::UserDictionary;

class UserDictionaryStorageTest : public testing::TestWithTempUserProfile {
 protected:
  std::string GetUserDictionaryFile() {
    return FileUtil::JoinPath(SystemUtil::GetUserProfileDirectory(), "test.db");
  }
};

TEST_F(UserDictionaryStorageTest, FileTest) {
  const UserDictionaryStorage storage(GetUserDictionaryFile());
  EXPECT_EQ(GetUserDictionaryFile(), storage.filename());
  EXPECT_NOT_OK(storage.Exists());
}

TEST_F(UserDictionaryStorageTest, KoreanEntriesPersistAndRoundTripInTsv) {
  UserDictionaryStorage writer(GetUserDictionaryFile());
  ASSERT_TRUE(writer.Lock());
  ASSERT_OK_AND_ASSIGN(const uint64_t id, writer.CreateDictionary("내 사전"));
  user_dictionary::StringTextLineIterator input(
      "학교\t學校𠮷\tNNP\t설명\n"
      "인사\tHello there!\tIC\t");
  ASSERT_OK(user_dictionary::ImportFromTextLineIterator(
      user_dictionary::KOREAN_TSV, &input, writer.GetUserDictionary(id)));
  ASSERT_OK(writer.Save());

  UserDictionaryStorage reader(GetUserDictionaryFile());
  ASSERT_OK(reader.Load());
  ASSERT_NE(reader.GetUserDictionary(id), nullptr);
  EXPECT_EQ(reader.GetUserDictionary(id)->SerializeAsString(),
            writer.GetUserDictionary(id)->SerializeAsString());

  const std::string path = GetUserDictionaryFile() + ".tsv";
  ASSERT_OK(reader.ExportDictionary(id, path));
  ASSERT_OK_AND_ASSIGN(const std::string tsv, FileUtil::GetContents(path));
  user_dictionary::StringTextLineIterator output(tsv);
  UserDictionary imported;
  ASSERT_OK(user_dictionary::ImportFromTextLineIterator(
      user_dictionary::IME_AUTO_DETECT, &output, &imported));
  ASSERT_EQ(imported.entries_size(), 2);
  EXPECT_EQ(imported.entries(0).SerializeAsString(),
            reader.GetUserDictionary(id)->entries(0).SerializeAsString());
  EXPECT_EQ(imported.entries(1).SerializeAsString(),
            reader.GetUserDictionary(id)->entries(1).SerializeAsString());
}

TEST_F(UserDictionaryStorageTest, RejectedSaveLeavesMixedDictionaryIntact) {
  UserDictionaryStorage storage(GetUserDictionaryFile());
  ASSERT_TRUE(storage.Lock());
  ASSERT_OK_AND_ASSIGN(const uint64_t id, storage.CreateDictionary("Mixed"));
  auto* dictionary = storage.GetUserDictionary(id);
  auto* japanese = dictionary->add_entries();
  japanese->set_key("とうきょう");
  japanese->set_value("東京");
  japanese->set_pos(UserDictionary::PLACE_NAME);
  japanese->set_locale("ja");
  auto* korean = dictionary->add_entries();
  korean->set_key("학교");
  korean->set_value("學校");
  korean->set_korean_pos("NNG");
  ASSERT_OK(storage.Save());

  const auto& proto = storage.GetProto();
  EXPECT_TRUE(absl::IsResourceExhausted(
      UserDictionaryStorage::CheckSaveLimits(proto, proto.ByteSizeLong() - 1)));
  EXPECT_OK(
      UserDictionaryStorage::CheckSaveLimits(proto, proto.ByteSizeLong()));
  korean->set_value("잘못\xc2\x85된");
  EXPECT_TRUE(absl::IsInvalidArgument(storage.Save()));
  korean->set_value("學校");
  while (storage.GetProto().dictionaries_size() <=
         UserDictionaryStorage::max_dictionary_size()) {
    storage.GetProto().add_dictionaries();
  }
  EXPECT_TRUE(absl::IsResourceExhausted(storage.Save()));

  UserDictionaryStorage loaded(GetUserDictionaryFile());
  ASSERT_OK(loaded.Load());
  ASSERT_EQ(loaded.GetUserDictionary(id)->entries_size(), 2);
  EXPECT_EQ(loaded.GetUserDictionary(id)->entries(0).locale(), "ja");
  EXPECT_EQ(loaded.GetUserDictionary(id)->entries(1).value(), "學校");
  EXPECT_FALSE(FileUtil::FileExists(GetUserDictionaryFile() + ".tmp").ok());
}

TEST_F(UserDictionaryStorageTest, FailedLoadCannotReplaceCorruptFile) {
  const auto path = GetUserDictionaryFile();
  UserDictionaryStorage storage(path);
  ASSERT_TRUE(storage.Lock());
  ASSERT_OK_AND_ASSIGN(const auto id, storage.CreateDictionary("Original"));
  ASSERT_OK(storage.Save());
  ASSERT_OK_AND_ASSIGN(std::string bytes, FileUtil::GetContents(path));
  bytes += "\x12\x04\xff";
  ASSERT_OK(FileUtil::SetContents(path, bytes));
  EXPECT_TRUE(absl::IsDataLoss(storage.Load()));
  EXPECT_NE(storage.GetUserDictionary(id), nullptr);
  EXPECT_TRUE(absl::IsFailedPrecondition(storage.Save()));
  ASSERT_OK_AND_ASSIGN(const auto persisted, FileUtil::GetContents(path));
  EXPECT_EQ(bytes, persisted);
}

TEST_F(UserDictionaryStorageTest, SeededKoreanDictionaryFiles) {
  using Clock = std::chrono::steady_clock;
  constexpr auto kCallBudget = std::chrono::milliseconds(500);
  constexpr unsigned kSeed = 0x44494354;
  constexpr std::string_view kReadings[] = {"학교", "인사", "오늘"};
  constexpr std::string_view kValues[] = {"學校", "안녕하세요", "기록𠮷🙂"};
  std::mt19937 random(kSeed);
  const auto path = GetUserDictionaryFile();
  UserDictionaryStorage reader(path);
  for (int trial = 0; trial < 64; ++trial) {
    SCOPED_TRACE(absl::StrCat("seed=", kSeed, " trial=", trial));
    user_dictionary::UserDictionaryStorage file;
    auto* dictionary = file.add_dictionaries();
    dictionary->set_id(1);
    dictionary->set_name("내 사전");
    const size_t count = 1 + random() % 64;
    for (size_t i = 0; i < count; ++i) {
      auto* entry = dictionary->add_entries();
      entry->set_key(kReadings[random() % std::size(kReadings)]);
      entry->set_value(kValues[random() % std::size(kValues)]);
      entry->set_comment("설명 " + std::to_string(i));
      entry->set_korean_pos("NNP");
    }
    const std::string bytes = file.SerializeAsString();
    ASSERT_OK(FileUtil::SetContents(path, bytes));
    auto start = Clock::now();
    ASSERT_OK(reader.Load());
    ASSERT_LT(Clock::now() - start, kCallBudget);
    EXPECT_EQ(reader.GetProto().SerializeAsString(), bytes);

    // The only top-level dictionary is length-delimited, so cutting any of
    // its bytes (without removing the entire record) makes the file invalid.
    const size_t cut = 1 + random() % (bytes.size() - 1);
    ASSERT_OK(
        FileUtil::SetContents(path, std::string_view(bytes).substr(0, cut)));
    start = Clock::now();
    EXPECT_TRUE(absl::IsDataLoss(reader.Load()));
    ASSERT_LT(Clock::now() - start, kCallBudget);
    EXPECT_EQ(reader.GetProto().SerializeAsString(), bytes);
  }
}

TEST_F(UserDictionaryStorageTest, KoreanUnicodeTextExports) {
  UserDictionaryStorage storage(GetUserDictionaryFile());
  ASSERT_OK_AND_ASSIGN(const uint64_t id, storage.CreateDictionary("소장"));
  auto* dictionary = storage.GetUserDictionary(id);
  auto* entry = dictionary->add_entries();
  entry->set_key("학교");
  entry->set_value("學校𠮷");
  entry->set_korean_pos("NNG");
  entry->set_comment("뜻");
  const std::string path = GetUserDictionaryFile() + ".txt";
  const auto expect_bytes = [&](std::u16string_view expected) {
    std::string bytes;
    for (const char16_t c : expected) {
      bytes.push_back(static_cast<char>(c & 0xff));
      bytes.push_back(static_cast<char>(c >> 8));
    }
    ASSERT_OK_AND_ASSIGN(const std::string actual, FileUtil::GetContents(path));
    EXPECT_EQ(actual, bytes);
  };
  ASSERT_OK(storage.ExportDictionary(
      id, path, UserDictionaryTextFormat::kKoreanTwoColumn));
  expect_bytes(u"\ufeff학교\t學校𠮷\r\n");

  user_dictionary::StringTextLineIterator ms("학교\t學校𠮷\r\n");
  UserDictionary imported_ms;
  ASSERT_OK(user_dictionary::ImportFromTextLineIterator(
      user_dictionary::KOREAN_TWO_COLUMN, &ms, &imported_ms));
  ASSERT_EQ(imported_ms.entries_size(), 1);
  EXPECT_EQ(imported_ms.entries(0).key(), entry->key());
  EXPECT_EQ(imported_ms.entries(0).value(), entry->value());
  EXPECT_TRUE(imported_ms.entries(0).comment().empty());

  ASSERT_OK(
      storage.ExportDictionary(id, path, UserDictionaryTextFormat::kNalgaeset));
  expect_bytes(u"\ufeff학교\r\n\t學校𠮷\t뜻\r\n");
  user_dictionary::StringTextLineIterator nalgaeset("학교\r\n\t學校𠮷\t뜻\r\n");
  UserDictionary imported_nalgaeset;
  ASSERT_OK(user_dictionary::ImportFromTextLineIterator(
      user_dictionary::NALGAESET, &nalgaeset, &imported_nalgaeset));
  ASSERT_EQ(imported_nalgaeset.entries_size(), 1);
  EXPECT_EQ(imported_nalgaeset.entries(0).SerializeAsString(),
            entry->SerializeAsString());

  entry->set_value("공백 포함");
  EXPECT_FALSE(
      storage.ExportDictionary(id, path, UserDictionaryTextFormat::kNalgaeset)
          .ok());
  expect_bytes(u"\ufeff학교\r\n\t學校𠮷\t뜻\r\n");

  entry->set_value("韓");
  entry->clear_comment();
  for (size_t i = 0; i < user_dictionary::kMaxKoreanEntriesPerReading; ++i) {
    *dictionary->add_entries() = *entry;
  }
  EXPECT_TRUE(absl::IsResourceExhausted(storage.ExportDictionary(
      id, path, UserDictionaryTextFormat::kNalgaeset)));
  expect_bytes(u"\ufeff학교\r\n\t學校𠮷\t뜻\r\n");
}

TEST_F(UserDictionaryStorageTest, LargeTsvRoundTripAndExportByteLimit) {
  UserDictionaryStorage storage(GetUserDictionaryFile());
  ASSERT_OK_AND_ASSIGN(const auto id, storage.CreateDictionary("Large"));
  auto* dictionary = storage.GetUserDictionary(id);
  constexpr int kRows = 50001;
  for (int i = 0; i < kRows; ++i) {
    auto* entry = dictionary->add_entries();
    entry->set_key(absl::StrCat("よみ", i));
    entry->set_value(absl::StrCat("語", i));
    entry->set_pos(UserDictionary::NOUN);
  }
  const auto path = GetUserDictionaryFile() + ".tsv";
  ASSERT_OK(storage.ExportDictionary(id, path));
  ASSERT_OK_AND_ASSIGN(const auto decoded,
                       user_dictionary::ReadDictionaryTextFile(
                           path, user_dictionary::IME_AUTO_DETECT,
                           user_dictionary::ENCODING_AUTO_DETECT));
  user_dictionary::StringTextLineIterator lines(decoded.text);
  UserDictionary imported;
  ASSERT_OK(user_dictionary::ImportFromTextLineIterator(
      user_dictionary::IME_AUTO_DETECT, &lines, &imported));
  ASSERT_EQ(imported.entries_size(), kRows);
  EXPECT_EQ(imported.entries(kRows - 1).value(), "語50000");

  const std::string comment(256, 'x');
  for (auto& entry : *dictionary->mutable_entries()) {
    entry.set_comment(comment);
  }
  EXPECT_TRUE(absl::IsResourceExhausted(storage.ExportDictionary(id, path)));
  ASSERT_OK_AND_ASSIGN(const auto original, FileUtil::GetContents(path));
  EXPECT_EQ(original, decoded.text);
}

TEST_F(UserDictionaryStorageTest, KoreanReadingLimitAppliesAcrossDictionaries) {
  UserDictionaryStorage storage(GetUserDictionaryFile());
  ASSERT_TRUE(storage.Lock());
  ASSERT_OK_AND_ASSIGN(const auto id, storage.CreateDictionary("First"));
  auto* first = storage.GetUserDictionary(id);
  for (size_t i = 0; i < user_dictionary::kMaxKoreanEntriesPerReading; ++i) {
    auto* entry = first->add_entries();
    entry->set_key("학교");
    entry->set_value(absl::StrCat("후보", i));
    entry->set_korean_pos("NNG");
  }
  ASSERT_OK(storage.Save());
  ASSERT_OK_AND_ASSIGN(const auto other_id, storage.CreateDictionary("Second"));
  auto* extra = storage.GetUserDictionary(other_id)->add_entries();
  extra->set_key("학교");
  extra->set_value("새 후보");
  extra->set_korean_pos("NNG");
  EXPECT_TRUE(absl::IsResourceExhausted(storage.Save()));
  UserDictionaryStorage loaded(GetUserDictionaryFile());
  ASSERT_OK(loaded.Load());
  EXPECT_EQ(loaded.dictionaries_size(), 1);
  EXPECT_EQ(loaded.dictionaries(0).entries_size(),
            user_dictionary::kMaxKoreanEntriesPerReading);
}

TEST_F(UserDictionaryStorageTest, LockTest) {
  UserDictionaryStorage storage1(GetUserDictionaryFile());
  UserDictionaryStorage storage2(GetUserDictionaryFile());

  EXPECT_NOT_OK(storage1.Save());
  EXPECT_NOT_OK(storage2.Save());

  EXPECT_TRUE(storage1.Lock());
  EXPECT_FALSE(storage2.Lock());
  EXPECT_OK(storage1.Save());
  EXPECT_NOT_OK(storage2.Save());

  EXPECT_TRUE(storage1.UnLock());
  EXPECT_NOT_OK(storage1.Save());
  EXPECT_NOT_OK(storage2.Save());

  EXPECT_TRUE(storage2.Lock());
  EXPECT_NOT_OK(storage1.Save());
  EXPECT_OK(storage2.Save());
}

TEST_F(UserDictionaryStorageTest, BasicOperationsTest) {
  UserDictionaryStorage storage(GetUserDictionaryFile());
  EXPECT_NOT_OK(storage.Load());

  constexpr size_t kDictionariesSize = 3;
  uint64_t id[kDictionariesSize];

  const size_t dict_size = storage.GetProto().dictionaries_size();

  for (size_t i = 0; i < kDictionariesSize; ++i) {
    ASSERT_OK_AND_ASSIGN(id[i],
                         storage.CreateDictionary(absl::StrCat("test", i)));
    EXPECT_EQ(storage.GetProto().dictionaries_size(), i + 1 + dict_size);
  }

  for (size_t i = 0; i < kDictionariesSize; ++i) {
    EXPECT_EQ(storage.GetUserDictionaryIndex(id[i]), i + dict_size);
    EXPECT_EQ(storage.GetUserDictionaryIndex(id[i] + 1), -1);
  }

  for (size_t i = 0; i < kDictionariesSize; ++i) {
    EXPECT_EQ(storage.GetUserDictionary(id[i]),
              storage.GetProto().mutable_dictionaries(i + dict_size));
    EXPECT_EQ(storage.GetUserDictionary(id[i] + 1), nullptr);
  }

  // empty
  EXPECT_NOT_OK(storage.RenameDictionary(id[0], ""));

  // duplicated
  EXPECT_EQ(storage.CreateDictionary("test0").status().raw_code(),
            ExtendedErrorCode::DICTIONARY_NAME_DUPLICATED);

  // invalid id
  EXPECT_NOT_OK(storage.RenameDictionary(0, ""));

  // duplicated
  EXPECT_EQ(storage.RenameDictionary(id[0], "test1").raw_code(),
            ExtendedErrorCode::DICTIONARY_NAME_DUPLICATED);

  // no name
  EXPECT_OK(storage.RenameDictionary(id[0], "test0"));

  EXPECT_OK(storage.RenameDictionary(id[0], "renamed0"));
  EXPECT_EQ(storage.GetUserDictionary(id[0])->name(), "renamed0");

  // invalid id
  EXPECT_NOT_OK(storage.DeleteDictionary(0));

  EXPECT_OK(storage.DeleteDictionary(id[1]));
  EXPECT_EQ(storage.GetProto().dictionaries_size(),
            kDictionariesSize + dict_size - 1);
}

TEST_F(UserDictionaryStorageTest, DeleteTest) {
  UserDictionaryStorage storage(GetUserDictionaryFile());
  EXPECT_NOT_OK(storage.Load());
  absl::BitGen gen;

  // repeat 10 times
  for (int i = 0; i < 10; ++i) {
    storage.GetProto().Clear();
    std::vector<uint64_t> ids(100);
    for (size_t i = 0; i < ids.size(); ++i) {
      ASSERT_OK_AND_ASSIGN(ids[i],
                           storage.CreateDictionary(absl::StrCat("test", i)));
    }

    std::vector<uint64_t> alive;
    for (size_t i = 0; i < ids.size(); ++i) {
      if (absl::Bernoulli(gen, 1.0 / 3)) {  // 33%
        EXPECT_OK(storage.DeleteDictionary(ids[i]));
        continue;
      }
      alive.push_back(ids[i]);
    }

    EXPECT_EQ(storage.GetProto().dictionaries_size(), alive.size());

    for (size_t i = 0; i < alive.size(); ++i) {
      EXPECT_EQ(storage.GetProto().dictionaries(i).id(), alive[i]);
    }
  }
}

TEST_F(UserDictionaryStorageTest, ExportTest) {
  UserDictionaryStorage storage(GetUserDictionaryFile());
  ASSERT_OK_AND_ASSIGN(const uint64_t id, storage.CreateDictionary("test"));

  UserDictionaryStorage::UserDictionary* dic = storage.GetUserDictionary(id);
  EXPECT_TRUE(dic);

  for (size_t i = 0; i < 1000; ++i) {
    UserDictionaryStorage::UserDictionaryEntry* entry = dic->add_entries();
    const std::string prefix = std::to_string(static_cast<uint32_t>(i));
    // set empty fields randomly
    entry->set_key(prefix + "key");
    entry->set_value(prefix + "value");
    // "名詞"
    entry->set_pos(UserDictionary::NOUN);
    entry->set_comment(prefix + "comment");
  }

  TempDirectory temp_dir = testing::MakeTempDirectoryOrDie();
  const std::string export_file =
      FileUtil::JoinPath(temp_dir.path(), "export.txt");

  EXPECT_NOT_OK(storage.ExportDictionary(id + 1, export_file));
  EXPECT_OK(storage.ExportDictionary(id, export_file));

  std::string file_string;
  // Copy whole contents of the file into |file_string|.
  {
    InputFileStream ifs(export_file);
    CHECK(ifs);
    ifs.seekg(0, std::ios::end);
    file_string.resize(ifs.tellg());
    ifs.seekg(0, std::ios::beg);
    ifs.read(&file_string[0], file_string.size());
    ifs.close();
  }
  user_dictionary::StringTextLineIterator iter(file_string);

  UserDictionaryStorage::UserDictionary dic2;
  EXPECT_OK(ImportFromTextLineIterator(user_dictionary::MOZC, &iter, &dic2));

  dic2.set_id(id);
  dic2.set_name("test");

  EXPECT_EQ(absl::StrCat(*dic), absl::StrCat(dic2));
}

TEST_F(UserDictionaryStorageTest, SerializeTest) {
  // Repeat 20 times
  const std::string filepath = GetUserDictionaryFile();
  Random random;
  for (int n = 0; n < 20; ++n) {
    ASSERT_OK(FileUtil::UnlinkIfExists(filepath));
    UserDictionaryStorage storage1(filepath);

    {
      EXPECT_NOT_OK(storage1.Load()) << "n = " << n;
      const size_t dic_size =
          absl::Uniform(absl::IntervalClosed, random, 1, 50);

      for (size_t i = 0; i < dic_size; ++i) {
        EXPECT_OK(storage1.CreateDictionary(absl::StrCat("test", i)));
        const size_t entry_size =
            absl::Uniform(absl::IntervalClosed, random, 1, 100);
        for (size_t j = 0; j < entry_size; ++j) {
          UserDictionaryStorage::UserDictionary* dic =
              storage1.GetProto().mutable_dictionaries(i);
          UserDictionaryStorage::UserDictionaryEntry* entry =
              dic->add_entries();
          constexpr char32_t lo = ' ', hi = '~';
          entry->set_key(random.Utf8StringRandomLen(10, lo, hi));
          entry->set_value(random.Utf8StringRandomLen(10, lo, hi));
          entry->set_pos(UserDictionary::NOUN);
          entry->set_comment(random.Utf8StringRandomLen(10, lo, hi));
        }
      }

      EXPECT_TRUE(storage1.Lock()) << "n = " << n;
      EXPECT_OK(storage1.Save()) << "n = " << n;
      EXPECT_TRUE(storage1.UnLock()) << "n = " << n;
    }

    UserDictionaryStorage storage2(GetUserDictionaryFile());
    EXPECT_OK(storage2.Load()) << "n = " << n;

    EXPECT_EQ(absl::StrCat(storage2.GetProto()),
              absl::StrCat(storage1.GetProto()))
        << "n = " << n;
  }
}

TEST_F(UserDictionaryStorageTest, GetUserDictionaryIdTest) {
  UserDictionaryStorage storage(GetUserDictionaryFile());
  EXPECT_NOT_OK(storage.Load());

  constexpr size_t kDictionariesSize = 3;
  uint64_t id[kDictionariesSize];
  ASSERT_OK_AND_ASSIGN(id[0], storage.CreateDictionary("testA"));
  ASSERT_OK_AND_ASSIGN(id[1], storage.CreateDictionary("testB"));

  uint64_t ret_id[kDictionariesSize];
  ASSERT_OK_AND_ASSIGN(ret_id[0], storage.GetUserDictionaryId("testA"));
  ASSERT_OK_AND_ASSIGN(ret_id[1], storage.GetUserDictionaryId("testB"));
  EXPECT_NOT_OK(storage.GetUserDictionaryId("testC"));

  EXPECT_EQ(ret_id[0], id[0]);
  EXPECT_EQ(ret_id[1], id[1]);
}

TEST_F(UserDictionaryStorageTest, IsStorageFull) {
  UserDictionaryStorage storage;
  storage.GetProto().Clear();
  for (int i = 0; i < UserDictionaryStorage::max_dictionary_size(); ++i) {
    EXPECT_FALSE(storage.IsStorageFull());
    storage.GetProto().add_dictionaries();
  }

  EXPECT_TRUE(storage.IsStorageFull());
}

TEST_F(UserDictionaryStorageTest, IsDictionaryFull) {
  UserDictionary dictionary;
  for (int i = 0; i < UserDictionaryStorage::max_entry_size(); ++i) {
    EXPECT_FALSE(UserDictionaryStorage::IsDictionaryFull(dictionary));
    dictionary.add_entries();
  }

  EXPECT_TRUE(UserDictionaryStorage::IsDictionaryFull(dictionary));
}

TEST_F(UserDictionaryStorageTest, GetUserDictionary) {
  UserDictionaryStorage storage;
  storage.GetProto().add_dictionaries()->set_id(1);
  storage.GetProto().add_dictionaries()->set_id(2);

  EXPECT_EQ(storage.GetUserDictionary(1), &storage.dictionaries(0));
  EXPECT_EQ(storage.GetUserDictionary(2), &storage.dictionaries(1));
  EXPECT_EQ(storage.GetUserDictionary(-1), nullptr);
}

TEST_F(UserDictionaryStorageTest, GetUserDictionaryIndexById) {
  UserDictionaryStorage storage;
  storage.GetProto().add_dictionaries()->set_id(1);
  storage.GetProto().add_dictionaries()->set_id(2);

  EXPECT_EQ(storage.GetUserDictionaryIndex(1), 0);
  EXPECT_EQ(storage.GetUserDictionaryIndex(2), 1);

  // Return -1 for a failing case.
  EXPECT_EQ(storage.GetUserDictionaryIndex(100), -1);
}

TEST_F(UserDictionaryStorageTest, CreateDictionary) {
  UserDictionaryStorage storage;

  // Check dictionary validity.
  EXPECT_EQ(storage.CreateDictionary("").status().raw_code(),
            ExtendedErrorCode::DICTIONARY_NAME_EMPTY);

  // Check the limit of the number of dictionaries.
  storage.GetProto().Clear();
  for (int i = 0; i < UserDictionaryStorage::max_dictionary_size(); ++i) {
    storage.GetProto().add_dictionaries();
  }

  EXPECT_EQ(storage.CreateDictionary("new dictionary").status().raw_code(),
            ExtendedErrorCode::DICTIONARY_SIZE_LIMIT_EXCEEDED);

  storage.GetProto().Clear();
  ASSERT_OK_AND_ASSIGN(auto dictionary_id,
                       storage.CreateDictionary("new dictionary"));

  EXPECT_PROTO_PEQ(
      "dictionaries <\n"
      "  name: \"new dictionary\"\n"
      ">\n",
      storage.GetProto());
  EXPECT_EQ(storage.dictionaries(0).id(), dictionary_id);
}

TEST_F(UserDictionaryStorageTest, DeleteDictionary) {
  UserDictionaryStorage storage;
  auto& proto = storage.GetProto();
  proto.add_dictionaries()->set_id(1);
  proto.add_dictionaries()->set_id(2);

  // Simplest deleting case.
  ASSERT_OK(storage.DeleteDictionary(1));
  ASSERT_EQ(storage.dictionaries_size(), 1);
  EXPECT_EQ(storage.dictionaries(0).id(), 2);

  // Deletion for unknown dictionary should fail.
  proto.Clear();
  proto.add_dictionaries()->set_id(1);
  proto.add_dictionaries()->set_id(2);
  EXPECT_NOT_OK(storage.DeleteDictionary(100));
}

TEST_F(UserDictionaryStorageTest, Export) {
  constexpr int kDummyDictionaryId = 10;
  TempDirectory temp_dir = testing::MakeTempDirectoryOrDie();
  const std::string kPath =
      FileUtil::JoinPath(temp_dir.path(), "exported_file");

  {
    UserDictionaryStorage storage(GetUserDictionaryFile());
    {
      UserDictionary* dictionary = storage.GetProto().add_dictionaries();
      dictionary->set_id(kDummyDictionaryId);
      UserDictionary::Entry* entry = dictionary->add_entries();
      entry->set_key("key");
      entry->set_value("value");
      entry->set_pos(UserDictionary::NOUN);
      entry->set_comment("comment");
    }
    EXPECT_OK(storage.ExportDictionary(kDummyDictionaryId, kPath));
  }

  const absl::StatusOr<Mmap> mapped_data = Mmap::Map(kPath);
  ASSERT_OK(mapped_data) << mapped_data.status();

  // Make sure the exported format, especially that the pos is exported in
  // Japanese.
  constexpr absl::string_view expected_newline =
      port::IsWindows() ? "\r\n" : "\n";
  EXPECT_EQ(std::string(mapped_data->begin(), mapped_data->size()),
            absl::StrCat("key\tvalue\t名詞\tcomment", expected_newline));
}

}  // namespace
}  // namespace mozc
