// SPDX-License-Identifier: BSD-3-Clause
#include "ko_rewriter/unit.h"

#include <string>
#include <string_view>

#include "gtest/gtest.h"

namespace mozc::ko_rewriter {
namespace {

TEST(UnitTest, SymbolAndKoreanStyles) {
  const auto length = FormatMeasurement("12km");
  ASSERT_TRUE(length);
  EXPECT_EQ(length->with_symbol, "12 km");
  EXPECT_EQ(length->with_korean_name, "12킬로미터");

  const auto temperature = FormatMeasurement("-20.00℃");
  ASSERT_TRUE(temperature);
  EXPECT_EQ(temperature->with_symbol, "-20.00 °C");
  EXPECT_EQ(temperature->with_korean_name, "섭씨 -20.00도");

  const auto speed = FormatMeasurement("80km/h");
  ASSERT_TRUE(speed);
  EXPECT_EQ(speed->with_symbol, "80 km/h");
  EXPECT_EQ(speed->with_korean_name, "시속 80킬로미터");

  const auto degrees = FormatMeasurement("+0045.50도");
  ASSERT_TRUE(degrees);
  EXPECT_EQ(degrees->with_symbol, "+0045.50°");
  EXPECT_EQ(degrees->with_korean_name, "+0045.50도");
}

TEST(UnitTest, AllSymbolsAreIdempotent) {
  for (const std::string_view symbol :
       {"nm",  "μm",   "mm",  "cm", "m",  "km", "m²",  "km²", "m³",
        "mL",  "L",    "mg",  "g",  "kg", "t",  "s",   "min", "h",
        "m/s", "km/h", "K",   "°C", "°F", "Hz", "kHz", "MHz", "GHz",
        "Pa",  "hPa",  "kPa", "J",  "kJ", "W",  "kW",  "kWh", "V",
        "A",   "Ω",    "%",   "°",  "in", "ft", "평",  "돈"}) {
    const auto result = FormatMeasurement("12" + std::string(symbol));
    ASSERT_TRUE(result) << symbol;
    EXPECT_EQ(result->with_symbol,
              (symbol == "°" ? "12" : "12 ") + std::string(symbol))
        << symbol;
    const auto normalized = FormatMeasurement(result->with_symbol);
    ASSERT_TRUE(normalized) << symbol;
    EXPECT_EQ(normalized->with_symbol, result->with_symbol) << symbol;
    EXPECT_EQ(normalized->with_korean_name, result->with_korean_name) << symbol;
  }
}

TEST(UnitTest, AllAbbreviationAliasesAndKoreanExamples) {
  struct Case {
    std::string_view aliases;
    std::string_view symbol;
  };
  for (const auto& [aliases, symbol] : {
           Case{"µm|um", "μm"},
           Case{"m2|m^2|㎡", "m²"},
           Case{"km2|km^2|㎢", "km²"},
           Case{"m3|m^3|㎥", "m³"},
           Case{"ml|㎖", "mL"},
           Case{"l|ℓ", "L"},
           Case{"sec|초", "s"},
           Case{"hr|시간", "h"},
           Case{"초속미터", "m/s"},
           Case{"kph|시속킬로미터", "km/h"},
           Case{"℃|섭씨|섭씨도", "°C"},
           Case{"℉|화씨|화씨도", "°F"},
           Case{"Ω|옴", "Ω"},
           Case{"킬로미터", "km"},
           Case{"인치", "in"},
           Case{"퍼센트", "%"},
       }) {
    size_t start = 0;
    for (;;) {
      const size_t end = aliases.find('|', start);
      const auto alias = aliases.substr(start, end - start);
      const auto result = FormatMeasurement("10  " + std::string(alias) + " ");
      ASSERT_TRUE(result) << alias;
      EXPECT_EQ(result->with_symbol, "10 " + std::string(symbol)) << alias;
      if (end == aliases.npos) {
        break;
      }
      start = end + 1;
    }
  }
}

TEST(UnitTest, RejectsInvalidOrAmbiguousMeasurements) {
  for (const auto invalid :
       {"",       "12",    "12 ",   "12,345m", "12.km",  ".1km",    "12.3.4km",
        "12e3m",  "12 Km", "12 KM", "12° C",   "12km!",  "12km 3m", "12\tkm",
        "１２km", " 12km", "12원",  "12무게",  "++12km", "+km"}) {
    EXPECT_FALSE(FormatMeasurement(invalid)) << invalid;
  }
  EXPECT_TRUE(FormatMeasurement(std::string(127, '1') + "m"));
  EXPECT_FALSE(FormatMeasurement(std::string(128, '1') + "m"));
}

}  // namespace
}  // namespace mozc::ko_rewriter
