// Copyright 2026, mozc-ko contributors.
// SPDX-License-Identifier: BSD-3-Clause

#include "unix/fcitx5/key_event.h"

#include <linux/input-event-codes.h>

#include "fcitx-utils/key.h"
#include "fcitx/event.h"
#include "testing/gunit.h"
#include "unix/fcitx5/korean_ipc.pb.h"

namespace mozc::fcitx5ko {
namespace {

TEST(FcitxKeyTest, MapsJisNumpadCommaAndInternationalKeys) {
  EXPECT_EQ(PhysicalCode(KEY_KPJPCOMMA + 8), "NumpadComma");
  EXPECT_EQ(PhysicalCode(KEY_KPCOMMA + 8), "NumpadComma");
  EXPECT_EQ(PhysicalCode(KEY_RO + 8), "IntlRo");
  EXPECT_EQ(PhysicalCode(KEY_YEN + 8), "IntlYen");
  EXPECT_EQ(PhysicalCode(KEY_102ND + 8), "IntlBackslash");
  EXPECT_TRUE(PhysicalCode(0).empty());
}

TEST(FcitxKeyTest, KeepsKeypadNavigationOutOfHangulLayout) {
  Key navigation;
  fcitx::KeyEvent keypad_off(
      nullptr, fcitx::Key(FcitxKey_KP_Insert, fcitx::KeyStates(), KEY_KP0 + 8));
  ASSERT_TRUE(TranslateKey(keypad_off, navigation));
  EXPECT_EQ(navigation.kind(), Key::BOUNDARY);

  Key digit;
  fcitx::KeyEvent keypad_on(
      nullptr,
      fcitx::Key(FcitxKey_KP_0, fcitx::KeyState::NumLock, KEY_KP0 + 8));
  ASSERT_TRUE(TranslateKey(keypad_on, digit));
  EXPECT_EQ(digit.physical_code(), "Numpad0");
}

}  // namespace
}  // namespace mozc::fcitx5ko
