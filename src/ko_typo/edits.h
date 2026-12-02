// Copyright 2026, mozc-ko contributors.
// SPDX-License-Identifier: BSD-3-Clause

#ifndef MOZC_KO_TYPO_EDITS_H_
#define MOZC_KO_TYPO_EDITS_H_

#include <cstddef>
#include <cstdint>
#include <span>
#include <vector>

#include "absl/container/flat_hash_map.h"
#include "absl/functional/function_ref.h"
#include "hangul/keycode.h"
#include "hangul/layout.h"

namespace mozc::ko_typo::internal {

enum class Edit { kSubstitute, kInsert, kDelete, kTranspose, kShift };
int Cost(Edit edit);  // Quarter-bit penalties.

// Staggered physical writing-key rows, independent of their layout outputs.
std::vector<hangul::KeyStroke> Neighbors(hangul::KeyStroke key);

class KeyboardEdits {
 public:
  explicit KeyboardEdits(const hangul::CompiledLayout& layout);

  // Visits edits in order of their first changed index. The callback can stop
  // enumeration by returning false.
  bool Visit(std::span<const hangul::KeyStroke> keys,
             absl::FunctionRef<bool(std::span<const hangul::KeyStroke>, Edit,
                                    size_t changed_index)>
                 visit) const;

 private:
  std::vector<hangul::KeyStroke> alphabet_;
  absl::flat_hash_map<uint32_t, std::vector<hangul::KeyStroke>> substitutions_;
  absl::flat_hash_map<uint32_t, hangul::KeyStroke> shifts_;
};

}  // namespace mozc::ko_typo::internal

#endif  // MOZC_KO_TYPO_EDITS_H_
