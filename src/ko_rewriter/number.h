// SPDX-License-Identifier: BSD-3-Clause
#ifndef MOZC_KO_REWRITER_NUMBER_H_
#define MOZC_KO_REWRITER_NUMBER_H_

#include <optional>
#include <string>
#include <string_view>

namespace mozc::ko_rewriter {

// ASCII decimal tokens, up to 128 bytes. Reading as a quantity supports up to
// 20 significant integer digits (경). nullopt means no candidate.
std::optional<std::string> ReadSinoNumber(std::string_view number);
std::optional<std::string> GroupDigits(std::string_view number);

// Unsigned digits read individually, including any leading zeros.
std::optional<std::string> ReadDigits(std::string_view digits);

enum class NativeForm { kStandalone, kBeforeCounter };

// Native Korean readings are available for integers from 1 through 99.
std::optional<std::string> ReadNativeNumber(
    std::string_view digits, NativeForm form = NativeForm::kStandalone);

enum class Counter {
  kItem,          // 개
  kPerson,        // 명
  kAnimal,        // 마리
  kBook,          // 권
  kGlass,         // 잔
  kAge,           // 살
  kOccurrence,    // 번 (count)
  kNumber,        // 번 (label)
  kOrdinal,       // 번째
  kClockHour,     // 시
  kDurationHour,  // 시간
  kMinute,        // 분
  kSecond,        // 초
  kYear,          // 년
  kMonth,         // 월
  kDay,           // 일
};

// Unsigned integer counts. Native counters fall back to Sino-Korean outside
// the native range. Clock hours and months have their own range and readings.
std::optional<std::string> ReadCounter(std::string_view digits,
                                       Counter counter);

struct WonFormats {
  std::string with_suffix;
  std::string with_symbol;
  std::string reading;
  std::string financial_reading;
};

// Formats an ASCII signed integer amount, without a currency prefix/suffix.
std::optional<WonFormats> FormatWon(std::string_view amount);

}  // namespace mozc::ko_rewriter

#endif  // MOZC_KO_REWRITER_NUMBER_H_
