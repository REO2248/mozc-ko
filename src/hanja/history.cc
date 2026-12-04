// Copyright 2026, mozc-ko contributors.
// SPDX-License-Identifier: BSD-3-Clause

#include "hanja/history.h"

#include <algorithm>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/log/log.h"
#include "absl/status/status.h"
#include "absl/strings/escaping.h"
#include "base/file_util.h"
#include "base/process_mutex.h"
#include "base/random.h"
#include "base/system_util.h"
#include "storage/encrypted_string_storage.h"

namespace mozc::hanja {
namespace {

constexpr int kHistorySize = 256;

std::string HistoryPath() {
  return FileUtil::JoinPath(SystemUtil::GetUserProfileDirectory(),
                            "hanja-history.db");
}

std::optional<std::string> ReadGeneration(const std::string& path) {
  auto marker = FileUtil::GetContents(path + ".generation");
  if (absl::IsNotFound(marker.status())) {
    return "0";  // History written before generation tracking.
  }
  if (!marker.ok() || marker->size() != 32) {
    return std::nullopt;
  }
  return std::move(*marker);
}

}  // namespace

std::string_view History::Preferred(std::string_view reading) const {
  const auto it = std::ranges::find(choices_, reading, &Choice::reading);
  return it == choices_.end() ? std::string_view{} : it->text;
}

void History::Remember(Choice choice) {
  std::erase_if(choices_, [&](const Choice& existing) {
    return existing.reading == choice.reading;
  });
  choices_.push_back(std::move(choice));
  if (choices_.size() > kHistorySize) {
    choices_.erase(choices_.begin());
  }
}

History History::Load() {
  ProcessMutex lock("hanja-history");
  return lock.Lock() ? LoadUnlocked() : History{};
}

History History::ReadSnapshot() {
  auto history = LoadUnlocked();
  if (!history.generation_ || !history.IsCurrent()) return {};
  return history;
}

History History::LoadUnlocked() {
  History history;
  history.path_ = HistoryPath();
  history.generation_ = ReadGeneration(history.path_);
  if (!history.generation_) {
    return history;
  }
  const auto& path = history.path_;
  std::string data;
  if (!FileUtil::FileExists(path).ok() ||
      !storage::EncryptedStringStorage(path).Load(&data)) {
    return history;
  }
  std::string_view rows(data);
  if (rows.starts_with("generation ")) {
    const size_t end = rows.find('\n');
    if (end == std::string_view::npos ||
        rows.substr(11, end - 11) != *history.generation_) {
      return history;
    }
    rows.remove_prefix(end + 1);
  } else if (*history.generation_ != "0") {
    return history;
  }
  for (size_t end = rows.find('\n'); end != std::string_view::npos;
       end = rows.find('\n')) {
    const std::string_view row = rows.substr(0, end);
    const size_t tab = row.find('\t');
    if (tab != std::string_view::npos && tab > 0 && tab + 1 < row.size()) {
      history.Remember(
          {std::string(row.substr(0, tab)), std::string(row.substr(tab + 1))});
    }
    rows.remove_prefix(end + 1);
  }
  return history;
}

bool History::IsCurrent() const {
  return !generation_ ||
         (path_ == HistoryPath() && generation_ == ReadGeneration(path_));
}

bool History::SameSnapshotAs(const History& other) const {
  return path_ == other.path_ && generation_ == other.generation_;
}

bool History::Save(const std::vector<Choice>& choices) const {
  if (choices.empty()) {
    return true;
  }
  ProcessMutex lock("hanja-history");
  if (!lock.Lock()) {
    LOG(WARNING) << "Hanja history is locked";
    return false;
  }
  auto history = LoadUnlocked();
  if (!generation_ || path_ != history.path_) return true;
  if (!history.generation_) return false;  // Retry an unreadable generation.
  if (generation_ != history.generation_) {
    return true;  // A clear supersedes this conversion's choices.
  }
  for (const auto& choice : choices) {
    if (choice.reading.find_first_of("\t\r\n") == std::string::npos &&
        choice.text.find_first_of("\t\r\n") == std::string::npos) {
      history.Remember(choice);
    }
  }
  std::string data = "generation " + *generation_ + "\n";
  for (const auto& [reading, text] : history.choices_) {
    data.append(reading).append("\t").append(text).append("\n");
  }
  if (!storage::EncryptedStringStorage(history.path_).Save(data)) {
    LOG(WARNING) << "Could not save Hanja choice history";
    return false;
  }
  return true;
}

bool History::Clear() {
  ProcessMutex lock("hanja-history");
  if (!lock.Lock()) {
    return false;
  }
  const std::string path = HistoryPath();
  const std::string marker = path + ".generation";
  const std::string temporary_marker = marker + ".tmp";
  const std::string generation =
      absl::BytesToHexString(Random().ByteString(16));
  if (!FileUtil::SetContents(temporary_marker, generation).ok() ||
      !FileUtil::AtomicRename(temporary_marker, marker).ok()) {
    return false;
  }
  // The marker takes effect before deletion, even if a file stays locked.
  // A failed atomic save can leave an encrypted temporary file.
  return FileUtil::UnlinkIfExists(path + ".tmp").ok() &&
         FileUtil::UnlinkIfExists(path).ok();
}

void PendingChoices::Queue(std::shared_ptr<const History> snapshot,
                           const std::vector<Choice>& choices) {
  if (!snapshot || !snapshot->generation_ || choices.empty()) return;
  if (snapshot_ && (snapshot_->path_ != snapshot->path_ ||
                    snapshot_->generation_ != snapshot->generation_)) {
    choices_.clear();
  }
  snapshot_ = std::move(snapshot);
  for (const auto& choice : choices) {
    std::erase_if(choices_, [&](const Choice& queued) {
      return queued.reading == choice.reading;
    });
    choices_.push_back(choice);
    if (choices_.size() > kHistorySize) choices_.erase(choices_.begin());
  }
}

void PendingChoices::Flush(Policy policy) {
  if (!snapshot_ || policy == Policy::kUnconfirmed) return;
  if (policy == Policy::kEnabled && !snapshot_->Save(choices_)) return;
  choices_.clear();
  snapshot_.reset();
}

}  // namespace mozc::hanja
