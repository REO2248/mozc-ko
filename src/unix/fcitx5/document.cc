// Copyright 2026, mozc-ko contributors.
// SPDX-License-Identifier: BSD-3-Clause

#include "unix/fcitx5/document.h"

#include <unicode/ubrk.h>
#include <unicode/utext.h>

#include <algorithm>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <string_view>

#include "fcitx-utils/capabilityflags.h"
#include "fcitx-utils/utf8.h"
#include "fcitx/inputcontext.h"
#include "fcitx/surroundingtext.h"

namespace mozc::fcitx5ko {
namespace {

using Capability = fcitx::CapabilityFlag;
// Fail closed for clients that supply an unbounded document. Use the entire
// reported window so a segmenter sees both sides of a range and its context.
constexpr size_t kMaxSnapshotBytes = 16 * 1024;

size_t CharacterCount(std::string_view text) {
  return text.empty() ? 0 : fcitx::utf8::lengthValidated(text);
}

size_t ByteOffset(std::string_view text, size_t characters) {
  return characters == 0
             ? 0
             : fcitx::utf8::nextNChar(text.begin(), characters) - text.begin();
}

bool IsHangul(uint32_t ch) {
  return (ch >= 0xac00 && ch <= 0xd7a3) || (ch >= 0x1100 && ch <= 0x11ff) ||
         (ch >= 0x3131 && ch <= 0x318e);
}

constexpr std::string_view kAsciiSeparators = " \t\n\r";
constexpr std::string_view kIdeographicSpace = "\u3000";

bool StartsAtTokenBoundary(std::string_view text) {
  return text.empty() || text.starts_with(kIdeographicSpace) ||
         kAsciiSeparators.find(text.front()) != std::string_view::npos;
}

bool EndsAtTokenBoundary(std::string_view text) {
  return text.empty() || text.ends_with(kIdeographicSpace) ||
         kAsciiSeparators.find(text.back()) != std::string_view::npos;
}

}  // namespace

bool DirectInput(fcitx::CapabilityFlags flags) {
  return flags.testAny(fcitx::CapabilityFlags(Capability::PasswordOrSensitive) |
                       Capability::Disable | Capability::Email |
                       Capability::Digit | Capability::Number |
                       Capability::Dialable | Capability::Url);
}

bool DirectInput(const fcitx::InputContext& ic) {
  return DirectInput(ic.capabilityFlags());
}

std::optional<Document> ReadDocument(const fcitx::InputContext& ic) {
  const auto& surrounding = ic.surroundingText();
  if (!ic.capabilityFlags().test(Capability::SurroundingText) ||
      DirectInput(ic) || !surrounding.isValid()) {
    return std::nullopt;
  }
  const std::string& text = surrounding.text();
  const auto cursor = surrounding.cursor();
  const auto anchor = surrounding.anchor();
  if (text.size() > kMaxSnapshotBytes) {
    return std::nullopt;
  }
  const size_t count = CharacterCount(text);
  const auto [first, last] = std::minmax(cursor, anchor);
  if (count == fcitx::utf8::INVALID_LENGTH || last > count) {
    return std::nullopt;
  }
  return Document{text, cursor, anchor, ByteOffset(text, first),
                  ByteOffset(text, last)};
}

Document Document::AfterEdit(std::string_view insertion,
                             Deletion deletion) const {
  const auto first_character = deletion.size == 0
                                   ? std::min(cursor, anchor)
                                   : static_cast<int>(cursor) + deletion.offset;
  const size_t first = ByteOffset(text, first_character);
  const size_t last = deletion.size == 0
                          ? end
                          : ByteOffset(text, first_character + deletion.size);
  const auto new_cursor =
      static_cast<unsigned int>(first_character + CharacterCount(insertion));
  const size_t new_byte = first + insertion.size();
  Document result{text, new_cursor, new_cursor, new_byte, new_byte};
  result.text.replace(first, last - first, insertion);
  return result;
}

bool Document::GraphemeRange(size_t first, size_t last) const {
  UErrorCode status = U_ZERO_ERROR;
  UText utf8 = UTEXT_INITIALIZER;
  utext_openUTF8(&utf8, text.data(), text.size(), &status);
  std::unique_ptr<UBreakIterator, decltype(&ubrk_close)> breaks(
      ubrk_open(UBRK_CHARACTER, "root", nullptr, 0, &status), ubrk_close);
  if (U_SUCCESS(status)) {
    ubrk_setUText(breaks.get(), &utf8, &status);
  }
  const bool valid = U_SUCCESS(status) &&
                     ubrk_isBoundary(breaks.get(), first) &&
                     ubrk_isBoundary(breaks.get(), last);
  utext_close(&utf8);
  return valid;
}

std::string_view HangulSuffix(std::string_view text) {
  auto first = text.begin();
  for (auto it = text.begin(); it != text.end();) {
    const bool hangul = IsHangul(fcitx::utf8::getChar(it, text.end()));
    it = fcitx::utf8::nextChar(it);
    if (!hangul) {
      first = it;
    }
  }
  return {first, text.end()};
}

std::string_view TokenSuffix(std::string_view text) {
  const size_t ascii = text.find_last_of(kAsciiSeparators);
  const size_t ideographic = text.rfind(kIdeographicSpace);
  return text.substr(std::max(
      ascii == text.npos ? 0 : ascii + 1,
      ideographic == text.npos ? 0 : ideographic + kIdeographicSpace.size()));
}

std::optional<Deletion> Replacement(std::string_view original,
                                    std::string_view preedit,
                                    const std::optional<Document>& document,
                                    bool hanja) {
  if (!original.ends_with(preedit)) {
    return std::nullopt;
  }
  const bool next_word = original.empty();
  original.remove_suffix(preedit.size());
  if (!document) {
    return !next_word && original.empty() ? std::optional(Deletion{})
                                          : std::nullopt;
  }
  const auto& doc = *document;
  if (next_word) {
    if (doc.selected() || !doc.before().ends_with(' ') ||
        !StartsAtTokenBoundary(doc.after()) ||
        !doc.GraphemeRange(doc.begin, doc.end)) {
      return std::nullopt;
    }
    return Deletion{};
  }

  size_t start = doc.begin;
  if (doc.selected()) {
    if (!preedit.empty() || doc.selection() != original) {
      return std::nullopt;
    }
  } else {
    if (!doc.before().ends_with(original)) {
      return std::nullopt;
    }
    start -= original.size();
  }
  if (!doc.GraphemeRange(start, doc.end) ||
      (!hanja &&
       (!EndsAtTokenBoundary(std::string_view(doc.text).substr(0, start)) ||
        !StartsAtTokenBoundary(doc.after())))) {
    return std::nullopt;
  }
  const auto length = static_cast<unsigned int>(CharacterCount(original));
  return Deletion{doc.cursor < doc.anchor ? 0 : -static_cast<int>(length),
                  length};
}

}  // namespace mozc::fcitx5ko
