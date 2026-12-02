// Copyright 2026, mozc-ko contributors.
// SPDX-License-Identifier: BSD-3-Clause

#include <algorithm>
#include <cstddef>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_set>
#include <utility>
#include <vector>

#include "base/strings/unicode.h"
#include "session/korean_session.h"

namespace mozc {
namespace {

using Candidate = KoreanSession::Candidate;

// Inputs to this feature are modern Hangul syllables or one compatibility
// consonant. Each accepted syllable occupies three UTF-8 bytes.
constexpr size_t kSyllableBytes = 3;

bool IsModernHangul(std::string_view reading) {
  for (char32_t c : Utf8AsChars32(reading)) {
    if (c < 0xac00 || c > 0xd7a3) {
      return false;
    }
  }
  return true;
}

void PromotePreferred(const hanja::History& history, std::string_view reading,
                      std::vector<Candidate>& rows) {
  const auto preferred = history.Preferred(reading);
  const auto it = std::ranges::find(rows, preferred, &Candidate::text);
  if (it != rows.end()) {
    std::rotate(rows.begin(), it, it + 1);
  }
}

}  // namespace

const std::vector<KoreanSession::Candidate>* KoreanSession::candidates() const {
  return conversion_ ? conversion_->rows.get() : nullptr;
}

size_t KoreanSession::candidate_index() const {
  return conversion_ ? conversion_->focused : 0;
}

std::string_view KoreanSession::candidate_reading() const {
  if (!conversion_) {
    return {};
  }
  const auto& conversion = *conversion_;
  return conversion.per_character
             ? std::string_view(conversion.original)
                   .substr(conversion.offset, kSyllableBytes)
             : std::string_view(conversion.original);
}

std::vector<Candidate> KoreanSession::LookupHanja(
    std::string_view reading) const {
  std::vector<Candidate> rows;
  if (conversion_->dictionary) {
    std::unordered_set<std::string_view> seen;
    for (const auto& item : conversion_->dictionary->LookupExact(reading)) {
      // libhangul stores separate senses (and sometimes duplicates) for
      // the same spelling. Retain the first dictionary entry for each row.
      if (seen.insert(item.text).second) {
        rows.push_back({std::string(item.text), std::string(item.annotation)});
      }
    }
  }
  return rows;
}

bool KoreanSession::StartHanja(const HanjaRequest& request) {
  if (request.reading.empty() ||
      request.reading.size() > kMaxHanjaReading * kSyllableBytes) {
    return false;
  }
  auto& conversion = conversion_.emplace();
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
    conversion.learn = false;
    conversion.history.reset();
  } else if (IsModernHangul(request.reading)) {
    rows = LookupHanja(request.reading);
    if (rows.empty() && request.reading.size() > kSyllableBytes) {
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
    PromotePreferred(*conversion.history, request.reading, rows);
  }
  conversion.rows =
      std::make_shared<const std::vector<Candidate>>(std::move(rows));
  return true;
}

bool KoreanSession::AdvanceHanja() {
  auto& conversion = *conversion_;
  while (conversion.offset < conversion.original.size()) {
    const auto reading = candidate_reading();
    auto rows = LookupHanja(reading);
    if (!rows.empty()) {
      if (conversion.history) {
        PromotePreferred(*conversion.history, reading, rows);
      }
      rows.push_back({std::string(reading), {}});
      conversion.rows =
          std::make_shared<const std::vector<Candidate>>(std::move(rows));
      conversion.focused = 0;
      return true;
    }
    conversion.replacement += reading;
    conversion.offset += kSyllableBytes;
  }
  return false;
}

KoreanSession::Output KoreanSession::SelectHanja(size_t index) {
  auto& conversion = *conversion_;
  const Candidate& row = (*conversion.rows)[index];
  const auto reading = candidate_reading();
  if (conversion.learn && row.text != reading) {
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
                              std::move(conversion.choices));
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
        conversion_->original.size() > kSyllableBytes) {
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
