// SPDX-License-Identifier: BSD-3-Clause
#include "ko_rewriter/number.h"

#include <algorithm>
#include <array>
#include <optional>
#include <string>
#include <string_view>

#include "ko_rewriter/decimal.h"

namespace mozc::ko_rewriter {
namespace {

using internal::Decimal;
using internal::IsDigit;

constexpr size_t kMaxInputBytes = 128;
constexpr std::array<std::string_view, 10> kSino = {
    "영", "일", "이", "삼", "사", "오", "육", "칠", "팔", "구"};
constexpr std::array<std::string_view, 4> kPlaces = {"", "십", "백", "천"};
constexpr std::array<std::string_view, 5> kGroups = {"", "만", "억", "조",
                                                     "경"};
constexpr std::array<std::string_view, 10> kNative = {
    "", "하나", "둘", "셋", "넷", "다섯", "여섯", "일곱", "여덟", "아홉"};
constexpr std::array<std::string_view, 10> kNativeTens = {
    "", "열", "스물", "서른", "마흔", "쉰", "예순", "일흔", "여든", "아흔"};
constexpr std::array<std::string_view, 5> kBeforeCounter = {"", "한", "두",
                                                            "세", "네"};

Decimal ParseNumber(std::string_view input) {
  if (input.size() > kMaxInputBytes) {
    return {};
  }
  const Decimal number = internal::ConsumeDecimal(input);
  return input.empty() ? number : Decimal{};
}

std::string_view SignificantDigits(std::string_view digits) {
  const size_t start = digits.find_first_not_of('0');
  return start == std::string_view::npos ? digits.substr(0, 1)
                                         : digits.substr(start);
}

std::optional<std::string_view> UnsignedInteger(std::string_view input) {
  const Decimal number = ParseNumber(input);
  if (number.integer.empty() || number.sign || !number.fraction.empty()) {
    return std::nullopt;
  }
  return SignificantDigits(number.integer);
}

int SmallInteger(std::string_view digits) {
  int value = 0;
  for (const char digit : digits) {
    value = value * 10 + digit - '0';
  }
  return value;
}

void AppendDigits(std::string_view digits, std::string& out) {
  for (const char digit : digits) {
    out += kSino[digit - '0'];
  }
}

std::string ReadInteger(std::string_view digits, bool financial) {
  if (digits == "0") {
    return std::string(kSino[0]);
  }
  std::string out;
  while (!digits.empty()) {
    const size_t group = (digits.size() - 1) / 4;
    const std::string_view block = digits.substr(0, digits.size() - group * 4);
    digits.remove_prefix(block.size());
    const int value = SmallInteger(block);
    if (value == 0) {
      continue;
    }
    if (!out.empty() && !financial) {
      out += ' ';
    }
    for (size_t i = 0; i < block.size(); ++i) {
      const int digit = block[i] - '0';
      const size_t place = block.size() - i - 1;
      if (digit == 0) {
        continue;
      }
      // Plain 만 is preferred before the first nonzero block's suffix.
      // Following a higher group, write 일만 so that the grouping is explicit.
      const bool plain_man = group == 1 && value == 1 && out.empty();
      if (financial || digit != 1 || (place == 0 && !plain_man)) {
        out += kSino[digit];
      }
      out += kPlaces[place];
    }
    out += kGroups[group];
  }
  return out;
}

std::string SignReading(char sign) {
  if (sign == '-') {
    return "마이너스 ";
  }
  if (sign == '+') {
    return "플러스 ";
  }
  return {};
}

std::string GroupDecimal(const Decimal& number) {
  std::string out;
  if (number.sign) {
    out += number.sign;
  }
  for (size_t i = 0; i < number.integer.size(); ++i) {
    if (i != 0 && (number.integer.size() - i) % 3 == 0) {
      out += ',';
    }
    out += number.integer[i];
  }
  if (!number.fraction.empty()) {
    out += '.';
    out += number.fraction;
  }
  return out;
}

std::string ReadNative(int value, NativeForm form) {
  const bool before_counter = form == NativeForm::kBeforeCounter;
  if (value == 20 && before_counter) {
    return "스무";
  }
  const int ones = value % 10;
  std::string out(kNativeTens[value / 10]);
  out += before_counter && ones < kBeforeCounter.size() ? kBeforeCounter[ones]
                                                        : kNative[ones];
  return out;
}

enum class CounterStyle { kSino, kNative, kClockHour, kMonth };

struct CounterRule {
  std::string_view name;
  CounterStyle style;
};

constexpr std::array<CounterRule, 16> kCounters = {{
    {"개", CounterStyle::kNative},
    {"명", CounterStyle::kNative},
    {"마리", CounterStyle::kNative},
    {"권", CounterStyle::kNative},
    {"잔", CounterStyle::kNative},
    {"살", CounterStyle::kNative},
    {"번", CounterStyle::kNative},
    {"번", CounterStyle::kSino},
    {"번째", CounterStyle::kNative},
    {"시", CounterStyle::kClockHour},
    {"시간", CounterStyle::kNative},
    {"분", CounterStyle::kSino},
    {"초", CounterStyle::kSino},
    {"년", CounterStyle::kSino},
    {"월", CounterStyle::kMonth},
    {"일", CounterStyle::kSino},
}};

}  // namespace

std::optional<std::string> ReadSinoNumber(std::string_view input) {
  const Decimal number = ParseNumber(input);
  const std::string_view digits = SignificantDigits(number.integer);
  if (digits.empty() || digits.size() > kGroups.size() * 4) {
    return std::nullopt;
  }
  std::string out = SignReading(number.sign) + ReadInteger(digits, false);
  if (!number.fraction.empty()) {
    out += "점";
    AppendDigits(number.fraction, out);
  }
  return out;
}

std::optional<std::string> GroupDigits(std::string_view input) {
  const Decimal number = ParseNumber(input);
  if (number.integer.empty()) {
    return std::nullopt;
  }
  return GroupDecimal(number);
}

std::optional<std::string> ReadDigits(std::string_view digits) {
  if (digits.empty() || digits.size() > kMaxInputBytes ||
      !std::ranges::all_of(digits, IsDigit)) {
    return std::nullopt;
  }
  std::string out;
  AppendDigits(digits, out);
  return out;
}

std::optional<std::string> ReadNativeNumber(std::string_view input,
                                            NativeForm form) {
  const auto digits = UnsignedInteger(input);
  if (!digits || digits->size() > 2 || *digits == "0") {
    return std::nullopt;
  }
  return ReadNative(SmallInteger(*digits), form);
}

std::optional<std::string> ReadCounter(std::string_view input,
                                       Counter counter) {
  const auto digits = UnsignedInteger(input);
  const size_t index = static_cast<size_t>(counter);
  if (!digits || digits->size() > kGroups.size() * 4 ||
      index >= kCounters.size()) {
    return std::nullopt;
  }
  const CounterRule rule = kCounters[index];
  const int value = digits->size() <= 2 ? SmallInteger(*digits) : 100;
  if (counter == Counter::kOrdinal && value == 1) {
    return "첫 번째";
  }
  std::string out;
  switch (rule.style) {
    case CounterStyle::kNative:
      out = value >= 1 && value <= 99
                ? ReadNative(value, NativeForm::kBeforeCounter)
                : ReadInteger(*digits, false);
      break;
    case CounterStyle::kSino:
      out = ReadInteger(*digits, false);
      break;
    case CounterStyle::kClockHour:
      if (value > 23) {
        return std::nullopt;
      }
      out = value >= 1 && value <= 12
                ? ReadNative(value, NativeForm::kBeforeCounter)
                : ReadInteger(*digits, false);
      break;
    case CounterStyle::kMonth:
      if (value < 1 || value > 12) {
        return std::nullopt;
      }
      if (value == 6) {
        return "유월";
      }
      if (value == 10) {
        return "시월";
      }
      return ReadInteger(*digits, false) + "월";
  }
  out += ' ';
  out += rule.name;
  return out;
}

std::optional<WonFormats> FormatWon(std::string_view input) {
  Decimal amount = ParseNumber(input);
  amount.integer = SignificantDigits(amount.integer);
  if (amount.integer.empty() || !amount.fraction.empty() ||
      amount.integer.size() > kGroups.size() * 4) {
    return std::nullopt;
  }
  const std::string grouped = GroupDecimal(amount);
  std::string with_symbol = grouped;
  with_symbol.insert(amount.sign ? 1 : 0, "₩");
  const std::string sign = SignReading(amount.sign);
  return WonFormats{grouped + "원", with_symbol,
                    sign + ReadInteger(amount.integer, false) + " 원",
                    sign + ReadInteger(amount.integer, true) + "원"};
}

}  // namespace mozc::ko_rewriter
