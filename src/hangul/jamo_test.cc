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

#include "hangul/jamo.h"

#include <optional>
#include <string>

#include "testing/gunit.h"

namespace mozc::hangul {
namespace {

TEST(JamoTest, AllModernSyllablesRoundTrip) {
  int count = 0;
  for (char32_t s = kSBase; s < kSBase + kSCount; ++s, ++count) {
    const std::optional<Decomposed> d = DecomposeSyllable(s);
    ASSERT_TRUE(d.has_value()) << std::hex << static_cast<uint32_t>(s);
    EXPECT_TRUE(IsModernL(d->l));
    EXPECT_TRUE(IsModernV(d->v));
    EXPECT_TRUE(d->t == 0 || IsModernT(d->t));
    EXPECT_EQ(ComposeSyllable(d->l, d->v, d->t), s) << std::hex << static_cast<uint32_t>(s);
  }
  EXPECT_EQ(count, 11172);
  EXPECT_EQ(kSBase + kSCount - 1, 0xD7A3);
}

TEST(JamoTest, ComposeExamples) {
  EXPECT_EQ(ComposeSyllable(0x1100, 0x1161, 0), U'가');
  EXPECT_EQ(ComposeSyllable(0x1100, 0x1161, 0x11A8), U'각');
  EXPECT_EQ(ComposeSyllable(0x1112, 0x1175, 0x11C2), U'힣');
  EXPECT_EQ(ComposeSyllable(0x1100, 0x1161, 0x11A7), std::nullopt);  // O-YAE
  EXPECT_EQ(ComposeSyllable(0x1140, 0x1161, 0), std::nullopt);       // old L
  EXPECT_EQ(ComposeSyllable(0x1100, 0x1161, 0x11C3), std::nullopt);  // old T
  EXPECT_EQ(DecomposeSyllable(0xD7A4), std::nullopt);
  EXPECT_EQ(DecomposeSyllable(U'ㄱ'), std::nullopt);
}

TEST(JamoTest, Roles) {
  EXPECT_EQ(RoleOf(0x1100), Role::kL);
  EXPECT_EQ(RoleOf(0x115E), Role::kL);
  EXPECT_EQ(RoleOf(kLFiller), Role::kL);
  EXPECT_EQ(RoleOf(kVFiller), Role::kV);
  EXPECT_EQ(RoleOf(0xA97C), Role::kL);
  EXPECT_EQ(RoleOf(0xA97D), Role::kNone);
  EXPECT_EQ(RoleOf(0x11A7), Role::kV);
  EXPECT_EQ(RoleOf(0xD7C6), Role::kV);
  EXPECT_EQ(RoleOf(0xD7C7), Role::kNone);
  EXPECT_EQ(RoleOf(0x11A8), Role::kT);
  EXPECT_EQ(RoleOf(0xD7FB), Role::kT);
  EXPECT_EQ(RoleOf(0xD7FC), Role::kNone);
  EXPECT_EQ(RoleOf(U'ㄱ'), Role::kNone);
}

TEST(JamoTest, CompatMappingCoversAllModernJamo) {
  for (char32_t c = kLBase; c < kLBase + kLCount; ++c) {
    EXPECT_EQ(CompatToRole(ToCompat(c), Role::kL), c);
  }
  for (char32_t c = kVBase; c < kVBase + kVCount; ++c) {
    EXPECT_EQ(CompatToRole(ToCompat(c), Role::kV), c);
  }
  for (char32_t c = kTBase + 1; c < kTBase + kTCount; ++c) {
    EXPECT_EQ(CompatToRole(ToCompat(c), Role::kT), c);
  }
  EXPECT_EQ(ToCompat(0x1100), U'ㄱ');
  EXPECT_EQ(ToCompat(0x11A8), U'ㄱ');
  EXPECT_EQ(ToCompat(0x11AA), U'ㄳ');
  EXPECT_EQ(ToCompat(0x116A), U'ㅘ');
  EXPECT_EQ(CompatToRole(U'ㄸ', Role::kT), 0);
  EXPECT_EQ(CompatToRole(U'ㄳ', Role::kL), 0);
}

TEST(JamoTest, ParseJamoSpec) {
  absl::StatusOr<JamoSpec> s = ParseJamoSpec("Lㄱ");
  ASSERT_TRUE(s.ok());
  EXPECT_EQ(s->role, Role::kL);
  EXPECT_EQ(s->jamo, 0x1100);

  s = ParseJamoSpec("Tㄳ");
  ASSERT_TRUE(s.ok());
  EXPECT_EQ(s->jamo, 0x11AA);

  s = ParseJamoSpec("VU+119E");
  ASSERT_TRUE(s.ok());
  EXPECT_EQ(s->jamo, 0x119E);

  s = ParseJamoSpec("Lᅀ");  // conjoining char given directly
  ASSERT_TRUE(s.ok());
  EXPECT_EQ(s->jamo, 0x1140);

  s = ParseJamoSpec("Cㄸ");
  ASSERT_TRUE(s.ok());
  EXPECT_TRUE(s->either);
  EXPECT_EQ(s->initial, 0x1104);
  EXPECT_EQ(s->final, 0);

  s = ParseJamoSpec("Cㄳ");
  ASSERT_TRUE(s.ok());
  EXPECT_EQ(s->initial, 0);
  EXPECT_EQ(s->final, 0x11AA);

  EXPECT_FALSE(ParseJamoSpec("").ok());
  EXPECT_FALSE(ParseJamoSpec("Xㄱ").ok());
  EXPECT_FALSE(ParseJamoSpec("Vㄱ").ok());   // not a vowel
  EXPECT_FALSE(ParseJamoSpec("Tㄸ").ok());   // no modern final ㄸ
  EXPECT_FALSE(ParseJamoSpec("LU+119E").ok());  // a V code point
  EXPECT_FALSE(ParseJamoSpec("Lㄱㄱ").ok());
  EXPECT_FALSE(ParseJamoSpec("Ca").ok());
}

TEST(JamoTest, ExplicitSharedConjoiningForms) {
  auto jamo = ParseJamoSpec("CU+111A/U+11B6");
  ASSERT_TRUE(jamo.ok());
  EXPECT_TRUE(jamo->either);
  EXPECT_EQ(jamo->initial, 0x111A);
  EXPECT_EQ(jamo->final, 0x11B6);
  EXPECT_FALSE(ParseJamoSpec("CU+111A/U+1100").ok());
  EXPECT_FALSE(ParseJamoSpec("CU+111A/").ok());
}

TEST(JamoTest, Utf8) {
  const std::u32string all = U"aé가\U0001F600";
  const std::string utf8 = ToUtf8(all);
  EXPECT_EQ(utf8, "a\xC3\xA9\xEA\xB0\x80\xF0\x9F\x98\x80");
  EXPECT_EQ(DecodeUtf8(utf8), all);
  EXPECT_EQ(DecodeUtf8("\xC0\x80"), std::nullopt);      // overlong
  EXPECT_EQ(DecodeUtf8("\xED\xA0\x80"), std::nullopt);  // surrogate
  EXPECT_EQ(DecodeUtf8("\xEA\xB0"), std::nullopt);      // truncated
  EXPECT_EQ(DecodeUtf8("\xF4\x90\x80\x80"), std::nullopt);  // > 10FFFF
  EXPECT_EQ(DecodeUtf8("\x80"), std::nullopt);
}

}  // namespace
}  // namespace mozc::hangul
