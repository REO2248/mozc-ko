// Copyright 2026, mozc-ko contributors.
// SPDX-License-Identifier: BSD-3-Clause

#include "session/korean_user_dictionary.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <mutex>
#include <optional>
#include <unordered_set>
#include <utility>

#include "absl/status/status.h"
#include "base/file_util.h"
#include "client/user_dictionary/user_dictionary_storage.h"
#include "dictionary/user_dictionary_util.h"

namespace mozc {
namespace {

struct Row {
  std::string reading;
  KoreanUserDictionary::Candidate candidate;
};

struct Index {
  std::vector<Row> readings;
  std::vector<Row> continuations;
};

std::shared_ptr<const Index> BuildIndex(const UserDictionaryStorage& storage) {
  auto index = std::make_shared<Index>();
  for (const auto& dictionary : storage.GetProto().dictionaries()) {
    for (const auto& entry : dictionary.entries()) {
      if (!entry.has_korean_pos() ||
          !user_dictionary::ValidateEntry(entry).ok()) {
        continue;
      }
      std::string reading =
          user_dictionary::NormalizeKoreanReading(entry.key());
      const size_t space = reading.find(' ');
      if (space != reading.npos) {
        const std::string_view first(reading.data(), space + 1);
        if (entry.value().starts_with(first) &&
            entry.value().size() > first.size()) {
          index->continuations.push_back(
              {reading.substr(0, space),
               {entry.value().substr(first.size()), entry.comment()}});
        }
      }
      index->readings.push_back(
          {std::move(reading), {entry.value(), entry.comment()}});
    }
  }
  for (auto* rows : {&index->readings, &index->continuations}) {
    std::ranges::stable_sort(*rows, {}, &Row::reading);
  }
  return index;
}

}  // namespace

struct KoreanUserDictionary::State {
  explicit State(std::string path) : filename(std::move(path)) {}

  void Refresh() {
    const auto now = std::chrono::steady_clock::now();
    std::unique_lock lock(mutex, std::try_to_lock);
    if (!lock || now < next_check) {
      return;
    }
    next_check = now + std::chrono::seconds(1);
    const auto modified = FileUtil::GetModificationTime(filename);
    if (!modified.ok()) {
      if (absl::IsNotFound(modified.status())) {
        index.store(nullptr);
        last_modified.reset();
      }
      return;
    }
    if (last_modified == *modified) {
      return;
    }
    UserDictionaryStorage file(filename);
    if (file.Load().ok()) {
      index.store(BuildIndex(file));
      last_modified = *modified;
    }
  }

  const std::string filename;
  std::mutex mutex;
  std::chrono::steady_clock::time_point next_check;
  std::optional<FileTimeStamp> last_modified;
  std::atomic<std::shared_ptr<const Index>> index;
};

KoreanUserDictionary::KoreanUserDictionary(std::string filename)
    : state_(std::make_unique<State>(std::move(filename))) {}

KoreanUserDictionary::~KoreanUserDictionary() = default;

std::shared_ptr<KoreanUserDictionary>
KoreanUserDictionary::ForCurrentProfile() {
  static const auto dictionary = std::make_shared<KoreanUserDictionary>(
      UserDictionaryStorage::GetDefaultUserDictionaryFileName());
  return dictionary;
}

std::vector<KoreanUserDictionary::Candidate> KoreanUserDictionary::Lookup(
    Match match, std::string_view reading, size_t limit) const {
  if (limit == 0) {
    return {};
  }
  const std::string normalized =
      user_dictionary::NormalizeKoreanReading(reading);
  if (normalized.empty()) {
    return {};
  }
  state_->Refresh();
  const auto index = state_->index.load();
  if (!index) {
    return {};
  }
  const auto& rows =
      match == Match::kNextWord ? index->continuations : index->readings;
  const auto first =
      std::ranges::lower_bound(rows, normalized, {}, &Row::reading);
  std::vector<Candidate> result;
  std::unordered_set<std::string_view> seen;
  for (auto it = first; it != rows.end() && result.size() < limit; ++it) {
    if (match == Match::kPrefix ? !it->reading.starts_with(normalized)
                                : it->reading != normalized) {
      break;
    }
    if ((match == Match::kNextWord || it->candidate.text != reading) &&
        seen.insert(it->candidate.text).second) {
      result.push_back(it->candidate);
    }
  }
  return result;
}

}  // namespace mozc
