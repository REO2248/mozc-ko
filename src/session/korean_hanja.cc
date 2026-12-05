// Copyright 2026, mozc-ko contributors.
// SPDX-License-Identifier: BSD-3-Clause

#include <algorithm>
#include <cstddef>
#include <limits>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_set>
#include <utility>
#include <vector>

#include "base/embedded_file.h"
#include "base/strings/unicode.h"
#include "hangul/jamo.h"
#include "ko_morph/segmenter.h"
#include "session/korean_hanja_rank.h"
#include "session/korean_session.h"
#include "session/korean_user_dictionary.h"

namespace mozc {
namespace {

using Candidate = KoreanSession::Candidate;

#include "session/korean_morphology_model.inc"

const auto& HanjaSegmenter() {
  static const auto model =
      ko_morph::Segmenter::Load(LoadEmbeddedFile(kMorphologyModel));
  return model;
}

// Modern Hangul NFC, with byte offsets into the original reading for the
// per-syllable keep option. Compatibility consonants are handled separately.
std::string NormalizeReading(std::string_view input,
                             std::vector<size_t>& offsets) {
  const auto codepoints = strings::Utf8ToUtf32(input);
  std::u32string normalized;
  for (size_t i = 0; i < codepoints.size();) {
    offsets.push_back(i * 3);  // Every accepted code point occupies 3 bytes.
    const char32_t first = codepoints[i++];
    auto syllable = hangul::DecomposeSyllable(first);
    if (!syllable && i < codepoints.size()) {
      const auto lv = hangul::ComposeSyllable(first, codepoints[i], 0);
      if (lv) {
        ++i;
        syllable = hangul::DecomposeSyllable(*lv);
      }
    }
    if (!syllable) {
      return {};
    }
    if (!syllable->t && i < codepoints.size() && codepoints[i] >= 0x11a8 &&
        codepoints[i] <= 0x11c2) {
      syllable->t = codepoints[i++];
    }
    normalized.push_back(
        *hangul::ComposeSyllable(syllable->l, syllable->v, syllable->t));
    if (normalized.size() > KoreanSession::kMaxHanjaReading) {
      return {};
    }
  }
  offsets.push_back(input.size());
  return strings::Utf32ToUtf8(normalized);
}

constexpr size_t kSyllableBytes = 3;

bool IsHanjaNumeral(std::string_view spelling) {
  constexpr std::u32string_view kNumerals =
      U"〇零一二三四五六七八九十百千萬億兆";
  const Utf8AsChars32 characters(spelling);
  return std::all_of(characters.begin(), characters.end(),
                     [&](char32_t character) {
                       return kNumerals.find(character) != kNumerals.npos;
                     });
}

std::string CandidateAnnotation(const hanja::Dictionary& dictionary,
                                const hanja::Candidate& candidate) {
  if (!candidate.annotation.empty()) {
    return std::string(candidate.annotation);
  }
  if (candidate.reading.size() <= kSyllableBytes) {
    return {};
  }
  std::string annotation;
  const Utf8AsChars syllables(candidate.reading);
  auto syllable = syllables.begin();
  for (const auto ideograph : Utf8AsChars(candidate.text)) {
    const auto labels = dictionary.LookupAnnotations(ideograph);
    if (!labels.empty()) {
      if (!annotation.empty()) {
        annotation += " · ";
      }
      const auto match = syllable == syllables.end()
                             ? labels.end()
                             : std::ranges::find(labels, *syllable,
                                                 &hanja::Annotation::reading);
      annotation += match == labels.end() ? labels.front().text : match->text;
    }
    if (syllable != syllables.end()) {
      ++syllable;
    }
  }
  return annotation;
}

bool PromotePreferred(const hanja::History& history, std::string_view reading,
                      std::vector<Candidate>& rows) {
  const auto preferred = history.Preferred(reading);
  const auto start =
      std::ranges::find(rows, false, &Candidate::from_user_dictionary);
  const auto it = std::find_if(start, rows.end(), [&](const Candidate& row) {
    return row.text == preferred;
  });
  if (it != rows.end()) {
    std::rotate(start, it, it + 1);
  }
  return it != rows.end();
}

}  // namespace

const ko_morph::Segmenter* GetHanjaSegmenter() {
  const auto& segmenter = HanjaSegmenter();
  return segmenter ? &*segmenter : nullptr;
}

const std::vector<KoreanSession::Candidate>* KoreanSession::candidates() const {
  return conversion_    ? conversion_->rows.get()
         : suggestions_ ? suggestions_->rows.get()
                        : nullptr;
}

size_t KoreanSession::candidate_index() const {
  return conversion_    ? conversion_->focused
         : suggestions_ ? suggestions_->focused
                        : 0;
}

std::string_view KoreanSession::candidate_reading() const {
  if (!conversion_) {
    return suggestions_ ? std::string_view(suggestions_->original)
                        : std::string_view();
  }
  const auto& conversion = *conversion_;
  const std::string_view normalized = conversion.normalized;
  if (conversion.per_character) {
    return normalized.substr(conversion.offset, kSyllableBytes);
  }
  if (conversion.span_index < conversion.spans.size()) {
    const auto [begin, end] = conversion.spans[conversion.span_index];
    return normalized.substr(begin, end - begin);
  }
  return normalized;
}

std::optional<KoreanSession::HanjaSpan> KoreanSession::HanjaNounSpan() const {
  if (!conversion_ || conversion_->per_character ||
      conversion_->span_index >= conversion_->spans.size()) {
    return std::nullopt;
  }
  const auto [begin, end] = conversion_->spans[conversion_->span_index];
  return HanjaSpan{conversion_->original_offsets[begin / kSyllableBytes],
                   conversion_->original_offsets[end / kSyllableBytes]};
}

void KoreanSession::MarkHanjaPresented() {
  if (conversion_) {
    conversion_->presented = true;
  } else if (suggestions_) {
    suggestions_->presented = true;
  }
}

KoreanSession::HanjaSpan KoreanSession::HanjaCandidateSpan() const {
  const auto& conversion = *conversion_;
  if (conversion.per_character) {
    const size_t index = conversion.offset / kSyllableBytes;
    return {conversion.original_offsets[index],
            conversion.original_offsets[index + 1]};
  }
  return HanjaNounSpan().value_or(HanjaSpan{0, conversion.original.size()});
}

bool KoreanSession::DiscardStaleHanja(bool awaiting_presentation) {
  // Once the conversion is presented, the session owns candidate keys
  // through page and syllable changes. The renderer can update asynchronously.
  // A list whose window was requested but not yet acknowledged keeps its keys
  // too, so a key typed right after the window opens acts on that list.
  if (!conversion_ ||
      ((conversion_->presented || awaiting_presentation) &&
       (conversion_->managed_history || HanjaHistoryIsCurrent(true)))) {
    return false;
  }
  CancelHanja();
  return true;
}

bool KoreanSession::HanjaHistoryIsCurrent(bool allowed,
                                          const hanja::History* current) const {
  if (!conversion_) return true;
  const auto& conversion = *conversion_;
  if (!allowed) return !conversion.history && conversion.context_words.empty();
  return !conversion.history ||
         (conversion.managed_history
              // A config reload replaces the snapshot object even when the
              // history file did not change; that must not close an open list.
              ? (conversion.history.get() == current ||
                 (current && conversion.history->SameSnapshotAs(*current)))
              : conversion.history->IsCurrent());
}

std::string_view KoreanSession::OriginalSyllable() const {
  const auto& conversion = *conversion_;
  const size_t i = conversion.offset / kSyllableBytes;
  return std::string_view(conversion.original)
      .substr(
          conversion.original_offsets[i],
          conversion.original_offsets[i + 1] - conversion.original_offsets[i]);
}

std::vector<Candidate> KoreanSession::LookupHanja(
    std::string_view reading) const {
  const auto system = conversion_->dictionary
                          ? conversion_->dictionary->LookupExact(reading)
                          : std::vector<hanja::Candidate>();
  auto personal = user_dictionary_
                      ? user_dictionary_->Lookup(
                            KoreanUserDictionary::Match::kExact, reading,
                            std::numeric_limits<size_t>::max())
                      : std::vector<KoreanUserDictionary::Candidate>();
  std::vector<Candidate> rows;
  rows.reserve(personal.size() + system.size());
  std::unordered_set<std::string_view> seen;
  for (auto& item : personal) {
    rows.push_back(
        {std::move(item.text), std::move(item.comment), false, true});
    seen.insert(rows.back().text);
  }
  for (const auto& item : system) {
    // Prefer the registered comment when both dictionaries give the same
    // spelling. The bundled data can also repeat the spelling for each sense.
    if (seen.insert(item.text).second) {
      rows.push_back({std::string(item.text),
                      CandidateAnnotation(*conversion_->dictionary, item)});
    }
  }
  return rows;
}

void KoreanSession::FindHanjaSpans() {
  auto& conversion = *conversion_;
  if (!conversion.dictionary) return;
  const auto& segmenter = HanjaSegmenter();
  if (!segmenter) return;
  const auto analysis = segmenter->Analyze(conversion.normalized);
  const auto add_span = [&](const ko_morph::Morpheme& morph) {
    if (morph.hanja_noun &&
        !conversion.dictionary
             ->LookupExact(std::string_view(conversion.normalized)
                               .substr(morph.begin, morph.end - morph.begin),
                           hanja::ReadingContext::kAsWritten, 1)
             .empty()) {
      conversion.spans.push_back({morph.begin, morph.end});
    }
  };
  for (const auto& morph : analysis.morphemes) {
    if (morph.pos == ko_morph::Pos::NNG || morph.pos == ko_morph::Pos::NNP ||
        morph.pos == ko_morph::Pos::NNB) {
      add_span(morph);
      continue;
    }
    if (morph.pos == ko_morph::Pos::UNK) {
      const auto compound = segmenter->AnalyzeHanjaCompound(morph.lemma);
      for (auto part : compound) {
        part.begin += morph.begin;
        part.end += morph.begin;
        add_span(part);
      }
    }
    // A grammatical morpheme or unresolved prefix ends the nominal portion.
    break;
  }
  if (conversion.spans.empty() && !analysis.morphemes.empty() &&
      analysis.morphemes.front().pos == ko_morph::Pos::UNK) {
    if (const auto noun =
            segmenter->AnalyzeHanjaNounPrefix(conversion.normalized)) {
      add_span(*noun);
    }
  }
  for (const auto& ambiguity : analysis.ambiguous_hanja) {
    for (const auto& reading : ambiguity.readings) {
      for (const auto& morph : reading) {
        if (morph.hanja_noun && morph.end - morph.begin == kSyllableBytes) {
          conversion.ambiguous_syllables.push_back(morph.begin);
        }
      }
    }
  }
  std::ranges::sort(conversion.spans, [](HanjaSpan lhs, HanjaSpan rhs) {
    return lhs.begin == rhs.begin ? lhs.end < rhs.end : lhs.begin < rhs.begin;
  });
  conversion.spans.erase(
      std::unique(conversion.spans.begin(), conversion.spans.end()),
      conversion.spans.end());
}

void KoreanSession::PrepareHanjaModels() {
  HanjaSegmenter();
  PrepareHanjaContextModel();
}

void KoreanSession::RankHanja(std::string_view reading,
                              std::vector<Candidate>& rows) const {
  const bool preferred = conversion_->history &&
                         PromotePreferred(*conversion_->history, reading, rows);
  RankHanjaByContext(reading, conversion_->context_words, preferred, rows);
}

bool KoreanSession::ShowHanjaWord() {
  const auto reading = candidate_reading();
  auto rows = LookupHanja(reading);
  if (rows.empty()) return false;
  RankHanja(reading, rows);
  const auto& conversion = *conversion_;
  if (conversion.span_index >= conversion.spans.size() &&
      std::ranges::find(conversion.ambiguous_syllables, 0) !=
          conversion.ambiguous_syllables.end() &&
      (reading.size() == kSyllableBytes || IsHanjaNumeral(rows.front().text))) {
    rows.insert(std::ranges::find(rows, false, &Candidate::from_user_dictionary),
                {conversion.original, {}});
  }
  conversion_->focused = 0;
  conversion_->rows =
      std::make_shared<const std::vector<Candidate>>(std::move(rows));
  return true;
}

bool KoreanSession::StartHanja(const HanjaRequest& request) {
  if (request.reading.empty() ||
      request.reading.size() > kMaxHanjaReading * kSyllableBytes * 3) {
    return false;
  }
  conversion_.emplace(Conversion{});
  auto& conversion = *conversion_;
  conversion.original = request.reading;
  conversion.dictionary = request.dictionary;
  conversion.history = request.history;
  conversion.learn = request.learn;
  conversion.managed_history = request.managed_history;

  std::vector<Candidate> rows;
  if (request.symbols) {
    for (const auto symbol : request.symbols->Lookup(request.reading)) {
      rows.push_back({std::string(symbol), {}});
    }
  }
  if (!rows.empty()) {
    conversion.normalized = conversion.original;
    conversion.learn = false;
    conversion.history.reset();
    conversion.rows =
        std::make_shared<const std::vector<Candidate>>(std::move(rows));
    return true;
  }

  conversion.normalized =
      NormalizeReading(request.reading, conversion.original_offsets);
  if (!conversion.normalized.empty()) {
    conversion.context_words =
        HanjaContextWords(request.left_context, request.right_context);
    FindHanjaSpans();
    // Prefer the whole compound when the analysis reaches its end. An exact
    // user entry can also override the boundary before a particle or ending.
    const HanjaSpan whole{0, conversion.normalized.size()};
    auto& spans = conversion.spans;
    if (!spans.empty() && spans.front() != whole &&
        (spans.back().end == whole.end ||
         (user_dictionary_ && !user_dictionary_
                                   ->Lookup(KoreanUserDictionary::Match::kExact,
                                            conversion.normalized, 1)
                                   .empty()))) {
      std::erase_if(spans, [&](const HanjaSpan& span) { return span == whole; });
      spans.insert(spans.begin(), whole);
      if (ShowHanjaWord()) return true;
      spans.erase(spans.begin());
    }
    if (ShowHanjaWord()) return true;
    if (conversion.normalized.size() > kSyllableBytes) {
      conversion.per_character = true;
      if (AdvanceHanja()) return true;
    }
  }
  CancelHanja();
  return false;
}

bool KoreanSession::AdvanceHanja() {
  auto& conversion = *conversion_;
  while (conversion.offset < conversion.normalized.size()) {
    const auto reading = candidate_reading();
    auto rows = LookupHanja(reading);
    if (!rows.empty()) {
      RankHanja(reading, rows);
      rows.push_back({std::string(OriginalSyllable()), {}});
      if (std::ranges::find(conversion.ambiguous_syllables,
                            conversion.offset) !=
          conversion.ambiguous_syllables.end()) {
        std::rotate(std::ranges::find(rows, false,
                                      &Candidate::from_user_dictionary),
                    rows.end() - 1, rows.end());
      }
      conversion.rows =
          std::make_shared<const std::vector<Candidate>>(std::move(rows));
      conversion.focused = 0;
      return true;
    }
    conversion.replacement += OriginalSyllable();
    conversion.offset += kSyllableBytes;
  }
  return false;
}

KoreanSession::Output KoreanSession::SelectHanja(size_t index) {
  auto& conversion = *conversion_;
  const Candidate& row = (*conversion.rows)[index];
  const auto reading = candidate_reading();
  if (conversion.learn && !row.from_user_dictionary &&
      row.text != (conversion.per_character ? OriginalSyllable()
                                            : conversion.original)) {
    conversion.choices.push_back({std::string(reading), row.text});
  }
  const auto span = HanjaNounSpan();
  if (span) {
    conversion.replacement = conversion.original.substr(0, span->begin);
    conversion.replacement += row.text;
    conversion.replacement += conversion.original.substr(span->end);
  } else {
    conversion.replacement += row.text;
  }
  if (conversion.per_character) {
    conversion.offset += kSyllableBytes;
    if (AdvanceHanja()) {
      Output output;
      output.preedit = Preedit();
      output.hanja_ui_only = true;
      return output;
    }
  }

  Output output;
  output.commit = std::move(conversion.replacement);
  output.hanja_commit.emplace(
      std::move(conversion.original), std::move(conversion.choices),
      conversion.history, span, span ? row.text : std::string(),
      conversion.history || !conversion.context_words.empty(),
      conversion.spacing);
  Reset();
  return output;
}

std::optional<KoreanSession::Output> KoreanSession::HandleHanjaKey(
    const Key& key, bool active, const HanjaRequest* request) {
  using Kind = Key::Kind;
  using Action = Key::CandidateAction;
  const auto ui = [&](bool consumed = true) {
    Output output;
    output.preedit = Preedit();
    output.consumed = consumed;
    output.hanja_ui_only = true;
    return output;
  };
  if (key.kind == Kind::kHanja) {
    if (HasSpacingCandidates()) {
      CancelHanja();
      return ui();
    }
    if (!active || key.repeat) {
      if (!active) {
        CancelHanja();
      }
      return ui(false);
    }
    if (!conversion_) {
      if (request) {
        StartHanja(*request);
      }
      return ui();
    }
    const bool has_proper_span =
        std::ranges::any_of(conversion_->spans, [&](HanjaSpan span) {
          return span.end - span.begin < conversion_->normalized.size();
        });
    if (!conversion_->per_character &&
        conversion_->normalized.size() > kSyllableBytes) {
      if (has_proper_span &&
          conversion_->span_index < conversion_->spans.size()) {
        ++conversion_->span_index;
        const auto& spans = conversion_->spans;
        const HanjaSpan whole{0, conversion_->normalized.size()};
        if ((conversion_->span_index < spans.size() ||
             spans.front() != whole) &&
            ShowHanjaWord()) {
          return ui();
        }
      }
      conversion_->per_character = true;
      if (!AdvanceHanja()) {
        CancelHanja();
      }
      return ui();
    }
    if (conversion_->per_character && has_proper_span) {
      conversion_->per_character = false;
      conversion_->span_index = 0;
      conversion_->offset = 0;
      conversion_->replacement.clear();
      conversion_->choices.clear();
      if (!ShowHanjaWord()) CancelHanja();
      return ui();
    }
  }

  if (!conversion_ || key.kind == Kind::kModifier || key.kind == Kind::kKeyUp) {
    return std::nullopt;
  }
  if (!active) {
    CancelHanja();
    return std::nullopt;
  }
  auto& conversion = *conversion_;
  size_t& focus = conversion.focused;
  const size_t count = conversion.rows->size();
  const size_t page = focus / kHanjaPageSize * kHanjaPageSize;
  if (key.kind == Kind::kEnter) {
    return SelectHanja(focus);
  }
  if (key.kind == Kind::kHanja || key.kind == Kind::kSpace) {
    focus = page + kHanjaPageSize < count ? page + kHanjaPageSize : 0;
    return ui();
  }
  switch (key.candidate_action) {
    case Action::kCancel:
      CancelHanja();
      break;
    case Action::kPrevious:
      focus = focus == 0 ? count - 1 : focus - 1;
      break;
    case Action::kNext:
      focus = (focus + 1) % count;
      break;
    case Action::kTab:
    case Action::kPreviousPage:
      focus = page == 0 ? (count - 1) / kHanjaPageSize * kHanjaPageSize
                        : page - kHanjaPageSize;
      break;
    case Action::kNextPage:
      focus = page + kHanjaPageSize < count ? page + kHanjaPageSize : 0;
      break;
    case Action::kSelectNumber: {
      const size_t index = page + key.candidate_number;
      if (key.candidate_number < kHanjaPageSize && index < count) {
        return SelectHanja(index);
      }
      break;
    }
    case Action::kNone:
      CancelHanja();
      return std::nullopt;
  }
  return ui();
}

}  // namespace mozc
