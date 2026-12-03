// Copyright 2026, mozc-ko contributors.
// SPDX-License-Identifier: BSD-3-Clause

#include "unix/fcitx5/korean_ipc.h"

#include <cstdlib>

#include "absl/log/log.h"
#include "base/file_util.h"
#include "base/system_util.h"

namespace mozc::fcitx5ko {

bool ConfigureProfile() {
  const char* path = std::getenv("MOZC_KO_PROFILE_DIR");
  if (!path) {
    return true;
  }
  if (path[0] != '/' || !FileUtil::DirectoryExists(path).ok()) {
    LOG(ERROR) << "MOZC_KO_PROFILE_DIR must be an existing absolute directory";
    return false;
  }
  SystemUtil::SetUserProfileDirectory(path);
  return true;
}

}  // namespace mozc::fcitx5ko
