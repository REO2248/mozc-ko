// Copyright 2026, mozc-ko contributors.
// SPDX-License-Identifier: BSD-3-Clause

#ifndef MOZC_HANGUL_USER_LAYOUTS_H_
#define MOZC_HANGUL_USER_LAYOUTS_H_

#include <filesystem>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

#include "hangul/layout.h"

namespace mozc::hangul {

struct UserLayouts {
  std::vector<std::shared_ptr<const CompiledLayout>> layouts;
  std::vector<std::string> errors;

  // Looks up an already compiled layout without filesystem access.
  std::shared_ptr<const CompiledLayout> Find(std::string_view id) const;
};

bool IsValidUserLayoutId(std::string_view id);
std::filesystem::path UserLayoutDirectory();
UserLayouts DiscoverUserLayouts(const std::filesystem::path& directory);

// Discovers the per-user catalog and logs any invalid files.
UserLayouts LoadUserLayouts();

}  // namespace mozc::hangul

#endif  // MOZC_HANGUL_USER_LAYOUTS_H_
