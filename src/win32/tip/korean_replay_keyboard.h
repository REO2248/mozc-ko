// Copyright 2026, mozc-ko contributors.
// SPDX-License-Identifier: BSD-3-Clause

#ifndef MOZC_WIN32_TIP_KOREAN_REPLAY_KEYBOARD_H_
#define MOZC_WIN32_TIP_KOREAN_REPLAY_KEYBOARD_H_

#include <windows.h>

#include <array>

namespace mozc::win32::tsf {

// TranslateMessage and the host read the message queue's keyboard state.
// Apply the original modifiers only while the replayed message is processed.
class KoreanReplayKeyboard {
 public:
  using State = std::array<BYTE, 256>;

  bool Apply(const State& original) {
    if (active_ || !::GetKeyboardState(saved_.data())) {
      return false;
    }
    applied_ = saved_;
    for (int key : kKeys) {
      applied_[key] = original[key];
    }
    active_ = !!::SetKeyboardState(applied_.data());
    return active_;
  }

  void Restore(const MSG* next = nullptr) {
    if (!active_) {
      return;
    }
    State current;
    if (!::GetKeyboardState(current.data())) {
      return;
    }
    const UINT changed =
        next && (next->message == WM_KEYDOWN ||
                 next->message == WM_SYSKEYDOWN || next->message == WM_KEYUP ||
                 next->message == WM_SYSKEYUP)
            ? LOWORD(next->wParam)
            : 0;
    for (UINT key : kKeys) {
      if (KeyGroup(key) != KeyGroup(changed) && current[key] == applied_[key]) {
        current[key] = saved_[key];
      }
    }
    active_ = !::SetKeyboardState(current.data());
  }

 private:
  static UINT KeyGroup(UINT key) {
    switch (key) {
      case VK_LCONTROL:
      case VK_RCONTROL:
        return VK_CONTROL;
      case VK_LSHIFT:
      case VK_RSHIFT:
        return VK_SHIFT;
      case VK_LMENU:
      case VK_RMENU:
        return VK_MENU;
      default:
        return key;
    }
  }

  static constexpr int kKeys[] = {
      VK_CONTROL, VK_LCONTROL, VK_RCONTROL, VK_SHIFT,  VK_LSHIFT,
      VK_RSHIFT,  VK_MENU,     VK_LMENU,    VK_RMENU,  VK_LWIN,
      VK_RWIN,    VK_CAPITAL,  VK_NUMLOCK,  VK_SCROLL,
  };
  State saved_{};
  State applied_{};
  bool active_ = false;
};

}  // namespace mozc::win32::tsf

#endif  // MOZC_WIN32_TIP_KOREAN_REPLAY_KEYBOARD_H_
