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

#include "base/strings/unicode.h"
#include "hangul/jamo.h"
#include "session/korean_session.h"
#include "session/korean_user_dictionary.h"

namespace mozc {
namespace {

using Candidate = KoreanSession::Candidate;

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

void PromotePreferred(const hanja::History& history, std::string_view reading,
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
}

}  // namespace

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
  return conversion.per_character
             ? std::string_view(conversion.normalized)
                   .substr(conversion.offset, kSyllableBytes)
             : std::string_view(conversion.normalized);
}

void KoreanSession::MarkHanjaPresented() {
  if (conversion_) {
    conversion_->presented = true;
  } else if (suggestions_) {
    suggestions_->presented = true;
  }
}

bool KoreanSession::DiscardStaleHanja() {
  // Once the conversion is presented, the session owns candidate keys
  // through page and syllable changes. The renderer can update asynchronously.
  if (!conversion_ || (conversion_->presented && HanjaHistoryIsCurrent(true))) {
    return false;
  }
  CancelHanja();
  return true;
}

bool KoreanSession::HanjaHistoryIsCurrent(bool allowed) const {
  return !conversion_ || !conversion_->history ||
         (allowed && conversion_->history->IsCurrent());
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
  } else {
    conversion.normalized =
        NormalizeReading(request.reading, conversion.original_offsets);
    if (!conversion.normalized.empty()) {
      rows = LookupHanja(conversion.normalized);
    }
    if (rows.empty() && conversion.normalized.size() > kSyllableBytes) {
      conversion.per_character = true;
      if (AdvanceHanja()) {
        return true;
      }
    }
  }
  if (rows.empty()) {
    CancelHanja();
    return false;
  }
  if (conversion.history) {
    PromotePreferred(*conversion.history, conversion.normalized, rows);
  }
  conversion.rows =
      std::make_shared<const std::vector<Candidate>>(std::move(rows));
  return true;
}

bool KoreanSession::AdvanceHanja() {
  auto& conversion = *conversion_;
  while (conversion.offset < conversion.normalized.size()) {
    const auto reading = candidate_reading();
    auto rows = LookupHanja(reading);
    if (!rows.empty()) {
      if (conversion.history) {
        PromotePreferred(*conversion.history, reading, rows);
      }
      rows.push_back({std::string(OriginalSyllable()), {}});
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
      (!conversion.per_character || index + 1 != conversion.rows->size())) {
    conversion.choices.push_back({std::string(reading), row.text});
  }
  conversion.replacement += row.text;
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
  output.hanja_commit.emplace(std::move(conversion.original),
                              std::move(conversion.choices),
                              std::move(conversion.history));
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
    if (!conversion_->per_character &&
        conversion_->normalized.size() > kSyllableBytes) {
      conversion_->per_character = true;
      if (!AdvanceHanja()) {
        CancelHanja();
      }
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
