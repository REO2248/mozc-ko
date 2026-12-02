// Copyright 2026, mozc-ko contributors.
// SPDX-License-Identifier: BSD-3-Clause

#include "hanja/history.h"

#include <algorithm>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "base/file_util.h"
#include "base/process_mutex.h"
#include "base/system_util.h"
#include "storage/encrypted_string_storage.h"

namespace mozc::hanja {
namespace {

constexpr int kHistorySize = 256;

std::string HistoryPath() {
  return FileUtil::JoinPath(SystemUtil::GetUserProfileDirectory(),
                            "hanja-history.db");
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
  History history;
  const std::string path = HistoryPath();
  std::string data;
  if (!FileUtil::FileExists(path).ok() ||
      !storage::EncryptedStringStorage(path).Load(&data)) {
    return history;
  }
  std::string_view rows(data);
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

bool History::Save(const std::vector<Choice>& choices) {
  if (choices.empty()) {
    return true;
  }
  ProcessMutex lock("hanja-history");
  if (!lock.Lock()) {
    return false;
  }
  auto history = Load();
  for (const auto& choice : choices) {
    if (choice.reading.find_first_of("\t\r\n") == std::string::npos &&
        choice.text.find_first_of("\t\r\n") == std::string::npos) {
      history.Remember(choice);
    }
  }
  std::string data;
  for (const auto& [reading, text] : history.choices_) {
    data.append(reading).append("\t").append(text).append("\n");
  }
  return storage::EncryptedStringStorage(HistoryPath()).Save(data);
}

bool History::Clear() {
  ProcessMutex lock("hanja-history");
  if (!lock.Lock()) {
    return false;
  }
  const std::string path = HistoryPath();
  // A failed atomic save can leave an encrypted temporary file.
  return FileUtil::UnlinkIfExists(path + ".tmp").ok() &&
         FileUtil::UnlinkIfExists(path).ok();
}

}  // namespace mozc::hanja
