// Copyright 2026, mozc-ko contributors.
// SPDX-License-Identifier: BSD-3-Clause

#include "win32/tip/tip_hanja_boundary.h"

#include <icu.h>

#include <cstdint>
#include <limits>
#include <memory>
#include <string>
#include <string_view>

namespace mozc::win32::tsf {

bool HasGraphemeBoundaries(std::wstring_view left, std::wstring_view target,
                           std::wstring_view right) {
  const size_t units = left.size() + target.size() + right.size();
  if (target.empty() || units > std::numeric_limits<int32_t>::max()) {
    return false;
  }
  std::u16string text;
  text.reserve(units);
  text.append(left.begin(), left.end());
  text.append(target.begin(), target.end());
  text.append(right.begin(), right.end());

  UErrorCode status = U_ZERO_ERROR;
  const std::unique_ptr<UBreakIterator, decltype(&ubrk_close)> boundaries(
      ubrk_open(UBRK_CHARACTER, "", text.data(), static_cast<int32_t>(units),
                &status),
      ubrk_close);
  return U_SUCCESS(status) && boundaries &&
         ubrk_isBoundary(boundaries.get(), static_cast<int32_t>(left.size())) &&
         ubrk_isBoundary(boundaries.get(),
                         static_cast<int32_t>(left.size() + target.size()));
}

}  // namespace mozc::win32::tsf
