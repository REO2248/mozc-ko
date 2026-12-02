// Copyright 2026, mozc-ko contributors.
// SPDX-License-Identifier: BSD-3-Clause

#include "win32/tip/korean_replay_keyboard.h"

#include <windows.h>

#include "testing/gunit.h"

namespace mozc::win32::tsf {
namespace {

constexpr UINT kCarrier = WM_APP + 37;
constexpr UINT kNext = WM_APP + 38;

// No TIP registration is needed: GetMessage invokes the actual thread hook.
thread_local KoreanReplayKeyboard keyboard;
thread_local KoreanReplayKeyboard::State original;
thread_local bool applied;

LRESULT CALLBACK TestMessageHook(int code, WPARAM flags, LPARAM parameter) {
  if (code == HC_ACTION && (flags & PM_REMOVE)) {
    auto& message = *reinterpret_cast<MSG*>(parameter);
    keyboard.Restore(&message);
    if (message.message == kCarrier) {
      applied = keyboard.Apply(original);
      message.message = WM_KEYDOWN;
      message.wParam = 'V';
    }
  }
  return ::CallNextHookEx(nullptr, code, flags, parameter);
}

TEST(KoreanReplayKeyboardTest, MessagePumpExposesOriginalCtrlShiftAndAltGr) {
  KoreanReplayKeyboard::State saved;
  ASSERT_TRUE(::GetKeyboardState(saved.data()));
  struct Cleanup {
    KoreanReplayKeyboard::State& saved;
    HHOOK hook;
    ~Cleanup() {
      keyboard.Restore();
      if (hook) {
        ::UnhookWindowsHookEx(hook);
      }
      ::SetKeyboardState(saved.data());
    }
  } cleanup{saved, ::SetWindowsHookExW(WH_GETMESSAGE, TestMessageHook, nullptr,
                                       ::GetCurrentThreadId())};
  ASSERT_TRUE(cleanup.hook);

  auto released = saved;
  for (int key :
       {VK_CONTROL, VK_LCONTROL, VK_SHIFT, VK_RSHIFT, VK_MENU, VK_RMENU}) {
    released[key] = 0;
  }
  original = released;
  for (int key :
       {VK_CONTROL, VK_LCONTROL, VK_SHIFT, VK_RSHIFT, VK_MENU, VK_RMENU}) {
    original[key] = 0x80;
  }
  ASSERT_TRUE(::SetKeyboardState(released.data()));
  ASSERT_TRUE(::PostThreadMessageW(::GetCurrentThreadId(), kCarrier, 0, 0));
  ASSERT_TRUE(::PostThreadMessageW(::GetCurrentThreadId(), kNext, 0, 0));
  MSG event{};
  ASSERT_GT(::GetMessageW(&event, nullptr, kCarrier, kCarrier), 0);
  ASSERT_TRUE(applied);
  EXPECT_EQ(event.message, WM_KEYDOWN);
  EXPECT_EQ(event.wParam, 'V');
  EXPECT_LT(::GetKeyState(VK_CONTROL), 0);
  EXPECT_LT(::GetKeyState(VK_SHIFT), 0);
  EXPECT_LT(::GetKeyState(VK_RMENU), 0);

  ASSERT_GT(::GetMessageW(&event, nullptr, kNext, kNext), 0);
  EXPECT_GE(::GetKeyState(VK_CONTROL), 0);
  EXPECT_GE(::GetKeyState(VK_SHIFT), 0);
  EXPECT_GE(::GetKeyState(VK_RMENU), 0);
}

}  // namespace
}  // namespace mozc::win32::tsf
