// SPDX-License-Identifier: BSD-3-Clause
#ifndef MOZC_KO_REWRITER_NFC_H_
#define MOZC_KO_REWRITER_NFC_H_

#include <optional>
#include <string>
#include <string_view>

namespace mozc::ko_rewriter::internal {

// Unicode 17.0.0 NFC. Returns nullopt for ill-formed UTF-8.
std::optional<std::string> NormalizeNfc(std::string_view input);

}  // namespace mozc::ko_rewriter::internal

#endif  // MOZC_KO_REWRITER_NFC_H_
