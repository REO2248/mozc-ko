// Copyright 2026, mozc-ko contributors.
// SPDX-License-Identifier: BSD-3-Clause

#ifndef MOZC_HANJA_HISTORY_H_
#define MOZC_HANJA_HISTORY_H_

#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace mozc::hanja {

struct Choice {
  std::string reading;
  std::string text;
};

// The most recent explicit choice for each reading, in recency order.
class History {
 public:
  std::string_view Preferred(std::string_view reading) const;
  void Remember(Choice choice);

  // Read and modify the Mozc profile's encrypted Hanja history. Acquire a
  // nonblocking process lock so two TSF hosts cannot overwrite each other.
  static History Load();
  // An atomic-file snapshot for watched profiles. Does not create the lock
  // file, which would itself signal the profile's change notification.
  static History ReadSnapshot();
  bool IsCurrent() const;
  // True when both snapshots belong to the same history generation. A reload
  // that finds the history unchanged yields an equivalent snapshot, while
  // Clear starts a new generation.
  bool SameSnapshotAs(const History& other) const;
  bool Save(const std::vector<Choice>& choices) const;
  static bool Clear();

 private:
  friend class PendingChoices;
  static History LoadUnlocked();

  std::optional<std::string> generation_;
  std::string path_;
  std::vector<Choice> choices_;
};

// Selection batches retain the generation of the snapshot used to commit.
// A profile notification alone does not establish a settings change.
class PendingChoices {
 public:
  enum class Policy { kUnconfirmed, kDisabled, kEnabled };
  void Queue(std::shared_ptr<const History> snapshot,
             const std::vector<Choice>& choices);
  void Flush(Policy policy);

 private:
  std::shared_ptr<const History> snapshot_;
  std::vector<Choice> choices_;
};

}  // namespace mozc::hanja

#endif  // MOZC_HANJA_HISTORY_H_
