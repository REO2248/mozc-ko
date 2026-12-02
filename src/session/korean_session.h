// Copyright 2026, mozc-ko contributors.
// SPDX-License-Identifier: BSD-3-Clause

#ifndef MOZC_SESSION_KOREAN_SESSION_H_
#define MOZC_SESSION_KOREAN_SESSION_H_

#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "hangul/engine.h"
#include "hanja/dictionary.h"
#include "hanja/history.h"

namespace mozc {

enum class KoreanLayout { kDubeolsik, kSebeolsik390, kSebeolsikFinal };

// Physical keys reach the layout only after the host classifies IME commands,
// shortcuts and navigation. The host owns the activated state.
class KoreanSession {
 public:
  struct Key {
    enum class Kind {
      kPhysical,
      kBackspace,
      kSpace,
      kEnter,
      kBoundary,
      kModifier,
      kKeyUp,
      kToggle,
      kHanja,
    };

    enum class CandidateAction {
      kNone,
      kCancel,
      kPrevious,
      kNext,
      kPreviousPage,
      kNextPage,
      kSelectNumber,
    };

    Kind kind;
    uint8_t scan_code = 0;
    bool extended = false;
    bool shift = false;
    bool repeat = false;
    CandidateAction candidate_action = CandidateAction::kNone;
    uint8_t candidate_number = 0;
  };

  struct HanjaRequest {
    std::string_view reading;
    const hanja::Dictionary* dictionary = nullptr;
    const hanja::SymbolTable* symbols = nullptr;
    std::shared_ptr<const hanja::History> history;
    bool learn = false;
  };

  struct Candidate {
    std::string text;
    std::string annotation;
  };

  struct HanjaCommit {
    std::string original;
    std::vector<hanja::Choice> choices;
    std::shared_ptr<const hanja::History> history;
  };

  struct Output : hangul::Result {
    bool toggle = false;
    bool hanja_ui_only = false;
    std::optional<HanjaCommit> hanja_commit;
  };

  static constexpr size_t kHanjaPageSize = 9;
  static constexpr size_t kMaxHanjaReading = 32;

  explicit KoreanSession(KoreanLayout layout);

  // TSF's test-key callback can request a subsequent key callback for an
  // unused key when the IME must first commit an existing composition.
  bool NeedsKey(const Key& key, bool active) const;
  Output SendKey(const Key& key, bool active,
                 const HanjaRequest* request = nullptr);
  const std::vector<Candidate>* candidates() const;
  size_t candidate_index() const;
  std::string_view candidate_reading() const;
  void MarkHanjaPresented();
  bool DiscardStaleHanja();
  void CancelHanja() { conversion_.reset(); }
  std::string Preedit() const { return engine_.Preedit(); }
  bool IsComposing() const { return engine_.IsComposing(); }
  void Reset() {
    engine_.Reset();
    CancelHanja();
  }

 private:
  struct Conversion {
    std::string original;
    std::string normalized;
    std::vector<size_t> original_offsets;
    const hanja::Dictionary* dictionary = nullptr;
    std::shared_ptr<const hanja::History> history;
    std::shared_ptr<const std::vector<Candidate>> rows;
    size_t focused = 0;
    size_t offset = 0;
    bool presented = false;
    bool per_character = false;
    bool learn = false;
    std::string replacement;
    std::vector<hanja::Choice> choices;
  };

  bool StartHanja(const HanjaRequest& request);
  std::vector<Candidate> LookupHanja(std::string_view reading) const;
  std::string_view OriginalSyllable() const;
  bool AdvanceHanja();
  Output SelectHanja(size_t index);
  std::optional<Output> HandleHanjaKey(const Key& key, bool active,
                                       const HanjaRequest* request);

  hangul::Engine engine_;
  std::optional<Conversion> conversion_;
};

}  // namespace mozc

#endif  // MOZC_SESSION_KOREAN_SESSION_H_
