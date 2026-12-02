// SPDX-License-Identifier: BSD-3-Clause
#ifndef MOZC_KO_REWRITER_UNIT_H_
#define MOZC_KO_REWRITER_UNIT_H_

#include <optional>
#include <string>
#include <string_view>

namespace mozc::ko_rewriter {

struct UnitFormats {
  std::string with_symbol;
  std::string with_korean_name;
};

// Formats a signed ASCII decimal followed by a supported unit alias, with
// optional ASCII spaces. The original numeric token is preserved exactly.
std::optional<UnitFormats> FormatMeasurement(std::string_view input);

}  // namespace mozc::ko_rewriter

#endif  // MOZC_KO_REWRITER_UNIT_H_
