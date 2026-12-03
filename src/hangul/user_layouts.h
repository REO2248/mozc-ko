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
};

std::filesystem::path UserLayoutDirectory();
UserLayouts DiscoverUserLayouts(const std::filesystem::path& directory);

// Logs diagnostics and returns nullptr when the selected layout is unavailable.
std::shared_ptr<const CompiledLayout> FindUserLayout(std::string_view id);

}  // namespace mozc::hangul

#endif  // MOZC_HANGUL_USER_LAYOUTS_H_
