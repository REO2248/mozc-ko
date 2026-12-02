// Copyright 2026, mozc-ko contributors.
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
//     * Neither the name of the copyright holders nor the names of its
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

#include "hangul/keycode.h"

#include <optional>

#include "testing/gunit.h"

namespace mozc::hangul {
namespace {

TEST(KeycodeTest, ParseAndName) {
  const std::optional<KeyStroke> k = ParseKeyName("Shift+KeyQ");
  ASSERT_TRUE(k.has_value());
  EXPECT_EQ(k->code, "KeyQ");
  EXPECT_EQ(k->modifiers, kShift);
  EXPECT_EQ(KeyName(*k), "Shift+KeyQ");
  EXPECT_EQ(KeyName(*ParseKeyName("Shift+AltGr+Digit1")), "AltGr+Shift+Digit1");
  EXPECT_FALSE(ParseKeyName("q").has_value());
  EXPECT_FALSE(ParseKeyName("Ctrl+KeyQ").has_value());
  EXPECT_FALSE(ParseKeyName("Shift+").has_value());
  EXPECT_EQ(CodeIndex("NoSuchKey"), -1);
}

TEST(KeycodeTest, UsLegendRoundTrip) {
  for (char32_t c = 0x20; c < 0x7F; ++c) {
    const std::optional<KeyStroke> k = FromUsChar(c);
    ASSERT_TRUE(k.has_value()) << static_cast<int>(c);
    EXPECT_EQ(UsChar(*k), c);
  }
  EXPECT_EQ(UsChar({"IntlRo", 0}), std::nullopt);
  EXPECT_EQ(UsChar({"KeyQ", kAltGr}), std::nullopt);
}

TEST(KeycodeTest, WindowsScanCodes) {
  EXPECT_EQ(CodeFromWindowsScanCode(0x10, false), "KeyQ");
  EXPECT_EQ(CodeFromWindowsScanCode(0x02, false), "Digit1");
  EXPECT_EQ(CodeFromWindowsScanCode(0x27, false), "Semicolon");
  EXPECT_EQ(CodeFromWindowsScanCode(0x39, false), "Space");
  // JIS 106/109 extra keys.
  EXPECT_EQ(CodeFromWindowsScanCode(0x73, false), "IntlRo");    // ろ \ _
  EXPECT_EQ(CodeFromWindowsScanCode(0x7D, false), "IntlYen");   // ¥ |
  EXPECT_EQ(CodeFromWindowsScanCode(0x79, false), "Convert");
  EXPECT_EQ(CodeFromWindowsScanCode(0x7B, false), "NonConvert");
  EXPECT_EQ(CodeFromWindowsScanCode(0x70, false), "KanaMode");
  // ISO 102nd key and Korean 한/영, 한자.
  EXPECT_EQ(CodeFromWindowsScanCode(0x56, false), "IntlBackslash");
  EXPECT_EQ(CodeFromWindowsScanCode(0x72, false), "Lang1");
  EXPECT_EQ(CodeFromWindowsScanCode(0x71, false), "Lang2");
  EXPECT_EQ(CodeFromWindowsScanCode(0xF2, true), "Lang1");
  EXPECT_EQ(CodeFromWindowsScanCode(0x1C, false), "");  // Enter
}

TEST(KeycodeTest, NumpadScanCodes) {
  EXPECT_EQ(CodeFromWindowsScanCode(0x4F, false), "Numpad1");
  EXPECT_EQ(CodeFromWindowsScanCode(0x47, false), "Numpad7");
  EXPECT_EQ(CodeFromWindowsScanCode(0x47, true), "");  // Home
  EXPECT_EQ(CodeFromWindowsScanCode(0x53, false), "NumpadDecimal");
  EXPECT_EQ(CodeFromWindowsScanCode(0x53, true), "");  // Delete
  EXPECT_EQ(CodeFromWindowsScanCode(0x35, false), "Slash");
  EXPECT_EQ(CodeFromWindowsScanCode(0x35, true), "NumpadDivide");
  EXPECT_EQ(CodeFromWindowsScanCode(0x1C, true), "NumpadEnter");
  EXPECT_EQ(FromUsChar(U'1')->code, "Digit1");
}

}  // namespace
}  // namespace mozc::hangul
