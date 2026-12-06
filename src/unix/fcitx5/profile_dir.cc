// Copyright 2026, mozc-ko contributors.
// SPDX-License-Identifier: BSD-3-Clause

#include "unix/fcitx5/profile_dir.h"

#include <pwd.h>
#include <sys/stat.h>
#include <unistd.h>

#include <array>
#include <cstdlib>
#include <string>

#include "absl/log/log.h"
#include "base/environ.h"
#include "base/file_util.h"
#include "base/system_util.h"

namespace mozc::fcitx5ko {
namespace {

#if defined(__linux__)

// $HOME from the password database, mirroring SystemUtil's fallback when
// HOME is unset.
std::string PasswdHome() {
  std::array<char, 1024> buffer;
  struct passwd entry;
  struct passwd* result = nullptr;
  if (getpwuid_r(geteuid(), &entry, buffer.data(), buffer.size(), &result) ==
          0 &&
      result != nullptr && entry.pw_dir != nullptr) {
    return entry.pw_dir;
  }
  return {};
}

#endif  // __linux__

// Files only mozc-ko writes or reads inside the profile directory. Their
// presence marks a directory as a Korean profile and triggers migration.
// Anything else there belongs to Japanese Mozc and is left untouched.
constexpr const char* kKoreanFiles[] = {
    "korean-fcitx5.textproto",
    "hanja-history.db",
    "hanja-history.db.generation",
    "korean-prediction-history.bin",
};

// Copied into the new profile when a migration runs, but never mark a
// directory as Korean on their own: .encrypt_key.db is shared with Japanese
// Mozc, and *.tmp files are partial writes.
constexpr const char* kKoreanCopyOnlyFiles[] = {
    ".encrypt_key.db",
    "hanja-history.db.generation.tmp",
    "hanja-history.db.tmp",
    "korean-prediction-history.bin.tmp",
};

bool HasKoreanFiles(const std::filesystem::path& directory) {
  for (const char* name : kKoreanFiles) {
    if (FileUtil::FileExists((directory / name).string()).ok()) {
      return true;
    }
  }
  return false;
}

void CopyMigratedFile(const std::filesystem::path& from,
                      const std::filesystem::path& to) {
  // Copy through a private temporary name so the addon and the server can
  // start their one-time migration at the same time without interleaving
  // writes into the destination.
  const std::string temporary =
      to.string() + "." + std::to_string(getpid()) + ".migrating";
  if (!FileUtil::CopyFile(from.string(), temporary).ok()) {
    LOG(WARNING) << "Could not copy " << from << " to " << to;
    FileUtil::UnlinkOrLogError(temporary);
    return;
  }
  ::chmod(temporary.c_str(), 0600);
  if (!FileUtil::AtomicRename(temporary, to.string()).ok()) {
    LOG(WARNING) << "Could not install migrated " << to;
    FileUtil::UnlinkOrLogError(temporary);
  }
}

}  // namespace

std::filesystem::path ProfileDirectory() {
#if defined(__linux__)
  if (const std::filesystem::path xdg = Environ::GetEnv("XDG_CONFIG_HOME");
      xdg.is_absolute()) {
    return xdg / "mozc-ko";
  }
  std::string home = Environ::GetEnv("HOME");
  if (home.empty()) {
    home = PasswdHome();
  }
  if (home.empty()) {
    return {};
  }
  return std::filesystem::path(home) / ".config" / "mozc-ko";
#else
  return SystemUtil::GetUserProfileDirectory();
#endif
}

std::filesystem::path ConfiguredProfileDirectory() {
  if (const char* override = std::getenv("MOZC_KO_PROFILE_DIR")) {
    const std::filesystem::path path(override);
    return path.is_absolute() ? path : std::filesystem::path{};
  }
  return ProfileDirectory();
}

std::filesystem::path LegacyProfileDirectory() {
#if defined(__linux__)
  std::string home = Environ::GetEnv("HOME");
  if (home.empty()) {
    home = PasswdHome();
    // Mirrors SystemUtil: without HOME the legacy profile is ~/.mozc of the
    // passwd entry, with no XDG lookup.
    return home.empty() ? std::filesystem::path{}
                        : std::filesystem::path(home) / ".mozc";
  }
  const std::filesystem::path legacy = std::filesystem::path(home) / ".mozc";
  if (FileUtil::DirectoryExists(legacy.string()).ok()) {
    return legacy;
  }
  if (const std::string xdg = Environ::GetEnv("XDG_CONFIG_HOME");
      !xdg.empty()) {
    return std::filesystem::path(xdg) / "mozc";
  }
  return std::filesystem::path(home) / ".config" / "mozc";
#else
  return {};
#endif
}

void MigrateLegacyProfile(const std::filesystem::path& directory,
                          const std::filesystem::path& legacy) {
  if (directory.empty() || legacy.empty() || directory == legacy ||
      HasKoreanFiles(directory) || !HasKoreanFiles(legacy)) {
    return;
  }
  std::error_code error;
  std::filesystem::create_directories(directory, error);
  if (error) {
    LOG(WARNING) << "Could not create " << directory << " for migration: "
                 << error.message();
    return;
  }
  ::chmod(directory.c_str(), 0700);
  const auto copy_missing = [&](const auto& files) {
    for (const char* file : files) {
      const auto from = legacy / file;
      const auto to = directory / file;
      if (FileUtil::FileExists(from.string()).ok() &&
          !FileUtil::FileExists(to.string()).ok()) {
        CopyMigratedFile(from, to);
      }
    }
  };
  copy_missing(kKoreanFiles);
  copy_missing(kKoreanCopyOnlyFiles);
}

}  // namespace mozc::fcitx5ko
