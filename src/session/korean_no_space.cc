// Copyright 2026, mozc-ko contributors.
// SPDX-License-Identifier: BSD-3-Clause

#include <algorithm>
#include <cstddef>
#include <iterator>
#include <map>
#include <memory>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "base/strings/unicode.h"
#include "hangul/jamo.h"
#include "ko_spacing/spacing.h"
#include "protocol/commands.pb.h"
#include "session/korean_session.h"

namespace mozc {
namespace {

using Kind = KoreanSession::Key::Kind;
using Action = KoreanSession::Key::CandidateAction;
using Edit = KoreanSession::Key::SpacingEdit;
using Segment = commands::Preedit::Segment;

constexpr size_t kSyllableBytes = 3;
constexpr size_t kPreviewBytes =
    kSyllableBytes * ko_spacing::kPreviewRightSyllables;
constexpr size_t kMinCommitBytes = 24 * kSyllableBytes;
constexpr size_t kMaxCommitBytes = 48 * kSyllableBytes;
static_assert(KoreanSession::kMaxNoSpaceSyllables <=
              ko_spacing::kMaxCompositionSyllables);
static_assert(kMaxCommitBytes + kPreviewBytes <
              KoreanSession::kMaxNoSpaceSyllables * kSyllableBytes);

uint64_t BoundaryKey(std::string_view raw, size_t gap) {
  constexpr uint64_t kOffset = 0xcbf29ce484222325ULL;
  constexpr uint64_t kPrime = 0x100000001b3ULL;
  uint64_t hash = kOffset;
  const auto mix = [&hash](char byte) {
    hash = (hash ^ static_cast<unsigned char>(byte)) * kPrime;
  };
  const size_t left = gap > 4 * kSyllableBytes ? gap - 4 * kSyllableBytes : 0;
  // Use one right syllable with its coda removed. A longer or coda-sensitive
  // right window would change as typing continues, so the preference could
  // never suppress its own trigger.
  const size_t right = std::min(raw.size(), gap + kSyllableBytes);
  for (size_t i = left; i < gap; ++i) mix(raw[i]);
  mix(static_cast<char>(0xff));
  if (right - gap == kSyllableBytes) {
    const auto b0 = static_cast<unsigned char>(raw[gap]);
    const auto b1 = static_cast<unsigned char>(raw[gap + 1]);
    const auto b2 = static_cast<unsigned char>(raw[gap + 2]);
    const char32_t c = ((b0 & 0x0f) << 12) | ((b1 & 0x3f) << 6) | (b2 & 0x3f);
    if (const auto syllable = hangul::DecomposeSyllable(c)) {
      const char32_t without_coda = c - (c - 0xac00) % hangul::kTCount;
      mix(static_cast<char>(0xe0 | (without_coda >> 12)));
      mix(static_cast<char>(0x80 | ((without_coda >> 6) & 0x3f)));
      mix(static_cast<char>(0x80 | (without_coda & 0x3f)));
      return hash;
    }
  }
  for (size_t i = gap; i < right; ++i) mix(raw[i]);
  return hash;
}

size_t InitialHangulBytes(std::string_view text) {
  size_t bytes = 0;
  for (char32_t codepoint : Utf8AsChars32(text)) {
    if (!hangul::DecomposeSyllable(codepoint)) break;
    bytes += kSyllableBytes;
  }
  return bytes;
}

}  // namespace

bool KoreanSession::StartSpacingReconversion(std::string_view original) {
  if (IsComposing() || HasHanja()) return false;
  std::vector<Candidate> rows;
  for (auto& text : ko_spacing::Respace(original)) {
    rows.push_back({std::move(text), {}});
  }
  if (rows.empty()) return false;
  ResetSuggestionContext();
  // Pass an explicit value: clang 21 rejects the no-argument overload for the
  // private nested type (is_constructible_v<Conversion> fails inside optional).
  conversion_.emplace(Conversion{});
  conversion_->original = original;
  conversion_->normalized = original;
  conversion_->rows =
      std::make_shared<const std::vector<Candidate>>(std::move(rows));
  conversion_->spacing = true;
  return true;
}

void KoreanSession::ClearNoSpacePreedit() {
  no_space_preedit_ = false;
  no_space_unspaced_ = false;
  no_space_prefix_.clear();
  no_space_gaps_.clear();
  no_space_pins_.clear();
  no_space_frozen_through_ = 0;
  no_space_frozen_splits_.clear();
  no_space_focus_.reset();
  no_space_caret_.reset();
  no_space_auto_gap_.reset();
  no_space_auto_backspace_armed_ = false;
  no_space_auto_backspace_cooldown_ = false;
}

std::string KoreanSession::RawNoSpacePreedit() const {
  return no_space_prefix_ + engine_.Preedit();
}

std::string KoreanSession::FormatNoSpace(std::string_view raw) const {
  std::string text;
  text.reserve(raw.size() + no_space_gaps_.size());
  size_t start = 0;
  for (size_t gap : no_space_gaps_) {
    if (gap >= raw.size()) break;
    text.append(raw.substr(start, gap - start));
    text.push_back(' ');
    start = gap;
  }
  text.append(raw.substr(start));
  return text;
}

std::string KoreanSession::Preedit() const {
  if (!HasNoSpacePreedit()) return held_word_prefix_ + engine_.Preedit();
  const std::string raw = RawNoSpacePreedit();
  return no_space_unspaced_ ? raw : FormatNoSpace(raw);
}

std::pair<size_t, size_t> KoreanSession::NoSpaceFocus(size_t size) const {
  if (no_space_unspaced_) return {0, size};
  const auto next = no_space_focus_ ? std::ranges::upper_bound(no_space_gaps_,
                                                               *no_space_focus_)
                                    : no_space_gaps_.end();
  return {next == no_space_gaps_.begin() ? 0 : *std::prev(next),
          next == no_space_gaps_.end() ? size : *next};
}

std::string KoreanSession::FocusedNoSpaceReading() const {
  const std::string raw = RawNoSpacePreedit();
  const auto [start, end] = NoSpaceFocus(raw.size());
  return raw.substr(start, end - start);
}

std::optional<bool> KoreanSession::LearnedNoSpaceBoundary(
    std::string_view raw, size_t gap) const {
  if (!model_ || gap == 0 || gap >= raw.size()) return std::nullopt;
  return model_->BoundaryPreference(BoundaryKey(raw, gap));
}

void KoreanSession::LearnNoSpaceBoundary(std::string_view raw, size_t gap,
                                         bool space) const {
  if (model_ && gap > 0 && gap < raw.size()) {
    model_->LearnBoundary(BoundaryKey(raw, gap), space);
  }
}

void KoreanSession::ProposeNoSpaceBoundaries(std::string_view raw) {
  const std::vector<size_t> previous_gaps = no_space_gaps_;
  no_space_gaps_.clear();
  if (raw.size() <= kSyllableBytes) return;

  // Existing spaces force splits in the spacing model. Translate offsets back
  // to the unspaced reading after decoding.
  std::string constrained;
  std::vector<size_t> spaces;
  std::vector<size_t> joins;
  size_t start = 0;
  for (size_t gap = kSyllableBytes;
       gap < raw.size() && gap <= no_space_prefix_.size();
       gap += kSyllableBytes) {
    const auto pin = no_space_pins_.find(gap);
    std::optional<bool> decision;
    if (pin != no_space_pins_.end()) {
      decision = pin->second;
    } else if (gap <= no_space_frozen_through_) {
      decision = std::ranges::binary_search(no_space_frozen_splits_, gap);
    } else {
      decision = LearnedNoSpaceBoundary(raw, gap);
    }
    if (!decision) continue;
    const bool split = *decision;
    if (split) {
      constrained.append(raw.substr(start, gap - start));
      spaces.push_back(constrained.size());
      constrained.push_back(' ');
      no_space_gaps_.push_back(gap);
      start = gap;
    } else {
      joins.push_back(gap + spaces.size());
    }
  }
  constrained.append(raw.substr(start));
  // The live syllable may still change when a coda migrates. Only use fixed
  // right context to stabilize the older part of the proposal.
  const size_t stable = no_space_prefix_.size() -
                        std::min(no_space_prefix_.size(), kPreviewBytes);
  const auto append = [&](ko_spacing::SpacingMode mode, bool stable_part) {
    const auto proposals = ko_spacing::SuggestBoundaries(
        constrained, {.fixed_joins = joins,
                      .mode = mode,
                      .max_syllables = kMaxNoSpaceSyllables});
    if (!proposals) return;
    for (const auto& proposal : *proposals) {
      const auto count =
          std::ranges::lower_bound(spaces, proposal.byte_offset) -
          spaces.begin();
      const size_t gap = proposal.byte_offset - count;
      if (gap > 0 && gap < raw.size() && gap <= no_space_prefix_.size() &&
          (gap <= stable) == stable_part) {
        no_space_gaps_.push_back(gap);
      }
    }
  };
  if (stable) append(ko_spacing::SpacingMode::kPreview, true);
  append(ko_spacing::SpacingMode::kComplete, false);
  std::ranges::sort(no_space_gaps_);
  no_space_gaps_.erase(
      std::unique(no_space_gaps_.begin(), no_space_gaps_.end()),
      no_space_gaps_.end());

  std::optional<size_t> added;
  for (size_t gap : no_space_gaps_) {
    if (!no_space_pins_.contains(gap) &&
        gap > no_space_frozen_through_ &&
        !std::ranges::binary_search(previous_gaps, gap)) {
      added = gap;
    }
  }
  if (added && !no_space_auto_backspace_cooldown_) {
    no_space_auto_gap_ = *added;
    no_space_auto_backspace_armed_ = true;
  } else if (no_space_auto_gap_ &&
             (!std::ranges::binary_search(no_space_gaps_, *no_space_auto_gap_) ||
              no_space_pins_.contains(*no_space_auto_gap_))) {
    no_space_auto_gap_.reset();
    no_space_auto_backspace_armed_ = false;
  }
}

void KoreanSession::EditNoSpaceBoundaries(const Key& key, std::string_view raw) {
  const size_t size = raw.size();
  const auto [start, end] = NoSpaceFocus(size);
  const auto after = std::ranges::upper_bound(no_space_gaps_, end);
  const size_t next_end = after == no_space_gaps_.end() ? size : *after;
  const bool left = key.candidate_action == Action::kPrevious;
  if (key.horizontal_arrow && !key.shift) {
    if (left && start > 0) {
      const auto current = std::ranges::lower_bound(no_space_gaps_, start);
      no_space_focus_ =
          current == no_space_gaps_.begin() ? 0 : *std::prev(current);
    } else if (!left && end < size) {
      no_space_focus_ = end;
    }
    no_space_caret_.reset();
    return;
  }
  const size_t caret = std::clamp(no_space_caret_.value_or(end), start, end);
  if (key.spacing_edit == Edit::kCaretLeft) {
    if (caret > start) {
      no_space_caret_ =
          std::min(caret - kSyllableBytes, no_space_prefix_.size());
    }
    return;
  }
  if (key.spacing_edit == Edit::kCaretRight) {
    if (caret < end) {
      no_space_caret_ =
          caret == no_space_prefix_.size() ? end : caret + kSyllableBytes;
    }
    return;
  }

  size_t region_end = end;
  size_t split = 0;
  if (key.spacing_edit == Edit::kSplit && start < caret && caret < end) {
    split = caret;
  } else if (key.spacing_edit == Edit::kJoin && end < size) {
    region_end = next_end;
  } else if (key.horizontal_arrow && left && end - start > kSyllableBytes) {
    region_end = next_end;
    split = std::min(end - kSyllableBytes, no_space_prefix_.size());
    if (split <= start) return;
  } else if (key.horizontal_arrow && !left && end < size) {
    region_end = next_end;
    split = std::min(end + kSyllableBytes, next_end);
    if (split > no_space_prefix_.size()) split = next_end;
  } else {
    return;
  }

  // Fix both the changed gap and the surrounding segment edges. Pin joins in
  // the edited span so inference cannot undo a resize by adding another gap.
  if (start > 0) no_space_pins_[start] = true;
  if (region_end < size) no_space_pins_[region_end] = true;
  for (size_t gap = start + kSyllableBytes;
       gap < region_end && gap <= no_space_prefix_.size();
       gap += kSyllableBytes) {
    no_space_pins_[gap] = gap == split;
  }
  if (key.spacing_edit == Edit::kSplit && split != 0) {
    LearnNoSpaceBoundary(raw, split, true);
  } else if (key.spacing_edit == Edit::kJoin && end < size) {
    LearnNoSpaceBoundary(raw, end, false);
  }
  no_space_focus_ = start;
  no_space_caret_.reset();
}

KoreanSession::Output KoreanSession::ShowNoSpacePreedit(std::string commit,
                                                        bool consumed) {
  std::string raw = RawNoSpacePreedit();
  if (raw.empty()) {
    ClearNoSpacePreedit();
    return {{.commit = std::move(commit), .consumed = consumed}};
  }
  no_space_preedit_ = true;
  constexpr size_t kMaxBytes = kMaxNoSpaceSyllables * kSyllableBytes;
  const std::string_view sample =
      no_space_prefix_.size() >= kMaxBytes
          ? std::string_view(raw).substr(0, kMaxBytes)
          : std::string_view(raw);
  ProposeNoSpaceBoundaries(sample);
  if (InitialHangulBytes(raw) >= kMaxBytes) {
    // Keep most of the long composition editable. Prefer a word boundary
    // within the cut range, or cut a run of joins without inserting space.
    const auto next = std::ranges::upper_bound(no_space_gaps_, kMaxCommitBytes);
    size_t cut = next == no_space_gaps_.begin()
                     ? kMinCommitBytes
                     : std::max(kMinCommitBytes, *std::prev(next));
    for (auto pin = no_space_pins_.upper_bound(kMaxCommitBytes);
         pin != no_space_pins_.begin();) {
      --pin;
      if (pin->first < kMinCommitBytes) break;
      if (pin->second) {
        cut = pin->first;
        break;
      }
    }
    commit += FormatNoSpace(std::string_view(raw).substr(0, cut));
    if (std::ranges::binary_search(no_space_gaps_, cut)) commit.push_back(' ');
    // Preserve both split and join decisions whose right context was already
    // complete. They must survive losing the old left context after the cut.
    const size_t stable = no_space_prefix_.size() - kPreviewBytes;
    no_space_frozen_through_ = stable - cut;
    no_space_frozen_splits_.clear();
    for (size_t gap : no_space_gaps_) {
      if (gap > stable) break;
      if (gap > cut) no_space_frozen_splits_.push_back(gap - cut);
    }
    raw.erase(0, cut);
    no_space_prefix_.erase(0, cut);
    std::map<size_t, bool> remaining_pins;
    for (const auto& [gap, split] : no_space_pins_) {
      if (gap > cut) remaining_pins.emplace(gap - cut, split);
    }
    no_space_pins_ = std::move(remaining_pins);
    no_space_focus_.reset();
    no_space_caret_.reset();
    no_space_auto_gap_.reset();
    no_space_auto_backspace_armed_ = false;
    no_space_auto_backspace_cooldown_ = false;
    ProposeNoSpaceBoundaries(raw);
  }

  Output output{{.commit = std::move(commit), .consumed = consumed}};
  auto& display = output.segmented_preedit.emplace();
  const auto [focus_start, focus_end] = NoSpaceFocus(raw.size());
  const size_t caret =
      std::clamp(no_space_caret_.value_or(focus_end), focus_start, focus_end);
  const auto preceding_spaces =
      std::ranges::lower_bound(no_space_gaps_, caret) - no_space_gaps_.begin();
  display.set_cursor(strings::CharsLen(std::string_view(raw).substr(0, caret)) +
                     preceding_spaces);
  size_t start = 0;
  size_t displayed_chars = 0;
  const auto add = [&](size_t end, bool add_space) {
    auto* segment = display.add_segment();
    const bool focused = start == focus_start;
    segment->set_annotation(focused ? Segment::HIGHLIGHT : Segment::UNDERLINE);
    if (focused) display.set_highlighted_position(displayed_chars);
    std::string value = raw.substr(start, end - start);
    if (add_space) value.push_back(' ');
    segment->set_value_length(strings::CharsLen(value));
    displayed_chars += segment->value_length();
    output.preedit += value;
    segment->set_value(std::move(value));
    start = end;
  };
  for (size_t gap : no_space_gaps_) add(gap, true);
  add(raw.size(), false);
  return output;
}

KoreanSession::Output KoreanSession::SendNoSpaceKey(
    const Key& key, const HanjaRequest* request) {
  ResetSuggestionContext();
  // The existing Hanja handler resets the session on selection. Save the
  // surrounding preedit so a focused conversion can commit the whole range
  // while replacing only that segment (including any unchanged suffix).
  std::string hanja_preedit;
  size_t hanja_start = 0;
  size_t hanja_size = 0;
  if (HasNoSpacePreedit() && HasHanja()) {
    auto raw = RawNoSpacePreedit();
    const auto [start, end] = NoSpaceFocus(raw.size());
    hanja_start = start;
    hanja_size = end - start;
    if (no_space_unspaced_) {
      hanja_preedit = std::move(raw);
    } else {
      hanja_start += std::ranges::upper_bound(no_space_gaps_, start) -
                     no_space_gaps_.begin();
      hanja_preedit = FormatNoSpace(raw);
    }
  }
  if (auto output = HandleHanjaKey(key, true, request)) {
    if (output->hanja_commit && !hanja_preedit.empty()) {
      auto& commit = *output->hanja_commit;
      if (commit.span) {
        // The regular Hanja path returns offsets within the focused reading.
        commit.span->begin += hanja_start;
        commit.span->end += hanja_start;
      } else {
        commit.span = HanjaSpan{hanja_start, hanja_start + hanja_size};
        commit.span_replacement = output->commit;
      }
      commit.original = hanja_preedit;
      output->commit =
          hanja_preedit.replace(hanja_start, hanja_size, output->commit);
    }
    return std::move(*output);
  }
  if (key.kind == Kind::kToggleNoSpace) {
    if (key.repeat) {
      // Keep the existing TSF display and caret on a typematic repeat.
      Output output{{.preedit = Preedit()}};
      output.suggestion_ui_only = true;
      return output;
    }
    const std::string raw = no_space_prefix_ + engine_.Flush().commit;
    auto commit = no_space_unspaced_ ? raw : FormatNoSpace(raw);
    ClearNoSpacePreedit();
    no_space_enabled_ = !no_space_enabled_;
    return {{.commit = std::move(commit)}};
  }
  if (!HasNoSpacePreedit() && key.kind != Kind::kPhysical) {
    return SendCompositionKey(key, true, nullptr);
  }
  if (key.kind == Kind::kToggle && key.repeat) {
    Output output{{.preedit = Preedit()}};
    output.suggestion_ui_only = true;
    return output;
  }
  if (key.candidate_action == Action::kCancel) {
    no_space_unspaced_ = true;
    no_space_focus_.reset();
    no_space_caret_.reset();
    return {{.preedit = RawNoSpacePreedit()}};
  }
  if (key.horizontal_arrow || key.spacing_edit != Edit::kNone) {
    no_space_auto_backspace_armed_ = false;
    no_space_unspaced_ = false;
    EditNoSpaceBoundaries(key, RawNoSpacePreedit());
    return ShowNoSpacePreedit();
  }
  if (key.kind == Kind::kPhysical || key.kind == Kind::kBackspace) {
    const bool was_unspaced = std::exchange(no_space_unspaced_, false);
    const bool backspace = key.kind == Kind::kBackspace;
    const std::string raw_before = RawNoSpacePreedit();
    if (backspace && no_space_auto_backspace_armed_ && no_space_auto_gap_ &&
        *no_space_auto_gap_ < raw_before.size() &&
        *no_space_auto_gap_ <= no_space_prefix_.size()) {
      no_space_pins_[*no_space_auto_gap_] = false;
      LearnNoSpaceBoundary(raw_before, *no_space_auto_gap_, false);
      no_space_auto_gap_.reset();
      no_space_auto_backspace_armed_ = false;
      no_space_auto_backspace_cooldown_ = true;
      return ShowNoSpacePreedit();
    }
    if (!backspace) {
      no_space_auto_backspace_armed_ = false;
      no_space_auto_backspace_cooldown_ = false;
    }
    auto output = SendCompositionKey(key, true, nullptr);
    no_space_focus_.reset();
    no_space_caret_.reset();
    if (backspace && !output.consumed && !no_space_prefix_.empty()) {
      no_space_prefix_.resize(no_space_prefix_.size() - kSyllableBytes);
      output.consumed = true;
    }
    const size_t hangul = InitialHangulBytes(output.commit);
    no_space_prefix_.append(output.commit, 0, hangul);
    std::string commit;
    if (hangul != output.commit.size() || !output.consumed) {
      if (was_unspaced) {
        commit = no_space_prefix_;
      } else if (!no_space_prefix_.empty()) {
        ProposeNoSpaceBoundaries(no_space_prefix_);
        commit = FormatNoSpace(no_space_prefix_);
      }
      commit.append(output.commit, hangul);
      ClearNoSpacePreedit();
    } else if (backspace) {
      const size_t remaining = no_space_prefix_.size() + output.preedit.size();
      no_space_pins_.erase(no_space_pins_.lower_bound(remaining),
                           no_space_pins_.end());
      no_space_frozen_through_ =
          remaining == 0 ? 0
                         : std::min(no_space_frozen_through_, remaining - 1);
      no_space_frozen_splits_.erase(
          std::ranges::lower_bound(no_space_frozen_splits_, remaining),
          no_space_frozen_splits_.end());
    }
    return ShowNoSpacePreedit(std::move(commit), output.consumed);
  }
  const std::string raw = no_space_prefix_ + engine_.Flush().commit;
  auto commit =
      no_space_unspaced_ && key.kind != Kind::kSpace ? raw : FormatNoSpace(raw);
  ClearNoSpacePreedit();
  Output output{{.commit = std::move(commit),
                 .consumed = key.kind == Kind::kSpace ||
                             key.kind == Kind::kEnter ||
                             key.kind == Kind::kToggle}};
  output.toggle = key.kind == Kind::kToggle && !key.repeat;
  return output;
}

}  // namespace mozc
