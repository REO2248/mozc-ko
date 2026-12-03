// Copyright 2026, mozc-ko contributors.
// SPDX-License-Identifier: BSD-3-Clause

#ifndef MOZC_HANJA_HISTORY_H_
#define MOZC_HANJA_HISTORY_H_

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
  bool Save(const std::vector<Choice>& choices) const;
  static bool Clear();

 private:
  static History LoadUnlocked();

  std::optional<std::string> generation_;
  std::string path_;
  std::vector<Choice> choices_;
};

}  // namespace mozc::hanja

#endif  // MOZC_HANJA_HISTORY_H_
