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
#include "session/korean_suggestions.h"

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
      kRepair,
    };

    enum class CandidateAction {
      kNone,
      kCancel,
      kPrevious,
      kNext,
      kPreviousPage,
      kNextPage,
      kSelectNumber,
      kTab,
    };

    Kind kind;
    uint8_t scan_code = 0;
    bool extended = false;
    bool shift = false;
    bool repeat = false;
    bool horizontal_arrow = false;
    CandidateAction candidate_action = CandidateAction::kNone;
    uint8_t candidate_number = 0;
  };

  struct HanjaRequest {
    std::string_view reading;
    const hanja::Dictionary* dictionary = nullptr;
    const hanja::SymbolTable* symbols = nullptr;
    std::shared_ptr<const hanja::History> history;
    bool learn = false;
    // Text outside the target, in document order. Hosts supply this only
    // when reading the surrounding ranges is permitted.
    std::string_view left_context;
    std::string_view right_context;
    // TSF supplies a watched snapshot and never checks its generation on
    // disk during a conversion.
    bool managed_history = false;
  };

  using Candidate = KoreanSuggestion;

  struct HanjaSpan {
    size_t begin;
    size_t end;
    bool operator==(const HanjaSpan&) const = default;
  };

  struct HanjaCommit {
    std::string original;
    std::vector<hanja::Choice> choices;
    std::shared_ptr<const hanja::History> history;
    std::optional<HanjaSpan> span;
    std::string span_replacement;
    bool personalized = false;
  };

  struct Output : hangul::Result {
    bool toggle = false;
    bool hanja_ui_only = false;
    std::optional<HanjaCommit> hanja_commit;
    bool suggestion_ui_only = false;
    std::optional<std::string> suggestion_original;
    std::optional<KoreanSuggestionModel::Learning> suggestion_learning;
    std::optional<KoreanSuggestionModel::Query> suggestion_query;
  };

  static constexpr size_t kHanjaPageSize = 9;
  static constexpr size_t kMaxHanjaReading = 32;

  explicit KoreanSession(KoreanLayout layout);
  // Hosts can prewarm the immutable conversion models during activation.
  static void PrepareHanjaModels();
  // Apply at a composition boundary. The caller owns the document preedit.
  void SetInputMethod(KoreanLayout layout, const hangul::Options& options);
  void EnableSuggestions(KoreanSuggestionOptions options);

  // TSF's test-key callback can request a subsequent key callback for an
  // unused key when the IME must first commit an existing composition.
  bool NeedsKey(const Key& key, bool active) const;
  Output SendKey(const Key& key, bool active,
                 const HanjaRequest* request = nullptr,
                 bool allow_suggestions = false,
                 std::string_view repair_word = {},
                 bool defer_suggestions = false);
  void RefreshSuggestions(KoreanSuggestionModel::Query query,
                          std::string_view preedit);
  void RevokeSuggestionPresentation() {
    if (suggestions_) suggestions_->presented = false;
  }
  const std::vector<Candidate>* candidates() const;
  size_t candidate_index() const;
  std::string_view candidate_reading() const;
  // Half-open byte offsets into the original eojeol for a noun conversion.
  std::optional<HanjaSpan> HanjaNounSpan() const;
  void MarkHanjaPresented();
  bool DiscardStaleHanja();
  bool HanjaHistoryIsCurrent(bool allowed,
                             const hanja::History* current = nullptr) const;
  void CancelHanja() { conversion_.reset(); }
  bool HasHanja() const { return conversion_.has_value(); }
  bool HasSuggestions() const { return suggestions_.has_value(); }
  bool SuggestionArmed() const { return suggestions_ && suggestions_->armed; }
  bool SuggestionIsRepair() const {
    return suggestions_ && suggestions_->repair;
  }
  bool SuggestionPresented() const {
    return suggestions_ && suggestions_->presented;
  }
  void CancelSuggestions() { suggestions_.reset(); }
  void ResetSuggestionContext();
  bool SuggestNumberOrDate(std::string_view word);
  const KoreanSuggestionModel* suggestion_model() const { return model_.get(); }
  std::string Preedit() const { return engine_.Preedit(); }
  bool IsComposing() const { return engine_.IsComposing(); }
  void Reset() {
    engine_.Reset();
    CancelHanja();
    ResetSuggestionContext();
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
    bool managed_history = false;
    std::vector<HanjaSpan> spans;
    std::vector<size_t> ambiguous_syllables;
    // A value equal to spans.size() identifies whole-word conversion.
    size_t span_index = 0;
    std::vector<std::string> context_words;
    std::string replacement;
    std::vector<hanja::Choice> choices;
  };

  bool StartHanja(const HanjaRequest& request);
  void FindHanjaSpans();
  bool ShowHanjaWord();
  void RankHanja(std::string_view reading, std::vector<Candidate>& rows) const;
  std::vector<Candidate> LookupHanja(std::string_view reading) const;
  std::string_view OriginalSyllable() const;
  bool AdvanceHanja();
  Output SelectHanja(size_t index);
  std::optional<Output> HandleHanjaKey(const Key& key, bool active,
                                       const HanjaRequest* request);

  struct Suggestions {
    std::string original;
    std::shared_ptr<const std::vector<Candidate>> rows;
    size_t focused = 0;
    bool presented = false;
    bool armed = false;
    bool host = false;
    bool repair = false;
  };
  Output SendCompositionKey(const Key& key, bool active,
                            const HanjaRequest* request);
  std::optional<Output> HandleSuggestionKey(const Key& key);
  bool ShowSuggestions(KoreanSuggestionModel::Query query,
                       std::string_view word, bool from_host = false);
  void UpdateSuggestions(const Key& key, Output& output);

  std::shared_ptr<const hangul::CompiledLayout> layout_;
  hangul::Engine engine_;
  std::optional<Conversion> conversion_;
  std::shared_ptr<const KoreanSuggestionModel> model_;
  std::optional<Suggestions> suggestions_;
  std::string word_prefix_;
  std::string previous_word_;
  std::string accepted_word_;
  std::vector<hangul::KeyStroke> strokes_;
  bool truncated_word_ = false;
  bool truncated_strokes_ = false;
};

}  // namespace mozc

#endif  // MOZC_SESSION_KOREAN_SESSION_H_
