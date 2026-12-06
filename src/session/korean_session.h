// Copyright 2026, mozc-ko contributors.
// SPDX-License-Identifier: BSD-3-Clause

#ifndef MOZC_SESSION_KOREAN_SESSION_H_
#define MOZC_SESSION_KOREAN_SESSION_H_

#include <cstddef>
#include <cstdint>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "hangul/engine.h"
#include "hangul/keycode.h"
#include "hanja/dictionary.h"
#include "hanja/history.h"
#include "protocol/commands.pb.h"
#include "session/korean_hanja_rank.h"
#include "session/korean_suggestions.h"

namespace mozc {

enum class KoreanLayout {
  kDubeolsik,
  kSebeolsik390,
  kSebeolsikFinal,
  kDubeolsikOld,
  kSebeolsikOld,
  kShinSebeolsikP2,
  kShinSebeolsik2012,
  kSebeolsik2014,
  kDubeolsikKukgyu,
};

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
      kRespace,
      kRepair,
      kToggleNoSpace,
      kHostShortcut,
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
    // Stable KeyboardEvent.code from hosts with native physical key mapping.
    std::string_view physical_code;
    std::string_view PhysicalCode() const {
      return physical_code.empty()
                 ? hangul::CodeFromWindowsScanCode(scan_code, extended)
                 : physical_code;
    }
    enum class SpacingEdit { kNone, kCaretLeft, kCaretRight, kSplit, kJoin };
    SpacingEdit spacing_edit = SpacingEdit::kNone;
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
    bool spacing = false;
  };

  struct Output : hangul::Result {
    bool toggle = false;
    bool hanja_ui_only = false;
    std::optional<HanjaCommit> hanja_commit;
    bool suggestion_ui_only = false;
    std::optional<std::string> suggestion_original;
    std::optional<KoreanSuggestionModel::Learning> suggestion_learning;
    std::optional<KoreanSuggestionModel::Query> suggestion_query;
    std::optional<std::string> suggestion_word;
    std::optional<commands::Preedit> segmented_preedit;
  };

  static constexpr size_t kHanjaPageSize = 9;
  static constexpr size_t kMaxHanjaReading = 32;
  static constexpr size_t kMaxNoSpaceSyllables = 128;

  explicit KoreanSession(KoreanLayout layout);
  // Hosts can prewarm the immutable conversion models during activation.
  static void PrepareHanjaModels();
  // Apply at a composition boundary. The caller owns the document preedit.
  void SetInputMethod(
      KoreanLayout layout, const hangul::Options& options,
      std::shared_ptr<const hangul::CompiledLayout> custom = {});
  static void PrepareLayouts();
  void EnableSuggestions(KoreanSuggestionOptions options);
  void SetNoSpaceMode(bool enabled) { no_space_enabled_ = enabled; }
  // Commit-only hosts cannot retain a composition range. In this mode stable
  // syllables stay inside the session until a word boundary.
  void SetHeldWordMode(bool enabled) { held_word_mode_ = enabled; }
  bool HeldWordMode() const { return held_word_mode_; }
  void SetNoSpaceToggleEnabled(bool enabled) {
    no_space_toggle_enabled_ = enabled;
  }
  bool NoSpaceMode() const { return no_space_enabled_; }
  bool HasNoSpacePreedit() const { return no_space_preedit_; }
  void HideNoSpacePreview() { no_space_unspaced_ = HasNoSpacePreedit(); }
  std::string RawNoSpacePreedit() const;
  std::string FocusedNoSpaceReading() const;

  // TSF's test-key callback can request a subsequent key callback for an
  // unused key when the IME must first commit an existing composition.
  bool NeedsKey(const Key& key, bool active) const;
  Output SendKey(const Key& key, bool active,
                 const HanjaRequest* request = nullptr,
                 bool allow_suggestions = false,
                 std::string_view repair_word = {},
                 bool defer_suggestions = false, bool allow_no_space = true);
  void RefreshSuggestions(KoreanSuggestionModel::Query query,
                          std::string_view preedit,
                          std::string_view exact_word = {});
  void RevokeSuggestionPresentation() {
    if (suggestions_) suggestions_->presented = false;
  }
  const std::vector<Candidate>* candidates() const;
  size_t candidate_index() const;
  std::string_view candidate_reading() const;
  std::string_view candidate_original() const {
    if (conversion_) return conversion_->original;
    return suggestions_ ? std::string_view(suggestions_->original)
                        : std::string_view();
  }
  // Half-open byte offsets into the original eojeol for a noun conversion.
  std::optional<HanjaSpan> HanjaNounSpan() const;
  // Original byte range replaced by one candidate. Requires HasHanja().
  // In per-character mode this is the current syllable.
  HanjaSpan HanjaCandidateSpan() const;
  void MarkHanjaPresented();
  bool DiscardStaleHanja(bool awaiting_presentation = false);
  bool HanjaHistoryIsCurrent(bool allowed,
                             const hanja::History* current = nullptr) const;
  void CancelHanja() { conversion_.reset(); }
  bool HasHanja() const { return conversion_.has_value(); }
  bool HasSpacingCandidates() const {
    return conversion_ && conversion_->spacing;
  }
  bool StartSpacingReconversion(std::string_view original);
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
  std::string Preedit() const;
  // Commit form of the current engine syllable, for plain composition.
  std::string CommitPreedit() const {
    return held_word_prefix_ + engine_.CommitPreedit();
  }
  bool IsComposing() const {
    return engine_.IsComposing() || !no_space_prefix_.empty() ||
           !held_word_prefix_.empty();
  }
  void Reset() {
    engine_.Reset();
    ClearNoSpacePreedit();
    CancelHanja();
    ResetSuggestionContext();
    held_word_prefix_.clear();
    held_word_strokes_.clear();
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
    bool spacing = false;
    std::vector<HanjaSpan> spans;
    std::vector<size_t> ambiguous_syllables;
    // A value equal to spans.size() identifies whole-word conversion.
    size_t span_index = 0;
    std::vector<HanjaContextWord> context_words;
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
  Output SendKeyImpl(const Key& key, bool active,
                     const HanjaRequest* request, bool allow_suggestions,
                     std::string_view repair_word, bool defer_suggestions,
                     bool allow_no_space);
  Output SendCompositionKey(const Key& key, bool active,
                            const HanjaRequest* request);
  void ApplyHeldWord(const Key& key, Output* output);
  void RebuildHeldWord();
  std::optional<Output> HandleSuggestionKey(const Key& key);
  bool ShowSuggestions(KoreanSuggestionModel::Query query,
                       std::string_view word, bool from_host = false);
  void UpdateSuggestions(const Key& key, Output& output);
  bool StrokesReproduceWord(std::string_view word) const;
  Output SendNoSpaceKey(const Key& key, const HanjaRequest* request);
  Output ShowNoSpacePreedit(std::string commit = {}, bool consumed = true);
  void ClearNoSpacePreedit();
  void ProposeNoSpaceBoundaries(std::string_view raw);
  void EditNoSpaceBoundaries(const Key& key, std::string_view raw);
  std::optional<bool> LearnedNoSpaceBoundary(std::string_view raw,
                                             size_t gap) const;
  void LearnNoSpaceBoundary(std::string_view raw, size_t gap, bool space) const;
  std::pair<size_t, size_t> NoSpaceFocus(size_t size) const;
  std::string FormatNoSpace(std::string_view raw) const;

  std::shared_ptr<const hangul::CompiledLayout> layout_;
  hangul::Engine engine_;
  std::optional<Conversion> conversion_;
  std::shared_ptr<const KoreanSuggestionModel> model_;
  std::shared_ptr<KoreanUserDictionary> user_dictionary_;
  std::optional<Suggestions> suggestions_;
  std::string word_prefix_;
  std::string previous_word_;
  std::string accepted_word_;
  bool accepted_user_word_ = false;
  bool previous_user_word_ = false;
  std::vector<hangul::KeyStroke> strokes_;
  struct HeldStroke {
    std::string code;
    uint8_t modifiers = 0;
    bool repeat = false;
  };
  bool held_word_mode_ = false;
  std::string held_word_prefix_;
  std::vector<HeldStroke> held_word_strokes_;
  bool truncated_word_ = false;
  bool truncated_strokes_ = false;
  bool no_space_enabled_ = false;
  bool no_space_toggle_enabled_ = false;
  bool no_space_preedit_ = false;
  bool no_space_unspaced_ = false;
  std::string no_space_prefix_;
  std::vector<size_t> no_space_gaps_;
  std::map<size_t, bool> no_space_pins_;
  // Rebased decisions which were already stable before the last partial commit.
  size_t no_space_frozen_through_ = 0;
  std::vector<size_t> no_space_frozen_splits_;
  std::optional<size_t> no_space_focus_;
  std::optional<size_t> no_space_caret_;
  std::optional<size_t> no_space_auto_gap_;
  bool no_space_auto_backspace_armed_ = false;
  bool no_space_auto_backspace_cooldown_ = false;
};

}  // namespace mozc

#endif  // MOZC_SESSION_KOREAN_SESSION_H_
