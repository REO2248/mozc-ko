// Copyright 2026, mozc-ko contributors.
// SPDX-License-Identifier: BSD-3-Clause

#ifndef MOZC_WIN32_TIP_TIP_HANJA_BOUNDARY_H_
#define MOZC_WIN32_TIP_TIP_HANJA_BOUNDARY_H_

#include <string_view>

namespace mozc::win32::tsf {

// The lookup input is Hangul. These are the grapheme rules relevant at
// either edge of a Hangul range, including adjacent supplementary selectors.
inline bool IsHanjaBoundary(std::wstring_view left, std::wstring_view right) {
  if (left.empty() || right.empty()) {
    return true;
  }
  const char32_t a = left.back();
  char32_t b = right.front();
  const auto high = [](char32_t c) { return 0xd800 <= c && c <= 0xdbff; };
  const auto low = [](char32_t c) { return 0xdc00 <= c && c <= 0xdfff; };
  if (high(a) && low(b)) {
    return false;
  }
  if (high(b)) {
    if (right.size() < 2 || !low(right[1])) {
      return false;
    }
    b = 0x10000 + ((b - 0xd800) << 10) + (right[1] - 0xdc00);
  }
  if ((b >= 0xfe00 && b <= 0xfe0f) || (b >= 0xe0100 && b <= 0xe01ef) ||
      (b >= 0x302e && b <= 0x302f) || b == 0x200d) {
    return false;
  }
  const auto l = [](char32_t c) {
    return (c >= 0x1100 && c <= 0x115f) || (c >= 0xa960 && c <= 0xa97c);
  };
  const auto v = [](char32_t c) {
    return (c >= 0x1160 && c <= 0x11a7) || (c >= 0xd7b0 && c <= 0xd7c6);
  };
  const auto t = [](char32_t c) {
    return (c >= 0x11a8 && c <= 0x11ff) || (c >= 0xd7cb && c <= 0xd7fb);
  };
  const auto syllable = [](char32_t c) { return c >= 0xac00 && c <= 0xd7a3; };
  const bool lv = syllable(a) && (a - 0xac00) % 28 == 0;
  return !(l(a) && (l(b) || v(b) || syllable(b))) &&
         !((lv || v(a)) && (v(b) || t(b))) &&
         !((t(a) || (syllable(a) && !lv)) && t(b));
}

// Only a byte-for-byte readback of the whole emitted text proves provenance,
// including a Space key's trailing ASCII space.
inline std::wstring_view JustCommittedReading(std::wstring_view expected,
                                              std::wstring_view observed) {
  if (expected != observed) {
    return {};
  }
  if (expected.ends_with(L" ")) {
    expected.remove_suffix(1);
  }
  return expected;
}

}  // namespace mozc::win32::tsf

#endif  // MOZC_WIN32_TIP_TIP_HANJA_BOUNDARY_H_
