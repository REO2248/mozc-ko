// Copyright 2026, mozc-ko contributors.
// SPDX-License-Identifier: BSD-3-Clause

#include "unix/fcitx5/profile_dir.h"

#include <sys/stat.h>
#include <sys/types.h>
#include <unistd.h>

#include <atomic>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <map>
#include <string>
#include <string_view>

#include "absl/cleanup/cleanup.h"
#include "absl/strings/string_view.h"
#include "base/environ.h"
#include "base/file_util.h"
#include "base/system_util.h"
#include "testing/gunit.h"
#include "unix/fcitx5/korean_ipc.h"

namespace mozc::fcitx5ko {
namespace {

class MockEnviron : public EnvironInterface {
 public:
  explicit MockEnviron(std::map<std::string, std::string> values)
      : values_(std::move(values)) {}

  std::string GetEnv(absl::string_view env_var) override {
    const auto it = values_.find(std::string(env_var));
    return it == values_.end() ? "" : it->second;
  }

 private:
  std::map<std::string, std::string> values_;
};

class ScopedMockEnv {
 public:
  explicit ScopedMockEnv(std::map<std::string, std::string> values)
      : mock_(std::move(values)) {
    Environ::SetMockForUnitTest(&mock_);
  }
  ~ScopedMockEnv() { Environ::SetMockForUnitTest(nullptr); }

 private:
  MockEnviron mock_;
};

std::filesystem::path TempDir(std::string_view name) {
  static std::atomic<int> counter{0};
  const auto dir = std::filesystem::temp_directory_path() /
                   ("mozc-ko-profile-test-" + std::to_string(getpid()) + "-" +
                    std::string(name) + "-" + std::to_string(counter++));
  std::filesystem::create_directories(dir);
  return dir;
}

void WriteFile(const std::filesystem::path& path, std::string_view content) {
  std::filesystem::create_directories(path.parent_path());
  std::ofstream out(path, std::ios::binary);
  out << content;
}

std::string ReadFile(const std::filesystem::path& path) {
  std::ifstream in(path, std::ios::binary);
  return {std::istreambuf_iterator<char>(in),
          std::istreambuf_iterator<char>()};
}

mode_t FileMode(const std::filesystem::path& path) {
  struct stat st;
  EXPECT_EQ(::stat(path.c_str(), &st), 0);
  return st.st_mode & 07777;
}

TEST(ProfileDirTest, ProfileDirectoryPrefersAbsoluteXdgConfigHome) {
  ScopedMockEnv env({{"XDG_CONFIG_HOME", "/xdg/config"}, {"HOME", "/home/u"}});
  EXPECT_EQ(ProfileDirectory(),
            std::filesystem::path("/xdg/config/mozc-ko"));
}

TEST(ProfileDirTest, ProfileDirectoryFallsBackToHomeConfig) {
  ScopedMockEnv env({{"HOME", "/home/u"}});
  EXPECT_EQ(ProfileDirectory(),
            std::filesystem::path("/home/u/.config/mozc-ko"));
}

TEST(ProfileDirTest, ProfileDirectoryIgnoresRelativeXdgConfigHome) {
  ScopedMockEnv env({{"XDG_CONFIG_HOME", "relative/dir"}, {"HOME", "/home/u"}});
  EXPECT_EQ(ProfileDirectory(),
            std::filesystem::path("/home/u/.config/mozc-ko"));
}

TEST(ProfileDirTest, ProfileDirectoryIgnoresEmptyXdgConfigHome) {
  ScopedMockEnv env({{"XDG_CONFIG_HOME", ""}, {"HOME", "/home/u"}});
  EXPECT_EQ(ProfileDirectory(),
            std::filesystem::path("/home/u/.config/mozc-ko"));
}

TEST(ProfileDirTest, ProfileDirectoryFallsBackToPasswdHome) {
  ScopedMockEnv env({});
  const auto dir = ProfileDirectory();
  ASSERT_FALSE(dir.empty());
  EXPECT_TRUE(dir.is_absolute());
  EXPECT_EQ(dir.filename(), "mozc-ko");
  EXPECT_EQ(dir.parent_path().filename(), ".config");
}

TEST(ProfileDirTest, LegacyProfilePrefersExistingDotMozc) {
  const auto home = TempDir("legacy-dotmozc");
  const auto dot_mozc = home / ".mozc";
  std::filesystem::create_directories(dot_mozc);
  ScopedMockEnv env({{"HOME", home.string()},
                     {"XDG_CONFIG_HOME", "/xdg/config"}});
  EXPECT_EQ(LegacyProfileDirectory(), dot_mozc);
}

TEST(ProfileDirTest, LegacyProfileUsesXdgConfigHomeMojc) {
  const auto home = TempDir("legacy-xdg");
  ScopedMockEnv env({{"HOME", home.string()},
                     {"XDG_CONFIG_HOME", "/xdg/config"}});
  EXPECT_EQ(LegacyProfileDirectory(),
            std::filesystem::path("/xdg/config/mozc"));
}

TEST(ProfileDirTest, LegacyProfileDefaultsToHomeConfigMojc) {
  const auto home = TempDir("legacy-default");
  ScopedMockEnv env({{"HOME", home.string()}});
  EXPECT_EQ(LegacyProfileDirectory(), home / ".config" / "mozc");
}

TEST(ProfileDirTest, LegacyProfileWithoutHomeUsesDotMozc) {
  ScopedMockEnv env({});
  const auto legacy = LegacyProfileDirectory();
  ASSERT_FALSE(legacy.empty());
  EXPECT_TRUE(legacy.is_absolute());
  EXPECT_EQ(legacy.filename(), ".mozc");
}

TEST(ProfileDirTest, MigrationCopiesOnlyKoreanFiles) {
  const auto root = TempDir("migrate-copy");
  const auto legacy = root / "legacy";
  const auto fresh = root / "fresh";
  WriteFile(legacy / "korean-fcitx5.textproto", "layout: DUBEOLSIK\n");
  WriteFile(legacy / "hanja-history.db", "encrypted-history");
  WriteFile(legacy / "hanja-history.db.generation", "0123456789abcdef");
  WriteFile(legacy / "hanja-history.db.generation.tmp", "tmp-marker");
  WriteFile(legacy / "hanja-history.db.tmp", "tmp-db");
  WriteFile(legacy / "korean-prediction-history.bin", "history-bytes");
  WriteFile(legacy / "korean-prediction-history.bin.tmp", "partial-history");
  WriteFile(legacy / ".encrypt_key.db", "key");
  for (const char* name :
       {"config1.db", "user_dictionary.db", "segment.db", "boundary.db",
        ".history.db", "keymap.tsv", "unknown.txt"}) {
    WriteFile(legacy / name, "japanese-or-unknown");
  }

  MigrateLegacyProfile(fresh, legacy);

  EXPECT_EQ(ReadFile(fresh / "korean-fcitx5.textproto"),
            "layout: DUBEOLSIK\n");
  EXPECT_EQ(ReadFile(fresh / "hanja-history.db"), "encrypted-history");
  EXPECT_EQ(ReadFile(fresh / "hanja-history.db.generation"),
            "0123456789abcdef");
  EXPECT_EQ(ReadFile(fresh / "hanja-history.db.generation.tmp"), "tmp-marker");
  EXPECT_EQ(ReadFile(fresh / "hanja-history.db.tmp"), "tmp-db");
  EXPECT_EQ(ReadFile(fresh / "korean-prediction-history.bin"), "history-bytes");
  EXPECT_EQ(ReadFile(fresh / "korean-prediction-history.bin.tmp"),
            "partial-history");
  EXPECT_EQ(ReadFile(fresh / ".encrypt_key.db"), "key");
  EXPECT_EQ(FileMode(fresh / "hanja-history.db"), 0600);
  EXPECT_EQ(FileMode(fresh / ".encrypt_key.db"), 0600);
  EXPECT_EQ(FileMode(fresh / "korean-prediction-history.bin"), 0600);
  EXPECT_EQ(FileMode(fresh), 0700);
  for (const char* name :
       {"config1.db", "user_dictionary.db", "segment.db", "boundary.db",
        ".history.db", "keymap.tsv", "unknown.txt"}) {
    EXPECT_FALSE(FileUtil::FileExists((fresh / name).string()).ok())
        << name;
    EXPECT_TRUE(FileUtil::FileExists((legacy / name).string()).ok()) << name;
  }
  // Migration copies; it never moves or deletes legacy files.
  EXPECT_TRUE(
      FileUtil::FileExists((legacy / "korean-fcitx5.textproto").string()).ok());
  EXPECT_TRUE(FileUtil::FileExists((legacy / "hanja-history.db").string()).ok());
}

TEST(ProfileDirTest, MigrationSkipsInitializedDirectory) {
  const auto root = TempDir("migrate-skip");
  const auto legacy = root / "legacy";
  const auto fresh = root / "fresh";
  WriteFile(fresh / "korean-fcitx5.textproto", "layout: SINCE_GUL\n");
  WriteFile(legacy / "korean-fcitx5.textproto", "layout: DUBEOLSIK\n");
  WriteFile(legacy / "hanja-history.db", "encrypted-history");

  MigrateLegacyProfile(fresh, legacy);

  EXPECT_EQ(ReadFile(fresh / "korean-fcitx5.textproto"),
            "layout: SINCE_GUL\n");
  EXPECT_FALSE(FileUtil::FileExists((fresh / "hanja-history.db").string()).ok());
}

TEST(ProfileDirTest, MigrationWithoutKoreanFilesDoesNothing) {
  const auto root = TempDir("migrate-empty");
  const auto legacy = root / "legacy";
  const auto fresh = root / "fresh";
  WriteFile(legacy / "config1.db", "japanese");
  WriteFile(legacy / "user_dictionary.db", "japanese");

  MigrateLegacyProfile(fresh, legacy);

  EXPECT_FALSE(std::filesystem::exists(fresh));
}

TEST(ProfileDirTest, MigrationDoesNotTriggerOnSharedOrPartialFiles) {
  const auto root = TempDir("migrate-shared-only");
  const auto legacy = root / "legacy";
  const auto fresh = root / "fresh";
  // A Japanese-only profile can still hold the shared encryption key and
  // leftover partial writes; none of them mark it as a Korean profile.
  WriteFile(legacy / ".encrypt_key.db", "key");
  WriteFile(legacy / "hanja-history.db.tmp", "partial");
  WriteFile(legacy / "korean-prediction-history.bin.tmp", "partial");
  WriteFile(legacy / "config1.db", "japanese");

  MigrateLegacyProfile(fresh, legacy);

  EXPECT_FALSE(std::filesystem::exists(fresh));
}

TEST(ProfileDirTest, MigrationWithSameDirectoryDoesNothing) {
  const auto dir = TempDir("migrate-same");
  WriteFile(dir / "korean-fcitx5.textproto", "layout: DUBEOLSIK\n");
  MigrateLegacyProfile(dir, dir);
  EXPECT_EQ(ReadFile(dir / "korean-fcitx5.textproto"),
            "layout: DUBEOLSIK\n");
}

class ProfileDirEnv {
 public:
  ProfileDirEnv() {
    old_override_ = std::getenv("MOZC_KO_PROFILE_DIR");
    if (old_override_ != nullptr) {
      old_override_value_ = old_override_;
    }
    unsetenv("MOZC_KO_PROFILE_DIR");
  }
  ~ProfileDirEnv() {
    if (old_override_ != nullptr) {
      setenv("MOZC_KO_PROFILE_DIR", old_override_value_.c_str(), 1);
    } else {
      unsetenv("MOZC_KO_PROFILE_DIR");
    }
  }

 private:
  const char* old_override_ = nullptr;
  std::string old_override_value_;
};

TEST(ProfileDirTest, ForProfileDefaultsToMozcKoDirectory) {
  ProfileDirEnv env_guard;
  const auto home = TempDir("forprofile-default");
  ScopedMockEnv env({{"HOME", home.string()}});

  const auto endpoint = Endpoint::ForProfile();
  ASSERT_TRUE(endpoint.has_value());
  const auto expected = std::filesystem::canonical(home / ".config" / "mozc-ko");
  EXPECT_EQ(std::filesystem::path(SystemUtil::GetUserProfileDirectory()),
            expected);
  EXPECT_TRUE(std::filesystem::is_directory(expected));
}

TEST(ProfileDirTest, ForProfileMigratesKoreanFilesFromLegacyProfile) {
  ProfileDirEnv env_guard;
  const auto home = TempDir("forprofile-migrate");
  const auto legacy = home / ".config" / "mozc";
  const auto fresh = home / ".config" / "mozc-ko";
  WriteFile(legacy / "korean-fcitx5.textproto", "layout: DUBEOLSIK\n");
  WriteFile(legacy / "hanja-history.db", "encrypted-history");
  WriteFile(legacy / "config1.db", "japanese");
  ScopedMockEnv env({{"HOME", home.string()}});

  const auto endpoint = Endpoint::ForProfile();
  ASSERT_TRUE(endpoint.has_value());
  EXPECT_EQ(ReadFile(fresh / "korean-fcitx5.textproto"),
            "layout: DUBEOLSIK\n");
  EXPECT_EQ(ReadFile(fresh / "hanja-history.db"), "encrypted-history");
  EXPECT_FALSE(FileUtil::FileExists((fresh / "config1.db").string()).ok());
  EXPECT_TRUE(FileUtil::FileExists((legacy / "config1.db").string()).ok());
  EXPECT_TRUE(
      FileUtil::FileExists((legacy / "korean-fcitx5.textproto").string()).ok());
}

TEST(ProfileDirTest, ConfiguredProfileDirectoryCombinesOverrideAndDefault) {
  ProfileDirEnv env_guard;
  ScopedMockEnv env({{"HOME", "/home/u"}});
  EXPECT_EQ(ConfiguredProfileDirectory(),
            std::filesystem::path("/home/u/.config/mozc-ko"));
  setenv("MOZC_KO_PROFILE_DIR", "/custom/profile", 1);
  EXPECT_EQ(ConfiguredProfileDirectory(),
            std::filesystem::path("/custom/profile"));
  setenv("MOZC_KO_PROFILE_DIR", "relative/profile", 1);
  EXPECT_TRUE(ConfiguredProfileDirectory().empty());
}

TEST(ProfileDirTest, ForProfileHonorsAbsoluteOverrideWithoutMigration) {
  ProfileDirEnv env_guard;
  const auto home = TempDir("forprofile-override");
  const auto override_dir = home / "custom";
  const auto legacy = home / ".config" / "mozc";
  WriteFile(legacy / "korean-fcitx5.textproto", "layout: DUBEOLSIK\n");
  WriteFile(legacy / "hanja-history.db", "encrypted-history");
  ScopedMockEnv env({{"HOME", home.string()}});
  setenv("MOZC_KO_PROFILE_DIR", override_dir.c_str(), 1);

  const auto endpoint = Endpoint::ForProfile();
  ASSERT_TRUE(endpoint.has_value());
  EXPECT_EQ(std::filesystem::path(SystemUtil::GetUserProfileDirectory()),
            std::filesystem::canonical(override_dir));
  EXPECT_FALSE(
      FileUtil::FileExists((override_dir / "korean-fcitx5.textproto")
                               .string())
          .ok());
  EXPECT_FALSE(
      FileUtil::FileExists((override_dir / "hanja-history.db").string()).ok());
}

}  // namespace
}  // namespace mozc::fcitx5ko
