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

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "absl/strings/numbers.h"
#include "absl/strings/str_cat.h"

namespace mozc::hangul {
namespace {

// Compatibility jamo in Unicode L / T order. Vowels are contiguous in both
// blocks (U+314F.. and U+1161..), so they need no table.
constexpr std::u32string_view kLCompat = U"ㄱㄲㄴㄷㄸㄹㅁㅂㅃㅅㅆㅇㅈㅉㅊㅋㅌㅍㅎ";
constexpr std::u32string_view kTCompat =
    U"ㄱㄲㄳㄴㄵㄶㄷㄹㄺㄻㄼㄽㄾㄿㅀㅁㅂㅄㅅㅆㅇㅈㅊㅋㅌㅍㅎ";
constexpr char32_t kCompatVBase = 0x314F;

// Archaic shared keys have two role-specific Unicode forms. Keep these
// aliases in the key notation so standalone output remains conjoining jamo.
constexpr struct {
  std::string_view letter;
  char32_t initial;
  char32_t final;
} kOldSharedConsonants[] = {
    {"ㅿ", 0x1140, 0x11EB},
    {"ㆁ", 0x114C, 0x11F0},
    {"ㆆ", 0x1159, 0x11F9},
    {"ㅸ", 0x112B, 0x11E6},
};

bool InRange(char32_t c, char32_t lo, char32_t hi) {
  return c >= lo && c <= hi;
}

}  // namespace

Role RoleOf(char32_t c) {
  if (InRange(c, 0x1100, kLFiller) || InRange(c, 0xA960, 0xA97C)) return Role::kL;
  if (InRange(c, kVFiller, 0x11A7) || InRange(c, 0xD7B0, 0xD7C6)) return Role::kV;
  if (InRange(c, 0x11A8, 0x11FF) || InRange(c, 0xD7CB, 0xD7FB)) return Role::kT;
  return Role::kNone;
}

bool IsModernL(char32_t c) { return InRange(c, kLBase, kLBase + kLCount - 1); }
bool IsModernV(char32_t c) { return InRange(c, kVBase, kVBase + kVCount - 1); }
bool IsModernT(char32_t c) {
  return InRange(c, kTBase + 1, kTBase + kTCount - 1);
}

std::optional<char32_t> ComposeSyllable(char32_t l, char32_t v, char32_t t) {
  if (!IsModernL(l) || !IsModernV(v) || (t != 0 && !IsModernT(t))) {
    return std::nullopt;
  }
  const char32_t ti = t == 0 ? 0 : t - kTBase;
  return kSBase + ((l - kLBase) * kVCount + (v - kVBase)) * kTCount + ti;
}

std::optional<Decomposed> DecomposeSyllable(char32_t s) {
  if (s < kSBase || s >= kSBase + kSCount) return std::nullopt;
  const char32_t i = s - kSBase;
  const char32_t t = i % kTCount;
  return Decomposed{kLBase + i / kNCount, kVBase + (i % kNCount) / kTCount,
                    t == 0 ? 0 : kTBase + t};
}

char32_t ToCompat(char32_t jamo) {
  if (IsModernL(jamo)) return kLCompat[jamo - kLBase];
  if (IsModernV(jamo)) return kCompatVBase + (jamo - kVBase);
  if (IsModernT(jamo)) return kTCompat[jamo - kTBase - 1];
  return 0;
}

char32_t CompatToRole(char32_t compat, Role role) {
  switch (role) {
    case Role::kL: {
      const size_t i = kLCompat.find(compat);
      return i == std::u32string_view::npos ? 0 : kLBase + i;
    }
    case Role::kV:
      return InRange(compat, kCompatVBase, kCompatVBase + kVCount - 1)
                 ? kVBase + (compat - kCompatVBase)
                 : 0;
    case Role::kT: {
      const size_t i = kTCompat.find(compat);
      return i == std::u32string_view::npos ? 0 : kTBase + 1 + i;
    }
    default:
      return 0;
  }
}

char RoleLetter(Role role) {
  switch (role) {
    case Role::kL: return 'L';
    case Role::kV: return 'V';
    case Role::kT: return 'T';
    default: return '?';
  }
}

absl::StatusOr<char32_t> ParseJamoOfRole(std::string_view text, Role role) {
  char32_t c = 0;
  if (text.size() > 2 && (text.substr(0, 2) == "U+")) {
    uint32_t v = 0;
    if (!absl::SimpleHexAtoi(text.substr(2), &v)) {
      return absl::InvalidArgumentError(absl::StrCat("bad code point: ", text));
    }
    c = v;
  } else {
    const std::optional<std::u32string> u = DecodeUtf8(text);
    if (!u.has_value() || u->size() != 1) {
      return absl::InvalidArgumentError(
          absl::StrCat("expected one jamo character: \"", text, "\""));
    }
    c = (*u)[0];
  }
  if (RoleOf(c) == role) return c;
  if (const char32_t m = CompatToRole(c, role); m != 0) return m;
  return absl::InvalidArgumentError(absl::StrCat(
      "\"", text, "\" is not a jamo of role ", std::string(1, RoleLetter(role))));
}

absl::StatusOr<JamoSpec> ParseJamoSpec(std::string_view text) {
  if (text.empty()) return absl::InvalidArgumentError("empty jamo");
  const std::string_view rest = text.substr(1);
  JamoSpec spec;
  switch (text[0]) {
    case 'L': spec.role = Role::kL; break;
    case 'V': spec.role = Role::kV; break;
    case 'T': spec.role = Role::kT; break;
    case 'C': {
      spec.either = true;
      // Explicitly pair old conjoining forms that have no compatibility jamo.
      if (const size_t slash = rest.find('/'); slash != rest.npos) {
        const auto initial = ParseJamoOfRole(rest.substr(0, slash), Role::kL);
        if (!initial.ok()) return initial.status();
        const auto final = ParseJamoOfRole(rest.substr(slash + 1), Role::kT);
        if (!final.ok()) return final.status();
        spec.initial = *initial;
        spec.final = *final;
        return spec;
      }
      for (const auto& consonant : kOldSharedConsonants) {
        if (rest == consonant.letter) {
          spec.initial = consonant.initial;
          spec.final = consonant.final;
          return spec;
        }
      }
      const absl::StatusOr<char32_t> l = ParseJamoOfRole(rest, Role::kL);
      const absl::StatusOr<char32_t> t = ParseJamoOfRole(rest, Role::kT);
      spec.initial = l.ok() ? *l : 0;
      spec.final = t.ok() ? *t : 0;
      if (spec.initial == 0 && spec.final == 0) {
        return absl::InvalidArgumentError(
            absl::StrCat("\"", text, "\" has neither an L nor a T form"));
      }
      return spec;
    }
    default:
      return absl::InvalidArgumentError(absl::StrCat(
          "jamo must start with L, V, T or C: \"", text, "\""));
  }
  absl::StatusOr<char32_t> j = ParseJamoOfRole(rest, spec.role);
  if (!j.ok()) return j.status();
  spec.jamo = *j;
  return spec;
}

void AppendUtf8(char32_t c, std::string* out) {
  if (c < 0x80) {
    out->push_back(static_cast<char>(c));
  } else if (c < 0x800) {
    out->push_back(static_cast<char>(0xC0 | (c >> 6)));
    out->push_back(static_cast<char>(0x80 | (c & 0x3F)));
  } else if (c < 0x10000) {
    out->push_back(static_cast<char>(0xE0 | (c >> 12)));
    out->push_back(static_cast<char>(0x80 | ((c >> 6) & 0x3F)));
    out->push_back(static_cast<char>(0x80 | (c & 0x3F)));
  } else {
    out->push_back(static_cast<char>(0xF0 | (c >> 18)));
    out->push_back(static_cast<char>(0x80 | ((c >> 12) & 0x3F)));
    out->push_back(static_cast<char>(0x80 | ((c >> 6) & 0x3F)));
    out->push_back(static_cast<char>(0x80 | (c & 0x3F)));
  }
}

std::string ToUtf8(std::u32string_view s) {
  std::string out;
  for (char32_t c : s) AppendUtf8(c, &out);
  return out;
}

std::optional<std::u32string> DecodeUtf8(std::string_view s) {
  static constexpr char32_t kMin[] = {0, 0, 0x80, 0x800, 0x10000};
  std::u32string out;
  size_t i = 0;
  while (i < s.size()) {
    const uint8_t b = static_cast<uint8_t>(s[i]);
    int len;
    char32_t c;
    if (b < 0x80) {
      len = 1, c = b;
    } else if ((b & 0xE0) == 0xC0) {
      len = 2, c = b & 0x1F;
    } else if ((b & 0xF0) == 0xE0) {
      len = 3, c = b & 0x0F;
    } else if ((b & 0xF8) == 0xF0) {
      len = 4, c = b & 0x07;
    } else {
      return std::nullopt;
    }
    if (i + len > s.size()) return std::nullopt;
    for (int k = 1; k < len; ++k) {
      const uint8_t cb = static_cast<uint8_t>(s[i + k]);
      if ((cb & 0xC0) != 0x80) return std::nullopt;
      c = (c << 6) | (cb & 0x3F);
    }
    if (c < kMin[len] || c > 0x10FFFF || InRange(c, 0xD800, 0xDFFF)) {
      return std::nullopt;
    }
    out.push_back(c);
    i += len;
  }
  return out;
}

}  // namespace mozc::hangul
