// Copyright 2026, mozc-ko contributors.
// SPDX-License-Identifier: BSD-3-Clause

#ifndef MOZC_SESSION_KOREAN_USER_DICTIONARY_H_
#define MOZC_SESSION_KOREAN_USER_DICTIONARY_H_

#include <cstddef>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace mozc {

// Shares the dictionary tool's file and refreshes after an atomic save.
class KoreanUserDictionary {
 public:
  enum class Match { kExact, kPrefix, kNextWord };
  struct Candidate {
    std::string text;
    std::string comment;
  };

  explicit KoreanUserDictionary(std::string filename);
  ~KoreanUserDictionary();
  static std::shared_ptr<KoreanUserDictionary> ForCurrentProfile();
  std::vector<Candidate> Lookup(Match match, std::string_view reading,
                                size_t limit) const;

 private:
  struct State;
  std::unique_ptr<State> state_;
};

}  // namespace mozc

#endif  // MOZC_SESSION_KOREAN_USER_DICTIONARY_H_
