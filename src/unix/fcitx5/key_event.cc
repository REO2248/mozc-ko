// Copyright 2026, mozc-ko contributors.
// SPDX-License-Identifier: BSD-3-Clause

#include "unix/fcitx5/key_event.h"

#include <linux/input-event-codes.h>

#include <string_view>

#include "fcitx-utils/key.h"
#include "fcitx-utils/keysym.h"
#include "fcitx/event.h"
#include "hangul/keycode.h"
#include "unix/fcitx5/korean_ipc.pb.h"

namespace mozc::fcitx5ko {

std::string_view PhysicalCode(unsigned int xkb_code) {
  // Both the X11 and Wayland Fcitx frontends expose XKB keycodes.
  if (xkb_code < 8) {
    return {};
  }
  const unsigned int evdev = xkb_code - 8;
  switch (evdev) {
    case KEY_RO:
      return "IntlRo";
    case KEY_YEN:
      return "IntlYen";
    case KEY_KPEQUAL:
      return "NumpadEqual";
    case KEY_KPJPCOMMA:
    case KEY_KPCOMMA:
      return "NumpadComma";
    case KEY_KPSLASH:
      return "NumpadDivide";
    default:
      // The alphanumeric and keypad evdev positions through KPDOT share
      // their values with set 1. KEY_102ND (ISO extra key) also matches.
      if (evdev <= KEY_KPDOT || evdev == KEY_102ND) {
        return hangul::CodeFromWindowsScanCode(evdev, false);
      }
      return {};
  }
}

bool TranslateKey(const fcitx::KeyEvent& event, Key& key) {
  if (event.isRelease()) {
    return false;
  }

  const fcitx::Key raw = event.rawKey();
  const auto states = raw.states();
  using State = fcitx::KeyState;
  const bool shift = states.test(State::Shift);
  const bool ctrl = states.test(State::Ctrl);
  const bool alt = states.test(State::Alt);
  const bool super =
      states.testAny(fcitx::KeyStates(State::Super) | State::Super2 |
                     State::Meta | State::Hyper | State::Hyper2);
  const auto sym = raw.sym();
  key.set_shift(shift);
  key.set_repeat(states.test(State::Repeat));
  if (sym == FcitxKey_Hangul || raw.code() == KEY_HANGEUL + 8) {
    key.set_kind(Key::TOGGLE);
  } else if (sym == FcitxKey_Hangul_Hanja || raw.code() == KEY_HANJA + 8) {
    key.set_kind(Key::HANJA);
  } else if (!ctrl && !shift && !super &&
             (raw.code() == KEY_RIGHTALT + 8 || sym == FcitxKey_Alt_R)) {
    key.set_kind(Key::RIGHT_ALT);
  } else if (!shift && !alt && !super &&
             (sym == FcitxKey_Control_R || raw.code() == KEY_RIGHTCTRL + 8)) {
    key.set_kind(Key::RIGHT_CTRL);
  } else if (raw.isModifier() || sym == FcitxKey_Num_Lock ||
             sym == FcitxKey_Scroll_Lock || sym == FcitxKey_Caps_Lock) {
    return false;
  } else if (sym == FcitxKey_space && shift && !ctrl && !alt && !super) {
    key.set_kind(Key::SHIFT_SPACE);
  } else if (ctrl || alt || super || states.test(State::Mod5)) {
    if (sym == FcitxKey_F12 && ctrl && shift && !alt && !super) {
      key.set_kind(Key::REPAIR);
    }
  } else {
    switch (sym) {
      case FcitxKey_BackSpace:
        key.set_kind(Key::BACKSPACE);
        break;
      case FcitxKey_space:
        key.set_kind(Key::SPACE);
        break;
      case FcitxKey_Return:
      case FcitxKey_KP_Enter:
        key.set_kind(Key::ENTER);
        break;
      case FcitxKey_Escape:
        key.set_action(Key::CANCEL);
        break;
      case FcitxKey_Left:
        key.set_horizontal_arrow(true);
        [[fallthrough]];
      case FcitxKey_Up:
        key.set_action(Key::PREVIOUS);
        break;
      case FcitxKey_Right:
        key.set_horizontal_arrow(true);
        [[fallthrough]];
      case FcitxKey_Down:
        key.set_action(Key::NEXT);
        break;
      case FcitxKey_Page_Up:
        key.set_action(Key::PREVIOUS_PAGE);
        break;
      case FcitxKey_Page_Down:
        key.set_action(Key::NEXT_PAGE);
        break;
      case FcitxKey_Tab:
      case FcitxKey_ISO_Left_Tab:
        key.set_action(Key::TAB);
        break;
      default: {
        if (!shift && sym >= FcitxKey_1 && sym <= FcitxKey_9) {
          key.set_action(Key::SELECT_NUMBER);
          key.set_candidate_number(sym - FcitxKey_1);
        }
        if (!shift && sym >= FcitxKey_KP_1 && sym <= FcitxKey_KP_9) {
          key.set_action(Key::SELECT_NUMBER);
          key.set_candidate_number(sym - FcitxKey_KP_1);
        }
        // Num Lock off: keypad navigation keys are document commands.
        if (sym >= FcitxKey_KP_Home && sym <= FcitxKey_KP_Delete) {
          break;
        }
        std::string_view code = PhysicalCode(raw.code());
        if (raw.code() == 0 && sym >= FcitxKey_space &&
            sym <= FcitxKey_asciitilde) {
          if (const auto stroke = hangul::FromUsChar(sym)) {
            code = stroke->code;
            key.set_shift(shift || (stroke->modifiers & hangul::kShift));
          }
        }
        if (!code.empty()) {
          key.set_kind(Key::PHYSICAL);
          key.set_physical_code(code);
        }
      }
    }
  }
  return true;
}

}  // namespace mozc::fcitx5ko
