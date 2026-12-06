// Copyright 2026, mozc-ko contributors.
// SPDX-License-Identifier: BSD-3-Clause

#include "session/korean_session.h"

#include <initializer_list>
#include <memory>
#include <string>
#include <string_view>
#include <utility>

#include "hangul/engine.h"
#include "hangul/keycode.h"
#include "hangul/layout.h"
#include "session/korean_suggestions.h"

namespace mozc {
namespace {

std::shared_ptr<const hangul::CompiledLayout> LoadLayout(KoreanLayout layout) {
  // These layouts are shipped with the engine and validated by layout_test.
  switch (layout) {
    case KoreanLayout::kSebeolsik390: {
      static const auto compiled =
          hangul::LoadBuiltinLayout("sebeolsik-390").value();
      return compiled;
    }
    case KoreanLayout::kSebeolsikFinal: {
      static const auto compiled =
          hangul::LoadBuiltinLayout("sebeolsik-final").value();
      return compiled;
    }
    case KoreanLayout::kDubeolsikOld: {
      static const auto compiled =
          hangul::LoadBuiltinLayout("dubeolsik-old").value();
      return compiled;
    }
    case KoreanLayout::kSebeolsikOld: {
      static const auto compiled =
          hangul::LoadBuiltinLayout("sebeolsik-old").value();
      return compiled;
    }
    case KoreanLayout::kShinSebeolsikP2: {
      static const auto compiled =
          hangul::LoadBuiltinLayout("shin-sebeolsik-p2").value();
      return compiled;
    }
    case KoreanLayout::kShinSebeolsik2012: {
      static const auto compiled =
          hangul::LoadBuiltinLayout("shin-sebeolsik-2012").value();
      return compiled;
    }
    case KoreanLayout::kSebeolsik2014: {
      static const auto compiled =
          hangul::LoadBuiltinLayout("sebeolsik-2014").value();
      return compiled;
    }
    case KoreanLayout::kDubeolsikKukgyu: {
      static const auto compiled =
          hangul::LoadBuiltinLayout("dubeolsik-kukgyu").value();
      return compiled;
    }
    default: {
      static const auto compiled =
          hangul::LoadBuiltinLayout("dubeolsik").value();
      return compiled;
    }
  }
}

void PopLastCharacter(std::string* text) {
  if (text->empty()) return;
  size_t begin = text->size();
  do {
    --begin;
  } while (begin > 0 &&
           (static_cast<uint8_t>((*text)[begin]) & 0xc0) == 0x80);
  text->resize(begin);
}

}  // namespace

KoreanSession::KoreanSession(KoreanLayout layout)
    : layout_(LoadLayout(layout)), engine_(layout_) {}

void KoreanSession::PrepareLayouts() {
  for (const auto layout :
       {KoreanLayout::kDubeolsik, KoreanLayout::kSebeolsik390,
        KoreanLayout::kSebeolsikFinal, KoreanLayout::kDubeolsikOld,
        KoreanLayout::kSebeolsikOld, KoreanLayout::kShinSebeolsikP2,
        KoreanLayout::kShinSebeolsik2012, KoreanLayout::kSebeolsik2014,
        KoreanLayout::kDubeolsikKukgyu}) {
    LoadLayout(layout);
  }
}

void KoreanSession::SetInputMethod(
    KoreanLayout layout, const hangul::Options& options,
    std::shared_ptr<const hangul::CompiledLayout> custom) {
  auto compiled = custom ? std::move(custom) : LoadLayout(layout);
  if (compiled != layout_) {
    layout_ = std::move(compiled);
    engine_ = hangul::Engine(layout_);
    if (model_) {
      EnableSuggestions(model_->options());
    }
  }
  engine_.SetOptions(options);
}

void KoreanSession::EnableSuggestions(KoreanSuggestionOptions options) {
  user_dictionary_ = options.user_dictionary;
  model_.reset();
  if (options.completion || options.next_word || options.typo ||
      options.number || options.date || options.emoji || options.repair ||
      options.spacing) {
    model_ =
        std::make_shared<KoreanSuggestionModel>(layout_, std::move(options));
  }
  ResetSuggestionContext();
}

bool KoreanSession::NeedsKey(const Key& key, bool active) const {
  if (key.kind == Key::Kind::kModifier || key.kind == Key::Kind::kKeyUp ||
      key.kind == Key::Kind::kHostShortcut) {
    return false;
  }
  if (key.kind == Key::Kind::kToggleNoSpace) {
    return active && no_space_toggle_enabled_;
  }
  if (key.spacing_edit != Key::SpacingEdit::kNone) {
    return active && HasNoSpacePreedit();
  }
  if (key.kind == Key::Kind::kHanja) {
    return active && !key.repeat;
  }
  if (key.kind == Key::Kind::kRepair && model_ && model_->options().repair &&
      !key.repeat) {
    return true;
  }
  if (IsComposing() || conversion_) {
    return true;
  }
  if ((!key.shift ||
       key.candidate_action == Key::CandidateAction::kTab) &&
      suggestions_ && suggestions_->presented &&
      active != suggestions_->repair) {
    using Action = Key::CandidateAction;
    const auto action = key.candidate_action;
    if (action == Action::kTab || action == Action::kCancel ||
        (!key.horizontal_arrow &&
         (action == Action::kNext || action == Action::kPrevious)) ||
        (suggestions_->armed &&
         (key.kind == Key::Kind::kEnter ||
          (action == Action::kSelectNumber &&
           key.candidate_number < suggestions_->rows->size())))) {
      return true;
    }
  }
  if (key.kind == Key::Kind::kToggle) {
    return true;
  }
  if (!active) {
    return false;
  }
  if (key.kind == Key::Kind::kSpace) {
    return true;
  }
  if (key.kind != Key::Kind::kPhysical) {
    return false;
  }
  hangul::Engine snapshot = engine_;
  return snapshot
      .ProcessKey({key.PhysicalCode(),
                   static_cast<uint8_t>(key.shift ? hangul::kShift : 0),
                   key.repeat})
      .consumed;
}

KoreanSession::Output KoreanSession::SendKey(
    const Key& key, bool active, const HanjaRequest* request,
    bool allow_suggestions, std::string_view repair_word,
    bool defer_suggestions, bool allow_no_space) {
  auto output = SendKeyImpl(key, active, request, allow_suggestions,
                            repair_word, defer_suggestions, allow_no_space);
  ApplyHeldWord(key, &output);
  return output;
}

KoreanSession::Output KoreanSession::SendKeyImpl(const Key& key, bool active,
                                                 const HanjaRequest* request,
                                                 bool allow_suggestions,
                                                 std::string_view repair_word,
                                                 bool defer_suggestions,
                                                 bool allow_no_space) {
  using Kind = Key::Kind;
  if (key.kind == Kind::kHostShortcut ||
      (key.kind == Kind::kToggleNoSpace &&
       (!active || !allow_no_space || !no_space_toggle_enabled_)) ||
      (key.spacing_edit != Key::SpacingEdit::kNone &&
       (!active || !HasNoSpacePreedit()))) {
    return {{.preedit = Preedit(), .consumed = false}};
  }
  if (key.kind == Kind::kModifier || key.kind == Kind::kKeyUp) {
    return SendCompositionKey(key, active, request);
  }
  if (active && allow_no_space &&
      (no_space_enabled_ || key.kind == Kind::kToggleNoSpace)) {
    return SendNoSpaceKey(key, request);
  }
  if (HasNoSpacePreedit()) {
    std::string prefix = std::move(no_space_prefix_);
    ClearNoSpacePreedit();
    CancelHanja();
    auto output = SendCompositionKey(
        key.kind == Kind::kHanja ? Key{.kind = Kind::kBoundary} : key, active,
        nullptr);
    output.commit.insert(0, prefix);
    return output;
  }
  if (!model_) {
    return SendCompositionKey(key, active, request);
  }
  if (!allow_suggestions || conversion_ || key.kind == Kind::kHanja) {
    ResetSuggestionContext();
    return SendCompositionKey(key, active, request);
  }
  if (key.kind == Kind::kRepair && !active && !key.repeat) {
    ResetSuggestionContext();
    const bool shown = !repair_word.empty() &&
                       ShowSuggestions(KoreanSuggestionModel::Query::kRepair,
                                       repair_word, true);
    Output output{{.preedit = Preedit(), .consumed = shown}};
    output.suggestion_ui_only = true;
    return output;
  }
  if (suggestions_ && active != SuggestionIsRepair()) {
    if (auto output = HandleSuggestionKey(key)) {
      return std::move(*output);
    }
  }
  CancelSuggestions();
  auto output = SendCompositionKey(key, active, request);
  if (active) {
    UpdateSuggestions(key, output);
    if (!defer_suggestions && output.suggestion_query) {
      RefreshSuggestions(*output.suggestion_query, output.preedit);
    }
  } else {
    ResetSuggestionContext();
  }
  return output;
}

void KoreanSession::RebuildHeldWord() {
  engine_.Reset();
  held_word_prefix_.clear();
  for (const auto& stroke : held_word_strokes_) {
    const auto result = engine_.ProcessKey(
        {stroke.code, stroke.modifiers, stroke.repeat});
    held_word_prefix_ += result.commit;
  }
  word_prefix_ = held_word_prefix_;
}

void KoreanSession::ApplyHeldWord(const Key& key, Output* output) {
  if (!held_word_mode_) return;
  using Kind = Key::Kind;
  // Candidate commits already replace the complete logical word and reset the
  // held state. UI-only keys must not turn into document text.
  if (output->hanja_commit || output->suggestion_original) return;
  if (output->hanja_ui_only || output->suggestion_ui_only ||
      key.kind == Kind::kModifier || key.kind == Kind::kKeyUp ||
      key.kind == Kind::kHanja || key.kind == Kind::kRepair) {
    output->preedit = Preedit();
    return;
  }
  if (key.kind == Kind::kPhysical && output->consumed) {
    // The held run is bounded like the prediction word. Output that would pass
    // the bound is written now, so the document, Backspace replay and the
    // final insertion stay bounded. The key's own syllable continues as a new
    // run, and candidate eligibility for the written run ends.
    constexpr size_t kMaxHeldBytes = 192;
    constexpr size_t kMaxHeldStrokes = 32;
    const size_t held_size = held_word_prefix_.size() + output->commit.size() +
                             output->preedit.size();
    const bool full = held_size >= kMaxHeldBytes ||
                      held_word_strokes_.size() >= kMaxHeldStrokes;
    if (full && !held_word_prefix_.empty()) {
      output->commit.insert(0, held_word_prefix_);
      held_word_strokes_.clear();
      held_word_prefix_.clear();
      ResetSuggestionContext();
      output->preedit = engine_.Preedit();
      output->suggestion_query.reset();
      output->suggestion_word.reset();
      output->suggestion_learning.reset();
      return;
    }
    held_word_strokes_.push_back(
        {std::string(key.PhysicalCode()),
         static_cast<uint8_t>(key.shift ? hangul::kShift : 0), key.repeat});
    if (!output->commit.empty()) {
      held_word_prefix_ += output->commit;
      output->commit.clear();
    }
    output->preedit = Preedit();
    return;
  }
  if (key.kind == Kind::kBackspace) {
    if (!held_word_strokes_.empty()) held_word_strokes_.pop_back();
    if (output->consumed) {
      output->preedit = Preedit();
      return;
    }
    if (!held_word_prefix_.empty() && !held_word_strokes_.empty()) {
      RebuildHeldWord();
      output->commit.clear();
      output->preedit = Preedit();
      output->consumed = true;
      return;
    }
  }
  if (!held_word_prefix_.empty()) {
    output->commit.insert(0, held_word_prefix_);
    output->preedit.clear();
    held_word_prefix_.clear();
    held_word_strokes_.clear();
  }
}

KoreanSession::Output KoreanSession::SendCompositionKey(
    const Key& key, bool active, const HanjaRequest* request) {
  if (auto output = HandleHanjaKey(key, active, request)) {
    return std::move(*output);
  }
  using Kind = Key::Kind;
  switch (key.kind) {
    case Kind::kToggle:
      if (key.repeat) {
        return {{.preedit = engine_.Preedit()}};
      }
      return {engine_.Flush(), true};
    case Kind::kModifier:
    case Kind::kKeyUp:
      return {{.preedit = Preedit(), .consumed = false}};
    default:
      break;
  }
  if (!active) {
    auto result = engine_.Flush();
    result.consumed = false;
    return {result};
  }
  switch (key.kind) {
    case Kind::kSpace: {
      auto result = engine_.Flush();
      result.commit += ' ';
      return {result};
    }
    case Kind::kEnter: {
      const bool was_composing = engine_.IsComposing();
      auto result = engine_.Flush();
      result.consumed = was_composing;
      return {result};
    }
    case Kind::kBackspace:
      return {engine_.Backspace()};
    case Kind::kPhysical: {
      const std::string_view code = key.PhysicalCode();
      return {engine_.ProcessKey(
          {code, static_cast<uint8_t>(key.shift ? hangul::kShift : 0),
           key.repeat})};
    }
    default: {
      auto result = engine_.Flush();
      result.consumed = false;
      return {result};
    }
  }
}

void KoreanSession::ResetSuggestionContext() {
  CancelSuggestions();
  word_prefix_.clear();
  previous_word_.clear();
  accepted_word_.clear();
  accepted_user_word_ = false;
  previous_user_word_ = false;
  strokes_.clear();
  truncated_word_ = false;
  truncated_strokes_ = false;
}

bool KoreanSession::ShowSuggestions(KoreanSuggestionModel::Query query,
                                    std::string_view word, bool from_host) {
  KoreanCompositionState composition;
  const KoreanCompositionState* composition_ptr = nullptr;
  if (query == KoreanSuggestionModel::Query::kWord) {
    const auto state = engine_.jamo_state();
    composition = {word_prefix_, state.initial, state.medial, state.final};
    composition_ptr = &composition;
  }
  auto rows = model_->Suggest(query, word, strokes_, composition_ptr);
  if (rows.empty()) {
    return false;
  }
  suggestions_.emplace(Suggestions{
      .original = query == KoreanSuggestionModel::Query::kAfterSpace
                      ? std::string()
                      : std::string(word),
      .rows = std::make_shared<const std::vector<Candidate>>(std::move(rows)),
      .host = from_host,
      .repair = query == KoreanSuggestionModel::Query::kRepair,
  });
  return true;
}

bool KoreanSession::SuggestNumberOrDate(std::string_view word) {
  ResetSuggestionContext();
  return model_ && ShowSuggestions(KoreanSuggestionModel::Query::kNumberOrDate,
                                   word, true);
}

std::optional<KoreanSession::Output> KoreanSession::HandleSuggestionKey(
    const Key& key) {
  using Kind = Key::Kind;
  using Action = Key::CandidateAction;
  auto& suggestions = *suggestions_;
  if (!suggestions.presented ||
      (key.shift && key.candidate_action != Action::kTab)) {
    return std::nullopt;
  }
  const auto action = key.candidate_action;
  const size_t size = suggestions.rows->size();
  if (action == Action::kNext || action == Action::kPrevious ||
      action == Action::kCancel) {
    if (key.horizontal_arrow) {
      return std::nullopt;
    }
    if (action == Action::kCancel) {
      CancelSuggestions();
    } else {
      if (suggestions.armed) {
        suggestions.focused =
            (suggestions.focused + (action == Action::kNext ? 1 : size - 1)) %
            size;
      }
      suggestions.armed = true;
      suggestions.presented = false;
    }
    Output output{{.preedit = Preedit()}};
    output.suggestion_ui_only = true;
    return output;
  }
  if (action == Action::kTab) {
    // Like the Microsoft IME, Tab only moves through the list: the first
    // press arms it, later presses move the highlight. Shift+Tab walks the
    // other way and starts from the last row.
    if (suggestions.armed) {
      suggestions.focused =
          (suggestions.focused + (key.shift ? size - 1 : 1)) % size;
    } else {
      suggestions.focused = key.shift ? size - 1 : 0;
    }
    suggestions.armed = true;
    suggestions.presented = false;
    Output output{{.preedit = Preedit()}};
    output.suggestion_ui_only = true;
    return output;
  }
  size_t index = suggestions.focused;
  if (action == Action::kSelectNumber && suggestions.armed &&
      key.candidate_number < size) {
    index = key.candidate_number;
  } else if (key.kind != Kind::kEnter || !suggestions.armed) {
    return std::nullopt;
  }
  const auto& row = (*suggestions.rows)[index];
  Output output{{.commit = row.text}};
  output.suggestion_original = suggestions.original;
  if (model_->options().learning && !suggestions.host &&
      !row.from_user_dictionary && !previous_user_word_) {
    output.suggestion_learning = KoreanSuggestionModel::Learning{
        previous_word_, row.text, row.completion,
        KoreanSuggestionModel::HistoryGeneration()};
  }
  const bool from_user_dictionary = row.from_user_dictionary;
  Reset();
  accepted_word_ = output.commit;
  accepted_user_word_ = from_user_dictionary;
  return output;
}

void KoreanSession::UpdateSuggestions(const Key& key, Output& output) {
  using Kind = Key::Kind;
  using Query = KoreanSuggestionModel::Query;
  constexpr size_t kMaxWordBytes = 192;
  constexpr size_t kMaxStrokes = 32;
  if (key.kind == Kind::kSpace || key.kind == Kind::kEnter) {
    std::string word;
    if (!truncated_word_) {
      std::string_view suffix = output.commit;
      if (key.kind == Kind::kSpace) {
        suffix.remove_suffix(1);
      }
      word = word_prefix_;
      word += suffix;
    }
    if (model_->options().learning && !previous_user_word_ && !word.empty() &&
        !previous_word_.empty()) {
      output.suggestion_learning = KoreanSuggestionModel::Learning{
          .previous = previous_word_,
          .word = word,
          .history_generation = KoreanSuggestionModel::HistoryGeneration()};
    }
    const bool user_word = word.empty() && accepted_user_word_;
    if (word.empty()) {
      word = accepted_word_;
    }
    ResetSuggestionContext();
    if (key.kind == Kind::kSpace) {
      previous_word_ = word;
      previous_user_word_ = user_word;
      output.suggestion_query = Query::kAfterSpace;
    }
    return;
  }
  if (key.kind == Kind::kBackspace && !output.consumed) {
    // The host deletes one committed character. Mirror the deletion so the
    // suggestion context survives crossing the composition boundary.
    if (!word_prefix_.empty()) {
      PopLastCharacter(&word_prefix_);
    } else if (!accepted_word_.empty()) {
      PopLastCharacter(&accepted_word_);
    } else if (!previous_word_.empty()) {
      // The deleted character was the separating space: the previous word
      // is now the word under the caret.
      word_prefix_ = std::move(previous_word_);
      previous_word_.clear();
      previous_user_word_ = false;
    } else {
      // Nothing the session tracks precedes the caret.
      ResetSuggestionContext();
      return;
    }
    // Committed syllables do not map back to individual keystrokes.
    truncated_strokes_ = true;
    strokes_.clear();
    return;
  }
  if ((key.kind != Kind::kPhysical && key.kind != Kind::kBackspace) ||
      !output.consumed) {
    ResetSuggestionContext();
    return;
  }
  accepted_word_.clear();
  accepted_user_word_ = false;
  if (word_prefix_.size() + output.commit.size() + output.preedit.size() >
      kMaxWordBytes) {
    truncated_word_ = true;
  }
  if (truncated_word_) {
    return;
  }
  word_prefix_ += output.commit;
  const std::string word = word_prefix_ + output.preedit;
  if (key.kind == Kind::kBackspace) {
    // Each Backspace undoes about one keystroke; the remaining strokes must
    // still replay to the word. A moved final or compound jamo leaves a
    // state raw keys cannot reproduce.
    if (!truncated_strokes_ && !strokes_.empty()) {
      strokes_.pop_back();
      truncated_strokes_ = !StrokesReproduceWord(word);
    }
  } else if (strokes_.size() == kMaxStrokes) {
    truncated_strokes_ = true;
  } else if (!truncated_strokes_) {
    strokes_.push_back(
        {key.PhysicalCode(),
         static_cast<uint8_t>(key.shift ? hangul::kShift : 0), key.repeat});
  }
  if (!word.empty()) {
    if (truncated_strokes_) {
      strokes_.clear();
    }
    output.suggestion_query =
        output.preedit.empty() ? Query::kNumberOrDate : Query::kWord;
    if (!output.preedit.empty()) {
      output.suggestion_word = word;
    }
  }
}

bool KoreanSession::StrokesReproduceWord(std::string_view word) const {
  hangul::Engine replay = engine_;
  replay.Reset();
  std::string text;
  for (const auto& stroke : strokes_) {
    text += replay.ProcessKey(stroke).commit;
  }
  text += replay.Flush().commit;
  return text == word;
}

void KoreanSession::RefreshSuggestions(KoreanSuggestionModel::Query query,
                                       std::string_view preedit,
                                       std::string_view exact_word) {
  if (!model_) return;
  const std::string word =
      !exact_word.empty()
          ? std::string(exact_word)
          : query == KoreanSuggestionModel::Query::kAfterSpace
                ? previous_word_
                : word_prefix_ + std::string(preedit);
  ShowSuggestions(query, word);
}

}  // namespace mozc
