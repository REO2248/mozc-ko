// Copyright 2026, mozc-ko contributors.
// SPDX-License-Identifier: BSD-3-Clause

#ifndef MOZC_UNIX_FCITX5_PROFILE_DIR_H_
#define MOZC_UNIX_FCITX5_PROFILE_DIR_H_

#include <filesystem>

namespace mozc::fcitx5ko {

// Per-user directory holding mozc-ko state. On Linux this is
// ${XDG_CONFIG_HOME:-$HOME/.config}/mozc-ko, separate from the Japanese Mozc
// profile; other platforms keep SystemUtil::GetUserProfileDirectory().
// Returns an empty path when it cannot be resolved.
std::filesystem::path ProfileDirectory();

// The profile directory Endpoint::ForProfile() resolves: MOZC_KO_PROFILE_DIR
// when set to an absolute path, otherwise ProfileDirectory(). Returns an
// empty path when the override is not absolute or the default cannot be
// resolved.
std::filesystem::path ConfiguredProfileDirectory();

// The profile directory mozc-ko used before ProfileDirectory(): the shared
// Japanese Mozc directory. Returns an empty path when it does not apply.
std::filesystem::path LegacyProfileDirectory();

// One-time migration: copies the files only mozc-ko writes or reads (legacy
// settings, Hanja and prediction history, and their shared encryption key)
// from the legacy shared profile into directory, unless directory already
// has Korean files. Japanese Mozc files are never read, copied or modified.
void MigrateLegacyProfile(const std::filesystem::path& directory,
                          const std::filesystem::path& legacy);

}  // namespace mozc::fcitx5ko

#endif  // MOZC_UNIX_FCITX5_PROFILE_DIR_H_
