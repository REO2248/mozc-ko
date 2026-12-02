// SPDX-License-Identifier: BSD-3-Clause
#include "ko_rewriter/unit.h"

#include <algorithm>
#include <array>
#include <optional>
#include <string>
#include <string_view>

#include "ko_rewriter/decimal.h"

namespace mozc::ko_rewriter {
namespace {

struct Unit {
  std::string_view symbol;
  std::string_view korean_name;
  std::array<std::string_view, 3> aliases = {};
  std::string_view korean_prefix = {};
};

constexpr Unit kUnits[] = {
    {"nm", "나노미터"},
    {"μm", "마이크로미터", {"µm", "um"}},
    {"mm", "밀리미터"},
    {"cm", "센티미터"},
    {"m", "미터"},
    {"km", "킬로미터"},
    {"m²", "제곱미터", {"m2", "m^2", "㎡"}},
    {"km²", "제곱킬로미터", {"km2", "km^2", "㎢"}},
    {"m³", "세제곱미터", {"m3", "m^3", "㎥"}},
    {"mL", "밀리리터", {"ml", "㎖"}},
    {"L", "리터", {"l", "ℓ"}},
    {"mg", "밀리그램"},
    {"g", "그램"},
    {"kg", "킬로그램"},
    {"t", "톤"},
    {"s", "초", {"sec"}},
    {"min", "분"},
    {"h", "시간", {"hr"}},
    {"m/s", "미터", {"초속미터"}, "초속 "},
    {"km/h", "킬로미터", {"kph", "시속킬로미터"}, "시속 "},
    {"K", "켈빈"},
    {"°C", "도", {"℃", "섭씨", "섭씨도"}, "섭씨 "},
    {"°F", "도", {"℉", "화씨", "화씨도"}, "화씨 "},
    {"Hz", "헤르츠"},
    {"kHz", "킬로헤르츠"},
    {"MHz", "메가헤르츠"},
    {"GHz", "기가헤르츠"},
    {"Pa", "파스칼"},
    {"hPa", "헥토파스칼"},
    {"kPa", "킬로파스칼"},
    {"J", "줄"},
    {"kJ", "킬로줄"},
    {"W", "와트"},
    {"kW", "킬로와트"},
    {"kWh", "킬로와트시"},
    {"V", "볼트"},
    {"A", "암페어"},
    {"Ω", "옴", {"Ω"}},
    {"%", "퍼센트"},
    {"°", "도"},
    {"in", "인치"},
    {"ft", "피트"},
    {"평", "평"},
    {"돈", "돈"},
};

}  // namespace

std::optional<UnitFormats> FormatMeasurement(std::string_view input) {
  if (input.size() > 128) {
    return std::nullopt;
  }
  std::string_view suffix = input;
  const internal::Decimal number = internal::ConsumeDecimal(suffix);
  if (number.integer.empty()) {
    return std::nullopt;
  }
  const std::string digits(input.substr(0, input.size() - suffix.size()));
  const size_t first = suffix.find_first_not_of(' ');
  if (first == std::string_view::npos) {
    return std::nullopt;
  }
  suffix = suffix.substr(first, suffix.find_last_not_of(' ') - first + 1);
  for (const Unit& unit : kUnits) {
    if (suffix == unit.symbol ||
        (unit.korean_prefix.empty() && suffix == unit.korean_name) ||
        std::ranges::find(unit.aliases, suffix) != unit.aliases.end()) {
      std::string with_symbol = digits;
      // Plane-angle degrees attach directly to the number.
      if (unit.symbol != "°") {
        with_symbol += ' ';
      }
      with_symbol += unit.symbol;
      return UnitFormats{with_symbol, std::string(unit.korean_prefix) + digits +
                                          std::string(unit.korean_name)};
    }
  }
  return std::nullopt;
}

}  // namespace mozc::ko_rewriter
