// Copyright 2026, mozc-ko contributors.
// SPDX-License-Identifier: BSD-3-Clause

#include "session/korean_user_dictionary.h"

#ifdef _WIN32
#include <windows.h>
#endif

#include <algorithm>
#include <atomic>
#include <chrono>
#include <mutex>
#include <optional>
#include <thread>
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
  size_t next_different = 0;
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
    for (size_t i = rows->size(); i > 0; --i) {
      auto& row = (*rows)[i - 1];
      row.next_different =
          i < rows->size() && row.candidate.text == (*rows)[i].candidate.text
              ? (*rows)[i].next_different
              : i;
    }
  }
  return index;
}

}  // namespace

struct KoreanUserDictionary::State {
  explicit State(std::string path) : filename(std::move(path)) {}

  void Refresh() {
    // Retire snapshots on the worker, including when a lookup still holds
    // the old snapshot at the time of publication.
    std::erase_if(retired, [](const auto& previous) {
      return previous.use_count() == 1;
    });
    const auto modified = FileUtil::GetModificationTime(filename);
    if (!modified.ok()) {
      if (absl::IsNotFound(modified.status())) {
        Publish(nullptr);
        last_modified.reset();
      }
      return;
    }
    if (last_modified == *modified) {
      return;
    }
    UserDictionaryStorage file(filename);
    if (file.Load().ok()) {
      Publish(BuildIndex(file));
      last_modified = *modified;
    }
  }

  static void Schedule(const std::shared_ptr<State>& state) {
    const auto now = std::chrono::steady_clock::now();
    std::unique_lock lock(state->mutex, std::try_to_lock);
    if (!lock || now < state->next_check || state->pending.exchange(true)) {
      return;
    }
    state->next_check = now + std::chrono::seconds(1);
#ifdef _WIN32
    // TSF runs inside a DLL that the host can unload while work is pending.
    HMODULE module = nullptr;
    if (::GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS,
                             reinterpret_cast<LPCWSTR>(&Run), &module)) {
      auto args = std::make_unique<Work>(Work{state, module});
      if (::TrySubmitThreadpoolCallback(&Run, args.get(), nullptr)) {
        args.release();
        return;
      }
      ::FreeLibrary(module);
    }
    state->pending.store(false);
#else
    std::thread([state] {
      state->Refresh();
      state->pending.store(false);
    }).detach();
#endif
  }

 private:
  void Publish(std::shared_ptr<const Index> replacement) {
    if (auto previous = index.exchange(std::move(replacement))) {
      retired.push_back(std::move(previous));
    }
  }

#ifdef _WIN32
  struct Work {
    std::shared_ptr<State> state;
    HMODULE module;
  };
  static void CALLBACK Run(PTP_CALLBACK_INSTANCE instance, void* work) {
    std::unique_ptr<Work> args(static_cast<Work*>(work));
    ::FreeLibraryWhenCallbackReturns(instance, args->module);
    args->state->Refresh();
    args->state->pending.store(false);
  }
#endif

  const std::string filename;
  std::mutex mutex;
  std::chrono::steady_clock::time_point next_check;
  std::atomic<bool> pending{false};
  std::optional<FileTimeStamp> last_modified;
  std::vector<std::shared_ptr<const Index>> retired;

 public:
  std::atomic<std::shared_ptr<const Index>> index;
};

KoreanUserDictionary::KoreanUserDictionary(std::string filename)
    : state_(std::make_shared<State>(std::move(filename))) {}

KoreanUserDictionary::~KoreanUserDictionary() = default;

std::shared_ptr<KoreanUserDictionary>
KoreanUserDictionary::ForCurrentProfile() {
  static const auto dictionary = std::make_shared<KoreanUserDictionary>(
      UserDictionaryStorage::GetDefaultUserDictionaryFileName());
  State::Schedule(dictionary->state_);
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
  const auto index = state_->index.load();
  State::Schedule(state_);
  if (!index) {
    return {};
  }
  const auto& rows =
      match == Match::kNextWord ? index->continuations : index->readings;
  const auto first =
      std::ranges::lower_bound(rows, normalized, {}, &Row::reading);
  std::vector<Candidate> result;
  std::unordered_set<std::string_view> seen;
  // A short prefix can match a large imported dictionary, including entries
  // with the same replacement. Bound the number of rows visited on each key.
  constexpr size_t kMaxPredictionScan = 256;
  const size_t max_scan = match == Match::kExact
                              ? user_dictionary::kMaxKoreanEntriesPerReading
                              : kMaxPredictionScan;
  size_t scanned = 0;
  for (size_t i = first - rows.begin();
       i < rows.size() && result.size() < limit && scanned < max_scan;
       ++scanned) {
    const Row& row = rows[i];
    if (match == Match::kPrefix ? !row.reading.starts_with(normalized)
                                : row.reading != normalized) {
      break;
    }
    if ((match == Match::kNextWord || row.candidate.text != reading) &&
        seen.insert(row.candidate.text).second) {
      result.push_back(row.candidate);
    }
    i = row.next_different;
  }
  return result;
}

}  // namespace mozc
