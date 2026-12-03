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

#include "client/user_dictionary/user_dictionary_importer.h"

#ifdef _WIN32
#include <windows.h>
#endif

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <ios>
#include <memory>
#include <string>
#include <tuple>
#include <utility>
#include <vector>

#include "absl/base/attributes.h"
#include "absl/base/no_destructor.h"
#include "absl/container/flat_hash_map.h"
#include "absl/container/flat_hash_set.h"
#include "absl/log/check.h"
#include "absl/log/log.h"
#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "absl/strings/match.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_split.h"
#include "absl/strings/string_view.h"
#include "absl/strings/strip.h"
#include "base/file_stream.h"
#include "base/japanese_util.h"
#include "base/number_util.h"
#include "base/strings/unicode.h"
#include "base/util.h"
#include "base/vlog.h"
#include "client/user_dictionary/user_dictionary_storage.h"
#include "dictionary/user_dictionary_util.h"
#include "gui/base/encoding_util.h"
#include "protocol/user_dictionary_storage.pb.h"

namespace mozc {
namespace user_dictionary {
namespace {

using ::mozc::user_dictionary::UserDictionary;

auto EntryKey(const UserDictionary::Entry& entry) {
  return std::tuple<absl::string_view, absl::string_view, int,
                    absl::string_view>(entry.key(), entry.value(), entry.pos(),
                                       entry.korean_pos());
}

// Normalizes POS (removes full width ascii and half width katakana).
std::string NormalizePos(absl::string_view input) {
  std::string tmp = japanese_util::FullWidthAsciiToHalfWidthAscii(input);
  return japanese_util::HalfWidthKatakanaToFullWidthKatakana(tmp);
}

std::pair<absl::string_view, absl::string_view> SplitPosAndLocale(
    const absl::string_view pos ABSL_ATTRIBUTE_LIFETIME_BOUND) {
  return absl::StrSplit(pos, absl::MaxSplits(':', 1));
}

// hash_map from third_party IME pos to Mozc pos.
// A data type to hold conversion rules of POSes. If mozc_pos is set to be an
// empty string (""), it means that words of the POS should be ignored in Mozc.
// key: string user POS defined in third_party_pos_map.def
// value: PosType enum.
using PosMap = absl::flat_hash_map<absl::string_view, UserDictionary::PosType>;

// Include actual POS mapping rules defined outside the file.
#include "dictionary/pos_map.inc"

bool IsKoreanTextFormat(IMEType type) {
  return type == KOREAN_TSV || type == KOREAN_TWO_COLUMN || type == NALGAESET;
}

bool ContainsSpace(std::string_view s) {
  return s.find_first_of(" \t") != s.npos;
}

absl::StatusOr<std::string> DecodeUtf16(std::string_view bytes,
                                        bool big_endian) {
  if (bytes.size() % 2 != 0) {
    return absl::InvalidArgumentError("Incomplete UTF-16 code unit.");
  }
  const auto unit = [&](size_t i) {
    const auto first = static_cast<unsigned char>(bytes[i]);
    const auto second = static_cast<unsigned char>(bytes[i + 1]);
    return big_endian ? (first << 8) | second : (second << 8) | first;
  };
  std::string result;
  result.reserve(bytes.size());
  for (size_t i = 0; i < bytes.size(); i += 2) {
    char32_t c = unit(i);
    if (c >= 0xd800 && c <= 0xdbff && i + 2 < bytes.size()) {
      const char32_t trail = unit(i + 2);
      if (trail >= 0xdc00 && trail <= 0xdfff) {
        c = 0x10000 + ((c - 0xd800) << 10) + (trail - 0xdc00);
        i += 2;
      }
    }
    if (c == 0 || (c >= 0xd800 && c <= 0xdfff)) {
      return absl::InvalidArgumentError("Invalid UTF-16 character.");
    }
    strings::StrAppendChar32(&result, c);
  }
  return result;
}

absl::StatusOr<std::string> DecodeCp949(std::string_view bytes) {
#ifdef _WIN32
  if (bytes.empty()) {
    return std::string();
  }
  constexpr UINT kCp949 = 949;
  const int units = ::MultiByteToWideChar(
      kCp949, MB_ERR_INVALID_CHARS, bytes.data(), bytes.size(), nullptr, 0);
  if (units > 0) {
    std::wstring utf16(units, L'\0');
    if (::MultiByteToWideChar(kCp949, MB_ERR_INVALID_CHARS, bytes.data(),
                              bytes.size(), utf16.data(), units) == units) {
      return DecodeUtf16(
          std::string_view(reinterpret_cast<const char*>(utf16.data()),
                           utf16.size() * sizeof(wchar_t)),
          false);
    }
  }
  return absl::InvalidArgumentError("Invalid CP949 byte sequence.");
#else
  return absl::UnimplementedError("CP949 import requires Windows.");
#endif
}

}  // namespace

// Convert POS of a third party IME to that of Mozc using the given mapping.
bool ConvertEntry(const RawEntry& from, UserDictionary::Entry* to) {
  const PosMap& pos_map = *kPosMap;

  if (to == nullptr) {
    LOG(ERROR) << "Null pointer is passed.";
    return false;
  }

  to->Clear();

  if (IsKoreanPos(from.pos)) {
    to->set_key(NormalizeKoreanReading(from.key));
    to->set_value(from.value);
    to->set_comment(from.comment);
    to->set_korean_pos(from.pos);
    return ValidateEntry(*to).ok();
  }

  if (from.pos.empty()) {
    return false;
  }

  const std::string normalized_pos = NormalizePos(from.pos);
  auto [pos, locale] = SplitPosAndLocale(normalized_pos);

  // ATOK's POS has a special marker for distinguishing auto-registered
  // words/manually-registered words. Remove the mark here.
  absl::ConsumeSuffix(&pos, "$");
  absl::ConsumeSuffix(&pos, "*");

  // Search for mapping for the given POS.
  const auto it = pos_map.find(pos);
  if (it == pos_map.end()) {
    LOG(WARNING) << "Invalid POS.";
    return false;
  }

  const UserDictionary::PosType pos_type = it->second;
  if (!UserDictionary::PosType_IsValid(pos_type)) {
    return false;
  }

  to->set_key(user_dictionary::NormalizeReading(from.key));
  to->set_value(from.value);
  to->set_pos(pos_type);

  // Copy comment.
  if (!from.comment.empty()) {
    to->set_comment(from.comment);
  }

  // Sets locale field.
  if (!locale.empty()) {
    to->set_locale(locale);
  }

  // Validation.
  return user_dictionary::ValidateEntry(*to).ok();
}

static absl::Status ImportEntries(InputIteratorInterface* iter,
                                  UserDictionary* user_dic,
                                  ImportSummary* summary, size_t max_rows) {
  if (iter == nullptr || user_dic == nullptr) {
    LOG(ERROR) << "iter or user_dic is nullptr";
    return ToStatus(ExtendedErrorCode::IMPORT_FATAL);
  }

  ExtendedErrorCode ret = ExtendedErrorCode::OK;

  absl::flat_hash_set<decltype(EntryKey(UserDictionary::Entry()))>
      existent_entries;
  for (const auto& entry : user_dic->entries()) {
    existent_entries.insert(EntryKey(entry));
  }

  RawEntry raw_entry;
  size_t rows = 0;
  while (iter->Next(&raw_entry)) {
    if (++rows > max_rows) {
      LOG(WARNING) << "Too many words in one dictionary";
      return ToStatus(ExtendedErrorCode::IMPORT_TOO_MANY_WORDS);
    }

    if (!raw_entry.malformed && raw_entry.key.empty() &&
        raw_entry.value.empty() && raw_entry.comment.empty()) {
      // Empty entry is just skipped. It could be annoying if we show a
      // warning dialog when these empty candidates exist.
      continue;
    }

    UserDictionary::Entry entry;
    if (raw_entry.malformed || !ConvertEntry(raw_entry, &entry)) {
      LOG(WARNING) << "Entry is not valid";
      ret = ExtendedErrorCode::IMPORT_INVALID_ENTRIES;
      if (summary && summary->invalid_rows++ == 0) {
        summary->first_invalid_line = raw_entry.line_number;
      }
      continue;
    }

    // Don't register words if it is already in the current dictionary.
    if (existent_entries.contains(EntryKey(entry))) {
      continue;
    }
    if (mozc::UserDictionaryStorage::IsDictionaryFull(*user_dic)) {
      LOG(WARNING) << "Too many words in one dictionary";
      return ToStatus(ExtendedErrorCode::IMPORT_TOO_MANY_WORDS);
    }

    user_dic->mutable_entries()->Add(std::move(entry));
    existent_entries.insert(
        EntryKey(user_dic->entries(user_dic->entries_size() - 1)));
  }

  return ret == ExtendedErrorCode::OK ? absl::OkStatus() : ToStatus(ret);
}

absl::Status ImportFromIterator(InputIteratorInterface* iter,
                                UserDictionary* user_dic) {
  return ImportEntries(iter, user_dic, nullptr,
                       mozc::UserDictionaryStorage::max_entry_size());
}

absl::Status ImportFromTextLineIterator(IMEType ime_type,
                                        TextLineIteratorInterface* iter,
                                        UserDictionary* user_dic,
                                        ImportSummary* summary) {
  if (iter && user_dic && !iter->IsAvailable()) {
    if (summary) {
      *summary = {.ime_type = ime_type == IME_AUTO_DETECT ? MOZC : ime_type};
    }
    return absl::OkStatus();
  }
  TextInputIterator text_iter(ime_type, iter);
  if (summary) {
    *summary = {.ime_type = text_iter.ime_type()};
  }
  if (text_iter.ime_type() == NUM_IMES) {
    return ToStatus(ExtendedErrorCode::IMPORT_NOT_SUPPORTED);
  }

  return ImportEntries(&text_iter, user_dic, summary,
                       mozc::UserDictionaryStorage::max_entry_size());
}

StringTextLineIterator::StringTextLineIterator(absl::string_view data)
    : data_(data), first_(data_.begin()) {}

bool StringTextLineIterator::IsAvailable() const {
  return data_.end() != first_;
}

bool StringTextLineIterator::Next(std::string* line) {
  if (!IsAvailable()) {
    return false;
  }

  constexpr absl::string_view kCRLF("\r\n");
  for (auto it = first_; it != data_.end(); ++it) {
    if (*it == '\n' || *it == '\r') {
      line->assign(
          first_,
          first_ + std::min<size_t>(it - first_, kMaxDictionaryLineBytes + 1));
      // Handles CR/LF issue.
      if (absl::string_view(std::to_address(it), data_.end() - it)
              .starts_with(kCRLF)) {
        ++it;
      }
      first_ = ++it;
      return true;
    }
  }

  line->assign(first_, first_ + std::min<size_t>(data_.end() - first_,
                                                 kMaxDictionaryLineBytes + 1));
  first_ = data_.end();
  return true;
}

void StringTextLineIterator::Reset() { first_ = data_.begin(); }

TextInputIterator::TextInputIterator(IMEType ime_type,
                                     TextLineIteratorInterface* iter)
    : ime_type_(NUM_IMES), iter_(iter) {
  CHECK(iter_);
  if (!iter_->IsAvailable()) {
    return;
  }

  IMEType guessed_type = NUM_IMES;
  std::string line;
  while (iter_->Next(&line)) {
    if (!line.empty()) {
      guessed_type = GuessIMEType(line);
      break;
    }
  }
  iter_->Reset();

  ime_type_ = DetermineFinalIMEType(ime_type, guessed_type);

  MOZC_VLOG(1) << "Setting type to: " << static_cast<int>(ime_type_);
}

bool TextInputIterator::IsAvailable() const {
  DCHECK(iter_);
  return ((korean_candidate_index_ < korean_candidates_.size() ||
           iter_->IsAvailable()) &&
          ime_type_ != IME_AUTO_DETECT && ime_type_ != NUM_IMES);
}

bool TextInputIterator::Next(RawEntry* entry) {
  DCHECK(iter_);
  if (!IsAvailable()) {
    LOG(ERROR) << "iterator is not available";
    return false;
  }

  if (entry == nullptr) {
    LOG(ERROR) << "Entry is nullptr";
    return false;
  }

  entry->Clear();
  entry->line_number = line_number_;
  if (korean_candidate_index_ < korean_candidates_.size()) {
    entry->key = korean_reading_;
    entry->value = std::move(korean_candidates_[korean_candidate_index_++]);
    entry->pos = "NNG";
    return true;
  }

  std::string line;
  while (iter_->Next(&line)) {
    entry->line_number = ++line_number_;
    if (line.size() > kMaxDictionaryLineBytes) {
      entry->malformed = true;
      korean_reading_.clear();
      return true;
    }
    Util::ChopReturns(&line);
    // Skip empty lines.
    if (line.empty()) {
      continue;
    }
    // Skip comment lines.
    // TODO(yukawa): Use string::front once C++11 is enabled on Mac.
    if (((ime_type_ == MSIME || ime_type_ == ATOK) && line[0] == '!') ||
        ((ime_type_ == MOZC || ime_type_ == GBOARD_V1) && line[0] == '#') ||
        (ime_type_ == KOTOERI && line.starts_with("//"))) {
      continue;
    }

    std::vector<std::string> values;
    switch (ime_type_) {
      case NALGAESET: {
        values = absl::StrSplit(line, '\t');
        if (!values[0].empty()) {
          korean_reading_ = ContainsSpace(values[0])
                                ? std::string()
                                : NormalizeKoreanReading(values[0]);
          if (values.size() == 1 && !korean_reading_.empty()) {
            continue;
          }
          // The compact form contains a string of individual code points.
          // Return the first candidate now and queue the rest.
          if (values.size() == 2 && !korean_reading_.empty() &&
              !ContainsSpace(values[1]) && strings::IsValidUtf8(values[1]) &&
              strings::CharsLen(values[1]) <= kMaxNalgaesetCompactCandidates) {
            korean_candidates_.clear();
            for (auto candidate : Utf8AsChars(values[1])) {
              korean_candidates_.emplace_back(candidate);
            }
            korean_candidate_index_ = 0;
            if (!korean_candidates_.empty()) {
              return Next(entry);
            }
          }
          korean_reading_.clear();
        } else if ((values.size() == 2 || values.size() == 3) &&
                   !korean_reading_.empty() && !values[1].empty() &&
                   !ContainsSpace(values[1])) {
          entry->key = korean_reading_;
          entry->value = std::move(values[1]);
          entry->pos = "NNG";
          if (values.size() == 3) {
            entry->comment = std::move(values[2]);
          }
          return true;
        }
        entry->malformed = true;
        return true;
      }
      case KOREAN_TSV:
      case KOREAN_TWO_COLUMN:
        if (line.starts_with("#") ||
            (ime_type_ == KOREAN_TWO_COLUMN && line.starts_with("!"))) {
          continue;
        }
        [[fallthrough]];
      case MSIME:
      case ATOK:
      case MOZC:
      case GBOARD_V1:
        values = absl::StrSplit(line, '\t', absl::AllowEmpty());
        if (IsKoreanTextFormat(ime_type_)) {
          if (values.size() < 2 || values.size() > 4 ||
              (ime_type_ == KOREAN_TWO_COLUMN && values.size() != 2)) {
            entry->malformed = true;
            return true;
          }
          entry->key = std::move(values[0]);
          entry->value = std::move(values[1]);
          entry->pos = values.size() < 3 || values[2].empty()
                           ? "NNG"
                           : std::move(values[2]);
          if (!IsKoreanPos(entry->pos)) {
            entry->pos.clear();
          }
          if (values.size() == 4) {
            entry->comment = std::move(values[3]);
          }
          return true;
        }
        if (ime_type_ == MOZC && values.size() == 2 &&
            !NormalizeKoreanReading(values[0]).empty()) {
          entry->key = std::move(values[0]);
          entry->value = std::move(values[1]);
          entry->pos = "NNG";
          return true;
        }
        if (values.size() < 3) {
          continue;  // Ignore this line.
        }
        if (ime_type_ == MOZC && values.size() > 4 &&
            !NormalizeKoreanReading(values[0]).empty()) {
          entry->malformed = true;
          return true;
        }
        entry->key = std::move(values[0]);
        entry->value = std::move(values[1]);
        if (ime_type_ == GBOARD_V1) {
          // values[2] specifies locale, not POS.
          // Use NO_POS as a default value.
          // pos = "品詞なし" + ":" + locale
          entry->pos = absl::StrCat("品詞なし:", std::move(values[2]));
        } else {
          entry->pos = std::move(values[2]);
        }
        if (values.size() >= 4) {
          entry->comment = std::move(values[3]);
        }
        return true;
        break;
      case KOTOERI:
        Util::SplitCSV(line, &values);
        if (values.size() < 3) {
          continue;  // Ignore this line.
        }
        entry->key = std::move(values[0]);
        entry->value = std::move(values[1]);
        entry->pos = std::move(values[2]);
        return true;
        break;
      default:
        LOG(ERROR) << "Unknown format: " << static_cast<int>(ime_type_);
        return false;
    }
  }

  return false;
}

IMEType GuessIMEType(absl::string_view line) {
  if (line.empty()) {
    return NUM_IMES;
  }

  std::string lower(line);
  Util::LowerString(&lower);

  if (lower.starts_with("!microsoft ime")) {
    return MSIME;
  }

  // Old ATOK format (!!DICUT10) is not supported for now
  // http://b/2455897
  if (lower.starts_with("!!dicut") && lower.size() > 7) {
    const absl::string_view version(lower.data() + 7, lower.size() - 7);
    if (NumberUtil::SimpleAtoi(version) >= 11) {
      return ATOK;
    } else {
      return NUM_IMES;
    }
  }

  if (lower.starts_with("!!atok_tango_text_header")) {
    return ATOK;
  }

  if (line.front() == '"' && line.back() == '"' &&
      !absl::StrContains(line, '\t')) {
    return KOTOERI;
  }

  if (lower.starts_with("# gboard dictionary version:1")) {
    return GBOARD_V1;
  }

  if (line.front() == '#' || absl::StrContains(line, '\t')) {
    return MOZC;
  }

  return NUM_IMES;
}

IMEType DetermineFinalIMEType(IMEType user_ime_type, IMEType guessed_ime_type) {
  if (IsKoreanTextFormat(user_ime_type)) {
    return user_ime_type;
  }
  IMEType result_ime_type = NUM_IMES;

  if (user_ime_type == IME_AUTO_DETECT) {
    // Trust guessed type.
    result_ime_type = guessed_ime_type;
  } else if (user_ime_type == MOZC) {
    // MOZC is compatible with MS-IME and ATOK.
    // Even if the auto detection failed, try to use Mozc format.
    if (guessed_ime_type != KOTOERI) {
      result_ime_type = user_ime_type;
    }
  } else {
    // ATOK, MS-IME and Kotoeri can be detected with 100% accuracy.
    if (guessed_ime_type == user_ime_type) {
      result_ime_type = user_ime_type;
    }
  }

  return result_ime_type;
}

EncodingType GuessEncodingType(absl::string_view str) {
  // Unicode BOM.
  if (str.size() >= 2 && ((static_cast<uint8_t>(str[0]) == 0xFF &&
                           static_cast<uint8_t>(str[1]) == 0xFE) ||
                          (static_cast<uint8_t>(str[0]) == 0xFE &&
                           static_cast<uint8_t>(str[1]) == 0xFF))) {
    return UTF16;
  }

  // UTF-8 BOM.
  if (str.size() >= 3 && static_cast<uint8_t>(str[0]) == 0xEF &&
      static_cast<uint8_t>(str[1]) == 0xBB &&
      static_cast<uint8_t>(str[2]) == 0xBF) {
    return UTF8;
  }

  // Count valid UTF8 characters.
  // TODO(taku): Improve the accuracy by making a DFA.
  size_t valid_utf8 = 0;
  size_t valid_script = 0;
  bool has_hangul = false;
  for (const UnicodeChar ch : Utf8AsUnicodeChar(str)) {
    if (!ch.ok()) {
      break;
    }
    valid_utf8 += ch.utf8().size();

    // "\n\r\t " or Japanese code point
    const char32_t codepoint = ch.char32();
    has_hangul |= (codepoint >= 0xac00 && codepoint <= 0xd7a3) ||
                  (codepoint >= 0x1100 && codepoint <= 0x11ff);
    if (codepoint == 0x000A || codepoint == 0x000D || codepoint == 0x0020 ||
        codepoint == 0x0009 ||
        Util::GetScriptType(codepoint) != Util::UNKNOWN_SCRIPT) {
      valid_script += ch.utf8().size();
    }
  }

  // TODO(taku): No theoretical justification for these parameters.
  if (1.0 * valid_utf8 / str.size() >= 0.9 &&
      (has_hangul || 1.0 * valid_script / str.size() >= 0.5)) {
    return UTF8;
  }

  return SHIFT_JIS;
}

absl::StatusOr<DecodedDictionaryText> ReadDictionaryTextFile(
    absl::string_view filename, IMEType ime_type, EncodingType encoding,
    LegacyEncodingDefault legacy_default) {
  InputFileStream input(filename, std::ios::binary | std::ios::ate);
  if (!input) {
    return absl::UnavailableError("Could not open the dictionary file.");
  }
  const std::streamoff size = input.tellg();
  if (size < 0 || size > static_cast<std::streamoff>(kMaxDictionaryTextBytes)) {
    return absl::ResourceExhaustedError("Dictionary import exceeds 8 MiB.");
  }
  std::string bytes(static_cast<size_t>(size), '\0');
  input.seekg(0);
  if (!input.read(bytes.data(), bytes.size()) || input.peek() != EOF ||
      input.bad()) {
    return absl::DataLossError("Could not read the complete dictionary file.");
  }

  std::string_view data(bytes);
  EncodingType bom = NUM_ENCODINGS;
  if (data.starts_with("\xef\xbb\xbf")) {
    bom = UTF8;
    data.remove_prefix(3);
  } else if (data.starts_with("\xff\xfe")) {
    bom = UTF16;
    data.remove_prefix(2);
  } else if (data.starts_with("\xfe\xff")) {
    bom = UTF16_BE;
    data.remove_prefix(2);
  }
  if (bom != NUM_ENCODINGS) {
    if (encoding != ENCODING_AUTO_DETECT && encoding != bom &&
        !(encoding == UTF16 && bom == UTF16_BE)) {
      return absl::InvalidArgumentError("Encoding does not match the BOM.");
    }
    encoding = bom;
  } else if (encoding == ENCODING_AUTO_DETECT) {
    if (strings::IsValidUtf8(data)) {
      encoding = UTF8;
    } else {
#ifdef _WIN32
      const bool korean = IsKoreanTextFormat(ime_type) ||
                          ((ime_type == IME_AUTO_DETECT || ime_type == MOZC) &&
                           legacy_default == LegacyEncodingDefault::kKorean);
      encoding = korean ? CP949 : SHIFT_JIS;
#else
      encoding = SHIFT_JIS;
#endif
    }
  }

  absl::StatusOr<std::string> text;
  switch (encoding) {
    case UTF8:
      if (!strings::IsValidUtf8(data)) {
        return absl::InvalidArgumentError("Invalid UTF-8 byte sequence.");
      }
      text = std::string(data);
      break;
    case UTF16:
    case UTF16_BE:
      text = DecodeUtf16(data, encoding == UTF16_BE);
      break;
    case CP949:
      text = DecodeCp949(data);
      break;
    case SHIFT_JIS:
      text = EncodingUtil::SjisToUtf8(data);
      if (!data.empty() && text->empty()) {
        return absl::InvalidArgumentError(
            "Invalid Shift JIS byte sequence. Select CP949 for Korean text.");
      }
      break;
    default:
      return absl::InvalidArgumentError("Unknown dictionary encoding.");
  }
  if (!text.ok()) {
    return text.status();
  }
  if (text->find('\0') != std::string::npos) {
    return absl::InvalidArgumentError(
        "Unexpected NUL. Select UTF-16LE or UTF-16BE for text without a BOM.");
  }
  size_t line = 1;
  std::string_view remaining(*text);
  while (!remaining.empty()) {
    const size_t eol = remaining.find_first_of("\r\n");
    if (std::min(eol, remaining.size()) > kMaxDictionaryLineBytes) {
      return absl::ResourceExhaustedError(
          absl::StrCat("Line ", line, " exceeds 32 KiB."));
    }
    if (eol == remaining.npos) {
      break;
    }
    remaining.remove_prefix(
        eol + (remaining.substr(eol).starts_with("\r\n") ? 2 : 1));
    ++line;
  }
  return DecodedDictionaryText{std::move(*text), encoding};
}

}  // namespace user_dictionary
}  // namespace mozc
