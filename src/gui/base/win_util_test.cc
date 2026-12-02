// Copyright 2026, mozc-ko contributors.
// SPDX-License-Identifier: BSD-3-Clause

#include "gui/base/win_util.h"

#include <string>

#include "testing/gunit.h"

namespace mozc::gui {

struct WinUtilTestPeer {
  static constexpr auto Apply = &WinUtil::ApplyHotKeyChange;
};

namespace {

using Result = WinUtil::HotKeyUpdateResult;

TEST(WinUtilTest, HotKeyWriteFailureSkipsTheConfigWrite) {
  auto unexpected = [] {
    ADD_FAILURE() << "The failed registry write must abort the transaction";
    return true;
  };
  EXPECT_EQ(
      WinUtilTestPeer::Apply([] { return false; }, unexpected, unexpected),
      Result::kFailed);
}

TEST(WinUtilTest, ConfigWriteFailureRestoresTheHotKey) {
  std::string operations;
  EXPECT_EQ(WinUtilTestPeer::Apply(
                [&] {
                  operations += "hotkey ";
                  return true;
                },
                [&] {
                  operations += "config ";
                  return false;
                },
                [&] {
                  operations += "restore";
                  return true;
                }),
            Result::kFailed);
  EXPECT_EQ(operations, "hotkey config restore");
}

}  // namespace
}  // namespace mozc::gui
