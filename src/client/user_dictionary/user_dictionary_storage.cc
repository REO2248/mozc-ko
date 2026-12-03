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

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <ios>
#include <memory>
#include <ostream>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

#include "absl/cleanup/cleanup.h"
#include "absl/log/check.h"
#include "absl/log/log.h"
#include "absl/random/random.h"
#include "absl/status/status.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_format.h"
#include "absl/strings/string_view.h"
#include "base/file_stream.h"
#include "base/file_util.h"
#include "base/process_mutex.h"
#include "base/protobuf/coded_stream.h"
#include "base/protobuf/zero_copy_stream_impl.h"
#include "base/strings/unicode.h"
#include "dictionary/user_dictionary_util.h"
#include "dictionary/user_pos.h"
#include "protocol/user_dictionary_storage.pb.h"

namespace mozc {
namespace {

// 512MByte
// We expand the limit of serialized message from 64MB(default) to 512MB
constexpr size_t kDefaultTotalBytesLimit = 512 << 20;

// The limits of dictionary/entry size.
constexpr size_t kMaxDictionarySize = 100;
constexpr size_t kMaxEntrySize = 1000000;

using ReadingCounts = std::unordered_map<std::string, size_t>;

absl::Status CheckKoreanReadingLimit(
    const user_dictionary::UserDictionary::Entry& entry, int row,
    ReadingCounts& counts) {
  if (entry.has_korean_pos() &&
      ++counts[user_dictionary::NormalizeKoreanReading(entry.key())] >
          user_dictionary::kMaxKoreanEntriesPerReading) {
    return absl::ResourceExhaustedError(
        absl::StrCat("Korean readings support up to ",
                     user_dictionary::kMaxKoreanEntriesPerReading,
                     " entries across all dictionaries (row ", row, ")."));
  }
  return absl::OkStatus();
}

void AppendUtf16LE(std::string& out, std::string_view text) {
  const auto write_unit = [&out](char16_t unit) {
    out.push_back(static_cast<char>(unit & 0xff));
    out.push_back(static_cast<char>(unit >> 8));
  };
  for (char32_t c : Utf8AsChars32(text)) {
    if (c > 0xffff) {
      c -= 0x10000;
      write_unit(0xd800 + (c >> 10));
      write_unit(0xdc00 + (c & 0x3ff));
    } else {
      write_unit(c);
    }
  }
}

}  // namespace

using user_dictionary::ExtendedErrorCode;

// static
std::string UserDictionaryStorage::GetDefaultUserDictionaryFileName() {
  return user_dictionary::GetUserDictionaryFileName();
}

UserDictionaryStorage::UserDictionaryStorage()
    : UserDictionaryStorage::UserDictionaryStorage(
          UserDictionaryStorage::GetDefaultUserDictionaryFileName()) {}

UserDictionaryStorage::UserDictionaryStorage(std::string filename)
    : filename_(std::move(filename)),
      process_mutex_(
          std::make_unique<ProcessMutex>(FileUtil::Basename(filename_))) {}

UserDictionaryStorage::~UserDictionaryStorage() { UnLock(); }

// static
size_t UserDictionaryStorage::max_dictionary_size() {
  return kMaxDictionarySize;
}

// static
size_t UserDictionaryStorage::max_entry_size() { return kMaxEntrySize; }

absl::string_view UserDictionaryStorage::filename() const { return filename_; }

absl::Status UserDictionaryStorage::Exists() const {
  return FileUtil::FileExists(filename_);
}

absl::Status UserDictionaryStorage::LoadInternal(
    user_dictionary::UserDictionaryStorage& loaded) {
  InputFileStream ifs(filename_, std::ios::binary);

  if (!ifs) {
    absl::Status s = Exists();
    if (s.ok()) {
      return absl::UnknownError(absl::StrCat(
          filename_, " exists but cannot open it: ", s.ToString()));
    }
    return s;  // kNotFound error.
  }

  // Increase the maximum capacity of file size
  // from 64MB (default) to 512MB.
  // This is a tentative bug fix for http://b/2498675
  // TODO(taku): we have to introduce a restriction to
  // the file size and let user know "import failure" if user
  // wants to use more than 512MB.
  mozc::protobuf::io::IstreamInputStream zero_copy_input(&ifs);
  mozc::protobuf::io::CodedInputStream decoder(&zero_copy_input);
  decoder.SetTotalBytesLimit(kDefaultTotalBytesLimit);
  if (!loaded.ParseFromCodedStream(&decoder) ||
      !decoder.ConsumedEntireMessage() || !ifs.eof()) {
    return absl::DataLossError(
        "ParseFromCodedStream failed. File seems broken");
  }

  return absl::OkStatus();
}

absl::Status UserDictionaryStorage::Load() {
  user_dictionary::UserDictionaryStorage loaded;
  const absl::Status status = LoadInternal(loaded);
  load_failed_ = !status.ok() && !absl::IsNotFound(status);
  if (!status.ok()) {
    return status;
  }
  proto_.Swap(&loaded);

  // Check dictionary id here. if id is 0, assign random ID.
  for (int i = 0; i < proto_.dictionaries_size(); ++i) {
    const UserDictionary& dict = proto_.dictionaries(i);
    if (dict.id() == 0) {
      proto_.mutable_dictionaries(i)->set_id(CreateNewDictionaryId());
    }
  }

  return absl::OkStatus();
}

absl::Status UserDictionaryStorage::CheckSaveLimits(
    const user_dictionary::UserDictionaryStorage& proto, size_t max_bytes) {
  if (proto.dictionaries_size() > kMaxDictionarySize) {
    return absl::ResourceExhaustedError("Too many dictionaries.");
  }
  if (proto.ByteSizeLong() > std::min(max_bytes, kMaxSaveBytes)) {
    return absl::ResourceExhaustedError(
        "Dictionary exceeds the storage limit.");
  }
  ReadingCounts korean_reading_counts;
  for (const auto& dictionary : proto.dictionaries()) {
    if (dictionary.entries_size() > kMaxEntrySize) {
      return absl::ResourceExhaustedError("Too many dictionary entries.");
    }
    if (!strings::IsValidUtf8(dictionary.name())) {
      return absl::InvalidArgumentError("Invalid dictionary name encoding.");
    }
    for (int i = 0; i < dictionary.entries_size(); ++i) {
      const auto& entry = dictionary.entries(i);
      const bool valid_fields = entry.has_korean_pos()
                                    ? user_dictionary::ValidateEntry(entry).ok()
                                    : strings::IsValidUtf8(entry.key()) &&
                                          strings::IsValidUtf8(entry.value()) &&
                                          strings::IsValidUtf8(entry.comment());
      if (!valid_fields || !strings::IsValidUtf8(entry.locale())) {
        return absl::InvalidArgumentError(
            absl::StrCat("Invalid dictionary entry at row ", i + 1, "."));
      }
      if (auto limit =
              CheckKoreanReadingLimit(entry, i + 1, korean_reading_counts);
          !limit.ok()) {
        return limit;
      }
    }
  }
  return absl::OkStatus();
}

absl::Status UserDictionaryStorage::Save() const {
  if (!process_mutex_->locked()) {
    return absl::FailedPreconditionError(
        "Must be locked before saving the dictionary (SYNC_FAILURE)");
  }
  if (load_failed_) {
    return absl::FailedPreconditionError(
        "Dictionary cannot be overwritten after a failed read.");
  }
  if (auto status = CheckSaveLimits(proto_); !status.ok()) {
    return status;
  }

  const std::string tmp_filename = absl::StrCat(filename_, ".tmp");
  const absl::Cleanup clean_tmp = [&] {
    FileUtil::UnlinkIfExists(tmp_filename).IgnoreError();
  };
  {
    OutputFileStream ofs(tmp_filename,
                         std::ios::out | std::ios::binary | std::ios::trunc);
    if (!ofs) {
      return absl::PermissionDeniedError(absl::StrFormat(
          "Cannot open %s for write (SYNC_FAILURE)", tmp_filename));
    }

    if (!proto_.SerializeToOstream(&ofs)) {
      return absl::PermissionDeniedError(absl::StrFormat(
          "SerializeToOstream failed (SYNC_FAILURE); path = %s", tmp_filename));
    }

    ofs.close();
    if (ofs.fail()) {
      return absl::PermissionDeniedError(
          absl::StrFormat("Failed to close %s (SYNC_FAILURE)", tmp_filename));
    }
  }

  return FileUtil::AtomicRename(tmp_filename, filename_);
}

bool UserDictionaryStorage::Lock() {
  const bool locked = process_mutex_->Lock();
  LOG_IF(ERROR, !locked) << "Lock() failed";
  return locked;
}

bool UserDictionaryStorage::UnLock() { return process_mutex_->UnLock(); }

absl::Status UserDictionaryStorage::ExportDictionary(
    uint64_t dictionary_id, absl::string_view filename,
    UserDictionaryTextFormat format) const {
  const int index = GetUserDictionaryIndex(dictionary_id);
  if (index < 0) {
    return ToStatus(ExtendedErrorCode::UNKNOWN_DICTIONARY_ID);
  }

  const UserDictionary& dic = proto_.dictionaries(index);
  if (dic.entries_size() > kMaxEntrySize) {
    return absl::ResourceExhaustedError(
        "Too many dictionary entries to export.");
  }
  const bool tsv = format == UserDictionaryTextFormat::kTsv;
  const bool nalgaeset = format == UserDictionaryTextFormat::kNalgaeset;
  std::vector<const UserDictionaryEntry*> entries;
  entries.reserve(dic.entries_size());
  ReadingCounts korean_reading_counts;
  for (int i = 0; i < dic.entries_size(); ++i) {
    const auto& entry = dic.entries(i);
    if (!entry.has_korean_pos() && entry.key().empty() &&
        entry.value().empty() && entry.comment().empty()) {
      continue;  // Blank rows in the editor are drafts.
    }
    const auto validation = user_dictionary::ValidateEntry(entry);
    const bool legacy_default_pos =
        !entry.has_pos() && !entry.has_korean_pos() &&
        validation.raw_code() == ExtendedErrorCode::INVALID_POS_TYPE;
    if ((!validation.ok() && !legacy_default_pos) ||
        (tsv && entry.key().starts_with('#')) ||
        entry.key().find('\0') != std::string::npos ||
        entry.value().find('\0') != std::string::npos ||
        entry.comment().find('\0') != std::string::npos) {
      return absl::InvalidArgumentError(
          "The dictionary contains an entry that cannot be imported.");
    }
    if (!tsv && !entry.has_korean_pos()) {
      return absl::InvalidArgumentError(
          "This export format requires Korean entries.");
    }
    if (auto limit =
            CheckKoreanReadingLimit(entry, i + 1, korean_reading_counts);
        !limit.ok()) {
      return limit;
    }
    if (nalgaeset && (entry.key().find(' ') != std::string::npos ||
                      entry.value().find(' ') != std::string::npos)) {
      return absl::InvalidArgumentError(
          "Nalgaeset readings and candidates cannot contain spaces.");
    }
    entries.push_back(&entry);
  }

  std::string output;
  const absl::Status too_large = absl::ResourceExhaustedError(
      "Dictionary text exceeds the 8 MiB exchange limit.");
  const auto append_line = [&](std::string_view line,
                               std::string_view newline) {
    if (line.size() > kMaxDictionaryLineBytes) {
      return false;
    }
    if (tsv) {
      output.append(line).append(newline);
    } else {
      AppendUtf16LE(output, line);
      AppendUtf16LE(output, newline);
    }
    return output.size() <= kMaxDictionaryTextBytes;
  };
  if (tsv) {
#ifdef _WIN32
    constexpr std::string_view kNewline = "\r\n";
#else
    constexpr std::string_view kNewline = "\n";
#endif
    for (const auto* entry : entries) {
      const std::string_view pos =
          entry->has_korean_pos()
              ? std::string_view(entry->korean_pos())
              : dictionary::UserPos::GetStringPosType(entry->pos());
      if (!append_line(absl::StrCat(entry->key(), "\t", entry->value(), "\t",
                                    pos, "\t", entry->comment()),
                       kNewline)) {
        return too_large;
      }
    }
  } else {
    output.append("\xff\xfe", 2);
    if (!nalgaeset) {
      for (const auto* entry : entries) {
        if (!append_line(absl::StrCat(entry->key(), "\t", entry->value()),
                         "\r\n")) {
          return too_large;
        }
      }
    } else {
      std::stable_sort(entries.begin(), entries.end(),
                       [](const auto* left, const auto* right) {
                         return left->key() < right->key();
                       });
      for (auto it = entries.begin(); it != entries.end();) {
        const auto& reading = (*it)->key();
        const auto end = std::find_if(
            it, entries.end(),
            [&](const auto* entry) { return entry->key() != reading; });
        const bool compact = end - it <= kMaxNalgaesetCompactCandidates &&
                             std::all_of(it, end, [](const auto* entry) {
                               return entry->comment().empty() &&
                                      strings::CharsLen(entry->value()) == 1;
                             });
        if (compact) {
          std::string line = absl::StrCat(reading, "\t");
          for (; it != end; ++it) {
            line.append((*it)->value());
          }
          if (!append_line(line, "\r\n")) return too_large;
        } else {
          if (!append_line(reading, "\r\n")) return too_large;
          for (; it != end; ++it) {
            const auto* entry = *it;
            std::string line = absl::StrCat("\t", entry->value());
            if (!entry->comment().empty()) {
              absl::StrAppend(&line, "\t", entry->comment());
            }
            if (!append_line(line, "\r\n")) return too_large;
          }
        }
      }
    }
  }
  return FileUtil::SetContents(filename, output, std::ios::binary);
}

bool UserDictionaryStorage::IsStorageFull() const {
  return proto_.dictionaries_size() >= max_dictionary_size();
}

// static
bool UserDictionaryStorage::IsDictionaryFull(
    const user_dictionary::UserDictionary& dictionary) {
  return dictionary.entries_size() >= max_entry_size();
}

int UserDictionaryStorage::GetUserDictionaryIndex(
    uint64_t dictionary_id) const {
  for (int i = 0; i < proto_.dictionaries_size(); ++i) {
    if (proto_.dictionaries(i).id() == dictionary_id) {
      return i;
    }
  }

  return -1;
}

absl::StatusOr<uint64_t> UserDictionaryStorage::GetUserDictionaryId(
    absl::string_view dictionary_name) const {
  for (size_t i = 0; i < proto_.dictionaries_size(); ++i) {
    if (dictionary_name == proto_.dictionaries(i).name()) {
      return proto_.dictionaries(i).id();
    }
  }

  return absl::NotFoundError(
      absl::StrCat("Dictionary id is not found for ", dictionary_name));
}

user_dictionary::UserDictionary* UserDictionaryStorage::GetUserDictionary(
    uint64_t dictionary_id) {
  const int index = GetUserDictionaryIndex(dictionary_id);
  return index < 0 ? nullptr : proto_.mutable_dictionaries(index);
}

absl::Status UserDictionaryStorage::IsValidDictionaryName(
    absl::string_view dictionary_name) const {
  if (absl::Status status =
          user_dictionary::ValidateDictionaryName(dictionary_name);
      !status.ok()) {
    return status;
  }

  for (int i = 0; i < proto_.dictionaries_size(); ++i) {
    if (proto_.dictionaries(i).name() == dictionary_name) {
      LOG(ERROR) << "duplicated dictionary name";
      return ToStatus(ExtendedErrorCode::DICTIONARY_NAME_DUPLICATED);
    }
  }

  return absl::OkStatus();
}

uint64_t UserDictionaryStorage::CreateNewDictionaryId() const {
  static constexpr uint64_t kInvalidDictionaryId = 0;
  absl::BitGen gen;

  uint64_t id = kInvalidDictionaryId;
  while (id == kInvalidDictionaryId) {
    id = absl::Uniform<uint64_t>(gen);

    // Duplication check.
    for (int i = 0; i < proto_.dictionaries_size(); ++i) {
      if (proto_.dictionaries(i).id() == id) {
        // Duplicated id is found. So invalidate it to retry the generating.
        id = kInvalidDictionaryId;
        break;
      }
    }
  }

  return id;
}

absl::StatusOr<uint64_t> UserDictionaryStorage::CreateDictionary(
    absl::string_view dictionary_name) {
  if (absl::Status status = IsValidDictionaryName(dictionary_name);
      !status.ok()) {
    LOG(ERROR) << "Invalid dictionary name is passed";
    return status;
  }

  if (IsStorageFull()) {
    LOG(ERROR) << "too many dictionaries";
    return ToStatus(ExtendedErrorCode::DICTIONARY_SIZE_LIMIT_EXCEEDED);
  }

  UserDictionary* dictionary = proto_.add_dictionaries();
  if (!dictionary) {
    LOG(ERROR) << "add_dictionaries failed.";
    return ToStatus(ExtendedErrorCode::UNKNOWN_ERROR);
  }

  const uint64_t new_dictionary_id = CreateNewDictionaryId();
  dictionary->set_id(new_dictionary_id);
  dictionary->set_name(dictionary_name);

  return new_dictionary_id;
}

absl::Status UserDictionaryStorage::RenameDictionary(
    uint64_t dictionary_id, absl::string_view dictionary_name) {
  UserDictionary* dictionary = GetUserDictionary(dictionary_id);
  if (!dictionary) {
    return ToStatus(ExtendedErrorCode::UNKNOWN_DICTIONARY_ID);
  }

  if (dictionary->name() == dictionary_name) {
    return absl::OkStatus();
  }

  if (absl::Status status = IsValidDictionaryName(dictionary_name);
      !status.ok()) {
    LOG(ERROR) << "Invalid dictionary name is passed";
    return status;
  }

  dictionary->set_name(dictionary_name);

  return absl::OkStatus();
}

absl::Status UserDictionaryStorage::DeleteDictionary(uint64_t dictionary_id) {
  const int index = GetUserDictionaryIndex(dictionary_id);
  if (index < 0) {
    return ToStatus(ExtendedErrorCode::UNKNOWN_DICTIONARY_ID);
  }

  proto_.mutable_dictionaries()->DeleteSubrange(index, 1);

  return absl::OkStatus();
}

}  // namespace mozc
