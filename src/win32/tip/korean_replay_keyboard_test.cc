// Copyright 2026, mozc-ko contributors.
// SPDX-License-Identifier: BSD-3-Clause

#include "win32/tip/korean_replay_keyboard.h"

#include <windows.h>

#include <vector>

#include "testing/gunit.h"

namespace mozc::win32::tsf {
namespace {

constexpr UINT kCarrier = WM_APP + 37;
constexpr UINT kNext = WM_APP + 38;

// No TIP registration is needed: GetMessage invokes the actual thread hook.
thread_local KoreanReplayKeyboard keyboard;
thread_local KoreanReplayKeyboard::State original;
thread_local bool applied;
thread_local int mouse_submissions;

LRESULT CALLBACK TestMessageHook(int code, WPARAM flags, LPARAM parameter) {
  if (code == HC_ACTION && (flags & PM_REMOVE)) {
    auto& message = *reinterpret_cast<MSG*>(parameter);
    keyboard.Restore(&message);
    ObserveKoreanClick(message, [] { ++mouse_submissions; });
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

TEST(KoreanReplayKeyboardTest, ReplayWaitsBehindMessagesQueuedAfterTheKeyHandler) {
  // The host's text for a commit-only write is queued after the key handler
  // returns, i.e. behind the replay carrier posted from inside the handler.
  // The fence re-posts the carrier so that text is dequeued first.
  MSG event{};
  ::PeekMessageW(&event, nullptr, 0, 0, PM_NOREMOVE);
  const auto thread = ::GetCurrentThreadId();
  ASSERT_TRUE(::PostThreadMessageW(thread, kCarrier, 0, 0));
  ASSERT_TRUE(::PostThreadMessageW(thread, kNext, 0, 0));  // Host text.
  std::vector<UINT> delivered;
  int turns = 0;
  while (delivered.empty() || delivered.back() != kCarrier) {
    ASSERT_GT(::GetMessageW(&event, nullptr, kCarrier, kNext), 0);
    if (event.message == kCarrier && !KoreanReplayFenceElapsed(turns)) {
      ASSERT_TRUE(::PostThreadMessageW(thread, kCarrier, 0, 0));
      continue;
    }
    delivered.push_back(event.message);
  }
  EXPECT_EQ(delivered, (std::vector<UINT>{kNext, kCarrier}));
  EXPECT_EQ(turns, kKoreanReplayFenceTurns);
}

TEST(KoreanReplayKeyboardTest, DragMessagesRetainOrderWhileCommitIsPending) {
  MSG event{};
  ::PeekMessageW(&event, nullptr, 0, 0, PM_NOREMOVE);
  const HHOOK hook = ::SetWindowsHookExW(WH_GETMESSAGE, TestMessageHook,
                                         nullptr, ::GetCurrentThreadId());
  struct Unhook {
    HHOOK hook;
    ~Unhook() {
      if (hook) {
        ::UnhookWindowsHookEx(hook);
      }
    }
  } cleanup{hook};
  ASSERT_TRUE(hook);

  mouse_submissions = 0;
  const auto thread = ::GetCurrentThreadId();
  ASSERT_TRUE(::PostThreadMessageW(thread, WM_LBUTTONDOWN, MK_LBUTTON, 1));
  ASSERT_TRUE(::PostThreadMessageW(thread, WM_MOUSEMOVE, MK_LBUTTON, 2));
  ASSERT_TRUE(::PostThreadMessageW(thread, WM_LBUTTONUP, 0, 3));
  for (UINT expected : {WM_LBUTTONDOWN, WM_MOUSEMOVE, WM_LBUTTONUP}) {
    ASSERT_GT(::GetMessageW(&event, nullptr, WM_MOUSEFIRST, WM_MOUSELAST), 0);
    EXPECT_EQ(event.message, expected);
    EXPECT_EQ(event.wParam, expected == WM_LBUTTONUP ? 0u : MK_LBUTTON);
    EXPECT_EQ(event.lParam, expected == WM_LBUTTONDOWN ? 1
                            : expected == WM_MOUSEMOVE ? 2
                                                       : 3);
    // This fake submission never completes. Mouse delivery remains independent
    // of the old edit session, including when the TSF context is disconnected.
    EXPECT_EQ(mouse_submissions, 1);
  }
}

}  // namespace
}  // namespace mozc::win32::tsf
