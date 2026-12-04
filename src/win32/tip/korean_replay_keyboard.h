// Copyright 2026, mozc-ko contributors.
// SPDX-License-Identifier: BSD-3-Clause

#ifndef MOZC_WIN32_TIP_KOREAN_REPLAY_KEYBOARD_H_
#define MOZC_WIN32_TIP_KOREAN_REPLAY_KEYBOARD_H_

#include <windows.h>

#include <array>

namespace mozc::win32::tsf {

// Observe the start of a mouse action without participating in delivery.
// Windows owns the order of button, move and capture messages.
template <typename Submit>
void ObserveKoreanClick(const MSG& message, Submit submit) {
  switch (message.message) {
    case WM_LBUTTONDOWN:
    case WM_RBUTTONDOWN:
    case WM_MBUTTONDOWN:
    case WM_XBUTTONDOWN:
    case WM_LBUTTONDBLCLK:
    case WM_RBUTTONDBLCLK:
    case WM_MBUTTONDBLCLK:
    case WM_XBUTTONDBLCLK:
    case WM_NCLBUTTONDOWN:
    case WM_NCRBUTTONDOWN:
    case WM_NCMBUTTONDOWN:
    case WM_NCXBUTTONDOWN:
    case WM_NCLBUTTONDBLCLK:
    case WM_NCRBUTTONDBLCLK:
    case WM_NCMBUTTONDBLCLK:
    case WM_NCXBUTTONDBLCLK:
      submit();
      break;
    default:
      break;
  }
}

// A commit-only store hands its text to an IMM32 host (through CUAS) as
// messages that are queued after the key handler returns. A key replayed to the
// host must queue behind them, or it acts on text that has not landed yet
// (Left moves before the syllable, Tab precedes it, Enter is absorbed).
// The replay carrier is therefore re-posted this many times before the key is
// delivered.
inline constexpr int kKoreanReplayFenceTurns = 2;

// Returns true once the carrier has waited out the fence. Each call that
// returns false counts one queue turn; the caller re-posts the carrier.
inline bool KoreanReplayFenceElapsed(int& turns) {
  if (turns >= kKoreanReplayFenceTurns) {
    return true;
  }
  ++turns;
  return false;
}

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
