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

// Unicode-level helpers for Hangul: jamo roles, modern syllable arithmetic,
// compatibility-jamo mapping, the jamo notation used by layout files, and a
// small UTF-8 codec. Nothing here depends on layouts or composition state.

#ifndef MOZC_HANGUL_JAMO_H_
#define MOZC_HANGUL_JAMO_H_

#include <optional>
#include <string>
#include <string_view>

#include "absl/status/statusor.h"

namespace mozc::hangul {

// Role of a conjoining jamo (Unicode Hangul_Syllable_Type L / V / T).
enum class Role { kNone = -1, kL = 0, kV = 1, kT = 2 };

inline constexpr char32_t kSBase = 0xAC00;
inline constexpr char32_t kLBase = 0x1100;
inline constexpr char32_t kVBase = 0x1161;
inline constexpr char32_t kTBase = 0x11A7;  // Not a "no final" character.
inline constexpr int kLCount = 19;
inline constexpr int kVCount = 21;
inline constexpr int kTCount = 28;
inline constexpr int kNCount = kVCount * kTCount;
inline constexpr int kSCount = kLCount * kNCount;
inline constexpr char32_t kLFiller = 0x115F;
inline constexpr char32_t kVFiller = 0x1160;

// Role of an assigned conjoining jamo (modern or old, incl. Extended-A/B),
// kNone for anything else. Fillers are not jamo for this purpose.
Role RoleOf(char32_t c);

bool IsModernL(char32_t c);
bool IsModernV(char32_t c);
bool IsModernT(char32_t c);

// Precomposes a modern L V [T] syllable. `t` is 0 for "no final".
// Returns nullopt if any part is not a modern jamo of the right role.
std::optional<char32_t> ComposeSyllable(char32_t l, char32_t v, char32_t t);

struct Decomposed {
  char32_t l, v, t;  // t == 0 if no final.
};
// Inverse of ComposeSyllable; nullopt if `s` is not in U+AC00..U+D7A3.
std::optional<Decomposed> DecomposeSyllable(char32_t s);

// Modern conjoining jamo <-> Hangul Compatibility Jamo (U+3131..U+3163).
// Returns 0 when there is no mapping.
char32_t ToCompat(char32_t jamo);
char32_t CompatToRole(char32_t compat, Role role);

// A jamo as written in layout data, before the engine decides anything.
//   "Lㄱ" "Vㅘ" "Tㄳ"  role-fixed jamo (compat char, conjoining char or
//                      U+XXXX after the role letter)
//   "Cㄱ"              consonant whose role (L or T) the engine picks from the
//                      syllable state, as on 두벌식. Either form may be absent
//                      (ㄸ has no modern T, ㄳ no modern L) but not both.
struct JamoSpec {
  bool either = false;      // true for "C".
  Role role = Role::kNone;  // valid when !either.
  char32_t jamo = 0;        // valid when !either.
  char32_t initial = 0;     // valid when either; 0 if none.
  char32_t final = 0;       // valid when either; 0 if none.
};
absl::StatusOr<JamoSpec> ParseJamoSpec(std::string_view text);

// Parses the part after a role letter ("ㄱ", "ᄀ", "U+1100") as a jamo of
// `role`.
absl::StatusOr<char32_t> ParseJamoOfRole(std::string_view text, Role role);

char RoleLetter(Role role);

// UTF-8. DecodeUtf8 rejects ill-formed input (surrogates, overlong, > 10FFFF).
void AppendUtf8(char32_t c, std::string* out);
std::string ToUtf8(std::u32string_view s);
std::optional<std::u32string> DecodeUtf8(std::string_view s);

}  // namespace mozc::hangul

#endif  // MOZC_HANGUL_JAMO_H_
