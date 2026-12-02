// Copyright 2026, mozc-ko contributors.
// SPDX-License-Identifier: BSD-3-Clause

#ifndef MOZC_WIN32_TIP_TIP_HANJA_BOUNDARY_H_
#define MOZC_WIN32_TIP_TIP_HANJA_BOUNDARY_H_

#include <string_view>

namespace mozc::win32::tsf {

// Tests both boundaries in UTF-16 using the system ICU character iterator
// (the UAX #29 extended grapheme rules for the system's Unicode version).
bool HasGraphemeBoundaries(std::wstring_view left, std::wstring_view target,
                           std::wstring_view right);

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
