// Copyright 2026, mozc-ko contributors.
// SPDX-License-Identifier: BSD-3-Clause

#include "win32/base/uninstall_helper.h"

#include <msctf.h>
#include <windows.h>

#include <array>
#include <cwchar>

#include "testing/gunit.h"
#include "win32/base/input_dll.h"
#include "win32/base/tsf_profile.h"

namespace mozc::win32 {
namespace {

LAYOUTORTIPPROFILE OwnProfile(bool is_default) {
  return {.dwProfileType = LOTP_INPUTPROCESSOR,
          .langid = TsfProfile::GetLangId(),
          .clsid = TsfProfile::GetTextServiceGuid(),
          .guidProfile = TsfProfile::GetProfileGuid(),
          .catid = GUID_TFCAT_TIP_KEYBOARD,
          .dwFlags = is_default ? LOT_DEFAULT : 0u};
}

LAYOUTORTIPPROFILE Layout(LANGID language, const wchar_t* id) {
  LAYOUTORTIPPROFILE result{.dwProfileType = LOTP_KEYBOARDLAYOUT,
                            .langid = language};
  wcscpy_s(result.szId, id);
  return result;
}

TEST(UninstallHelperTest, KoreanLayoutTakesPriorityOverOtherLanguages) {
  const auto profiles =
      std::array{OwnProfile(true), Layout(0x0411, L"00000411"),
                 Layout(0x0412, L"0412:00000412"), Layout(0x0409, L"00000409")};
  EXPECT_EQ(UninstallHelper::SelectKoreanUninstallFallback(profiles),
            L"0x0412:00000412");
}

TEST(UninstallHelperTest, SkipsDisabledKoreanLayoutAndPreservesOtherDefault) {
  auto disabled = Layout(0x0412, L"00000412");
  disabled.dwFlags = LOT_DISABLED;
  auto profiles =
      std::array{OwnProfile(true), disabled, Layout(0x0409, L"00000409")};
  EXPECT_EQ(UninstallHelper::SelectKoreanUninstallFallback(profiles),
            L"0x0409:00000409");
  profiles[0] = OwnProfile(false);
  EXPECT_TRUE(UninstallHelper::SelectKoreanUninstallFallback(profiles).empty());
}

TEST(UninstallHelperTest, UserApiFailuresReachTheInstaller) {
  bool removed = false;
  EXPECT_FALSE(UninstallHelper::ApplyKoreanUserRemoval(
      true, [] { return false; },
      [&] {
        removed = true;
        return true;
      }));
  EXPECT_FALSE(removed);
  EXPECT_FALSE(UninstallHelper::ApplyKoreanUserRemoval(
      true, [] { return true; }, [] { return false; }));
}

}  // namespace
}  // namespace mozc::win32
