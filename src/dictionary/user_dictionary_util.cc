// Copyright 2010-2021, Google Inc.
// All rights reserved.
//
// Redistribution and use in source and binary forms, with or without
// modification, are permitted provided that the following conditions are
// met:
//
//     * Redistributions of source code must retain the above copyright
// notice, this list of conditions and the following disclaimer.
//     * Redistributions in binary form must reproduce the above
// copyright notice, this list of conditions and the following disclaimer
// in the documentation and/or other materials provided with the
// distribution.
//     * Neither the name of Google Inc. nor the names of its
// contributors may be used to endorse or promote products derived from
// this software without specific prior written permission.
//
// THIS SOFTWARE IS PROVIDED BY THE COPYRIGHT HOLDERS AND CONTRIBUTORS
// "AS IS" AND ANY EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT
// LIMITED TO, THE IMPLIED WARRANTIES OF MERCHANTABILITY AND FITNESS FOR
// A PARTICULAR PURPOSE ARE DISCLAIMED. IN NO EVENT SHALL THE COPYRIGHT
// OWNER OR CONTRIBUTORS BE LIABLE FOR ANY DIRECT, INDIRECT, INCIDENTAL,
// SPECIAL, EXEMPLARY, OR CONSEQUENTIAL DAMAGES (INCLUDING, BUT NOT
// LIMITED TO, PROCUREMENT OF SUBSTITUTE GOODS OR SERVICES; LOSS OF USE,
// DATA, OR PROFITS; OR BUSINESS INTERRUPTION) HOWEVER CAUSED AND ON ANY
// THEORY OF LIABILITY, WHETHER IN CONTRACT, STRICT LIABILITY, OR TORT
// (INCLUDING NEGLIGENCE OR OTHERWISE) ARISING IN ANY WAY OUT OF THE USE
// OF THIS SOFTWARE, EVEN IF ADVISED OF THE POSSIBILITY OF SUCH DAMAGE.

#include "dictionary/user_dictionary_util.h"

#include <string.h>

#include <algorithm>
#include <optional>
#include <string>
#include <utility>

#include "absl/log/log.h"
#include "absl/status/status.h"
#include "absl/strings/string_view.h"
#include "base/config_file_stream.h"
#include "base/strings/japanese.h"
#include "base/strings/unicode.h"
#include "base/text_normalizer.h"
#include "base/vlog.h"
#include "hangul/jamo.h"
#include "protocol/user_dictionary_storage.pb.h"

namespace mozc {
namespace user_dictionary {
namespace {

// Maximum string length in UserDictionaryEntry's field
constexpr size_t kMaxStringSize = 300;
constexpr absl::string_view kInvalidChars = "\n\r\t";
constexpr absl::string_view kUserDictionaryFile = "user://user_dictionary.db";

bool InternalValidateNormalizedReading(const absl::string_view reading) {
  auto InRange = [](const char32_t c, const char32_t lo, const char32_t hi) {
    return lo <= c && c <= hi;
  };
  for (const char32_t c : Utf8AsChars32(reading)) {
    if (!InRange(c, 0x0021, 0x007E) &&  // Basic Latin (Ascii)
        !InRange(c, 0x3041, 0x3096) &&  // Hiragana
        !InRange(c, 0x309B, 0x309C) &&  // KATAKANA-HIRAGANA VOICED/SEMI-VOICED
                                        // SOUND MARK
        !InRange(c, 0x30FB, 0x30FC) &&  // Nakaten, Prolonged sound mark
        !InRange(c, 0x3001, 0x3002) &&  // Japanese punctuation marks
        !InRange(c, 0x300C, 0x300F) &&  // Japanese brackets
        !InRange(c, 0x301C, 0x301C)) {  // Japanese Wavedash
      LOG(INFO) << "Invalid character in reading.";
      return false;
    }
  }
  return true;
}

bool IsTooLongString(absl::string_view str) {
  return str.size() > kMaxStringSize;
}

bool ContainsInvalidChars(absl::string_view str) {
  return (str.find_first_of(kInvalidChars) != absl::string_view::npos ||
          !strings::IsValidUtf8(str));
}

bool ContainsControlCharacter(std::string_view text) {
  for (char32_t c : Utf8AsChars32(text)) {
    if (c < 0x20 || (c >= 0x7f && c <= 0x9f) || c == 0x061c || c == 0x200e ||
        c == 0x200f || (c >= 0x202a && c <= 0x202e) ||
        (c >= 0x2066 && c <= 0x2069)) {
      return true;
    }
  }
  return false;
}

}  // namespace

absl::Status ToStatus(ExtendedErrorCode code) {
  return absl::Status(static_cast<absl::StatusCode>(code), "Extended Error");
}

bool IsValidReading(const absl::string_view reading) {
  return InternalValidateNormalizedReading(NormalizeReading(reading));
}

std::span<const std::string_view> KoreanPosTags() {
  // Boundary is a sentence marker in the segmenter.
  static constexpr std::string_view tags[] = {
#define KO_POS(tag, coarse) #tag,
#include "ko_morph/pos.def"
#undef KO_POS
  };
  return std::span(tags).subspan(1);
}

bool IsKoreanPos(std::string_view tag) {
  return std::ranges::find(KoreanPosTags(), tag) != KoreanPosTags().end();
}

std::string NormalizeKoreanReading(std::string_view reading) {
  if (reading.empty() || reading.size() > 3 * kMaxStringSize) {
    return {};
  }
  const auto decoded = hangul::DecodeUtf8(reading);
  if (!decoded) {
    return {};
  }
  const auto& chars = *decoded;
  std::u32string normalized;
  for (size_t i = 0; i < chars.size();) {
    const char32_t c = chars[i++];
    if (c == U' ') {
      if (normalized.empty() || normalized.back() == U' ' ||
          i == chars.size()) {
        return {};
      }
      normalized.push_back(c);
      continue;
    }
    auto syllable = hangul::DecomposeSyllable(c);
    if (!syllable && i < chars.size()) {
      if (const auto composed = hangul::ComposeSyllable(c, chars[i], 0)) {
        ++i;
        syllable = hangul::DecomposeSyllable(*composed);
      }
    }
    if (!syllable) {
      return {};
    }
    if (!syllable->t && i < chars.size() && chars[i] >= 0x11a8 &&
        chars[i] <= 0x11c2) {
      syllable->t = chars[i++];
    }
    normalized.push_back(
        *hangul::ComposeSyllable(syllable->l, syllable->v, syllable->t));
  }
  return strings::Utf32ToUtf8(normalized);
}

void ApplyEntryEdit(UserDictionary::Entry& entry, std::string reading,
                    std::string value, std::string comment,
                    std::string_view korean_pos,
                    UserDictionary::PosType japanese_pos) {
  if (!korean_pos.empty()) {
    const bool converting = !entry.has_korean_pos();
    if (converting || entry.korean_pos() != korean_pos) {
      entry.set_korean_pos(korean_pos);
      entry.clear_pos();
    }
    if (converting || reading != entry.key()) {
      if (auto normalized = NormalizeKoreanReading(reading);
          !normalized.empty()) {
        reading = std::move(normalized);
      }
    }
  } else if (entry.has_korean_pos() || entry.pos() != japanese_pos ||
             (!entry.has_pos() && !entry.has_key())) {
    entry.clear_korean_pos();
    entry.set_pos(japanese_pos);
  }
  if (entry.key() != reading) entry.set_key(std::move(reading));
  if (entry.value() != value) entry.set_value(std::move(value));
  if (entry.comment() != comment) entry.set_comment(std::move(comment));
  if (!entry.has_korean_pos()) SanitizeEntry(&entry);
}

std::string NormalizeReading(const absl::string_view input) {
  std::string tmp1 = japanese::FullWidthAsciiToHalfWidthAscii(input);
  std::string tmp2 = japanese::HalfWidthKatakanaToFullWidthKatakana(tmp1);
  return japanese::NormalizeVoicedSoundMark(japanese::KatakanaToHiragana(tmp2));
}

absl::Status ValidateEntry(
    const user_dictionary::UserDictionary::Entry& entry) {
  // Validate reading.
  absl::string_view reading = entry.key();
  if (reading.empty()) {
    MOZC_VLOG(1) << "key is empty";
    return ToStatus(ExtendedErrorCode::READING_EMPTY);
  }
  if (IsTooLongString(reading)) {
    MOZC_VLOG(1) << "Too long key.";
    return ToStatus(ExtendedErrorCode::READING_TOO_LONG);
  }
  if (ContainsInvalidChars(reading)) {
    MOZC_VLOG(1) << "Invalid reading";
    return ToStatus(ExtendedErrorCode::READING_CONTAINS_INVALID_CHARACTER);
  }

  if (entry.has_korean_pos() && NormalizeKoreanReading(reading).empty()) {
    return ToStatus(ExtendedErrorCode::READING_CONTAINS_INVALID_CHARACTER);
  }

  // Validate word.
  absl::string_view word = entry.value();
  if (word.empty()) {
    return ToStatus(ExtendedErrorCode::WORD_EMPTY);
  }
  if (IsTooLongString(word)) {
    MOZC_VLOG(1) << "Too long value.";
    return ToStatus(ExtendedErrorCode::WORD_TOO_LONG);
  }
  if (ContainsInvalidChars(word)) {
    MOZC_VLOG(1) << "Invalid character in value.";
    return ToStatus(ExtendedErrorCode::WORD_CONTAINS_INVALID_CHARACTER);
  }

  // Validate comment.
  absl::string_view comment = entry.comment();
  if (IsTooLongString(comment)) {
    MOZC_VLOG(1) << "Too long comment.";
    return ToStatus(ExtendedErrorCode::COMMENT_TOO_LONG);
  }
  if (ContainsInvalidChars(comment)) {
    MOZC_VLOG(1) << "Invalid character in comment.";
    return ToStatus(ExtendedErrorCode::COMMENT_CONTAINS_INVALID_CHARACTER);
  }

  // Validate pos.
  if (entry.has_korean_pos()) {
    if (!IsKoreanPos(entry.korean_pos())) {
      return ToStatus(ExtendedErrorCode::INVALID_POS_TYPE);
    }
    if (ContainsControlCharacter(word)) {
      return ToStatus(ExtendedErrorCode::WORD_CONTAINS_INVALID_CHARACTER);
    }
    if (ContainsControlCharacter(comment)) {
      return ToStatus(ExtendedErrorCode::COMMENT_CONTAINS_INVALID_CHARACTER);
    }
  } else if (!entry.has_pos() ||
             !user_dictionary::UserDictionary::PosType_IsValid(entry.pos())) {
    MOZC_VLOG(1) << "Invalid POS";
    return ToStatus(ExtendedErrorCode::INVALID_POS_TYPE);
  }

  return absl::OkStatus();
}

// static
bool SanitizeEntry(user_dictionary::UserDictionary::Entry* entry) {
  auto sanitize_field = [](std::string& field) -> bool {
    if (std::optional<std::string> sanitized =
            TextNormalizer::SanitizeText(field, kMaxStringSize)) {
      field = *std::move(sanitized);
      return true;
    }
    return false;
  };

  bool modified = false;
  modified |= sanitize_field(*entry->mutable_key());
  modified |= sanitize_field(*entry->mutable_value());
  modified |= sanitize_field(*entry->mutable_comment());
  if (!user_dictionary::UserDictionary::PosType_IsValid(entry->pos())) {
    // Fallback to NOUN.
    entry->set_pos(user_dictionary::UserDictionary::NOUN);
    modified = true;
  }
  return modified;
}

absl::Status ValidateDictionaryName(const absl::string_view dictionary_name) {
  if (dictionary_name.empty()) {
    MOZC_VLOG(1) << "Empty dictionary name.";
    return ToStatus(ExtendedErrorCode::DICTIONARY_NAME_EMPTY);
  }
  if (IsTooLongString(dictionary_name)) {
    MOZC_VLOG(1) << "Too long dictionary name";
    return ToStatus(ExtendedErrorCode::DICTIONARY_NAME_TOO_LONG);
  }
  if (ContainsInvalidChars(dictionary_name)) {
    MOZC_VLOG(1) << "Invalid character in dictionary name.";
    return ToStatus(
        ExtendedErrorCode::DICTIONARY_NAME_CONTAINS_INVALID_CHARACTER);
  }

  return absl::OkStatus();
}

std::string GetUserDictionaryFileName() {
  return ConfigFileStream::GetFileName(kUserDictionaryFile);
}

}  // namespace user_dictionary
}  // namespace mozc
