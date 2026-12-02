// SPDX-License-Identifier: BSD-3-Clause
#ifndef MOZC_KO_REWRITER_DECIMAL_H_
#define MOZC_KO_REWRITER_DECIMAL_H_

#include <string_view>

namespace mozc::ko_rewriter::internal {

inline constexpr bool IsDigit(char c) { return c >= '0' && c <= '9'; }

struct Decimal {
  char sign = '\0';
  std::string_view integer;
  std::string_view fraction;
};

// Consumes [+-]?[0-9]+(\.[0-9]+)? from the front of input.
// On success, input is advanced to the first byte after the number.
inline Decimal ConsumeDecimal(std::string_view& input) {
  size_t pos = 0;
  Decimal number;
  if (!input.empty() && (input.front() == '-' || input.front() == '+')) {
    number.sign = input[pos++];
  }
  const size_t integer_start = pos;
  while (pos < input.size() && IsDigit(input[pos])) {
    ++pos;
  }
  if (pos == integer_start) {
    return {};
  }
  number.integer = input.substr(integer_start, pos - integer_start);
  if (pos < input.size() && input[pos] == '.') {
    const size_t fraction_start = ++pos;
    while (pos < input.size() && IsDigit(input[pos])) {
      ++pos;
    }
    if (pos == fraction_start) {
      return {};
    }
    number.fraction = input.substr(fraction_start, pos - fraction_start);
  }
  input.remove_prefix(pos);
  return number;
}

}  // namespace mozc::ko_rewriter::internal

#endif  // MOZC_KO_REWRITER_DECIMAL_H_
