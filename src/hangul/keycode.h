// Copyright 2026, mozc-ko contributors.
// All rights reserved.
//
// Redistribution and use in source and binary forms, with or without
// modification, are permitted provided that the following conditions are
// met:
//
//     * Redistributions of source code must retain the above copyright
// notice, this list of conditions and the following disclaimer.
//     * Redistributions in binary form must reproduce the above
// copyright notice, this list of conditions and the following disclaimer
// in the documentation and/or other materials provided with the
// distribution.
//     * Neither the name of the copyright holders nor the names of its
// contributors may be used to endorse or promote products derived from
// this software without specific prior written permission.
//
// THIS SOFTWARE IS PROVIDED BY THE COPYRIGHT HOLDERS AND CONTRIBUTORS
// "AS IS" AND ANY EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT
// LIMITED TO, THE IMPLIED WARRANTIES OF MERCHANTABILITY AND FITNESS FOR
// A PARTICULAR PURPOSE ARE DISCLAIMED. IN NO EVENT SHALL THE COPYRIGHT
// OWNER OR CONTRIBUTORS BE LIABLE FOR ANY DIRECT, INDIRECT, INCIDENTAL,
// SPECIAL, EXEMPLARY, OR CONSEQUENTIAL DAMAGES (INCLUDING, BUT NOT
// LIMITED TO, PROCUREMENT OF SUBSTITUTE GOODS OR SERVICES; LOSS OF USE,
// DATA, OR PROFITS; OR BUSINESS INTERRUPTION) HOWEVER CAUSED AND ON ANY
// THEORY OF LIABILITY, WHETHER IN CONTRACT, STRICT LIABILITY, OR TORT
// (INCLUDING NEGLIGENCE OR OTHERWISE) ARISING IN ANY WAY OUT OF THE USE
// OF THIS SOFTWARE, EVEN IF ADVISED OF THE POSSIBILITY OF SUCH DAMAGE.

// Physical keys, named by W3C UI Events KeyboardEvent.code ("KeyQ",
// "Digit1", "Semicolon", "IntlRo", ...), plus modifiers. Layouts are keyed
// by position, so the same layout works on any OS keyboard setting
// (US, JIS, ...). Also: Windows scan code -> code, and the US QWERTY legend
// used as a shorthand in test cases.

#ifndef MOZC_HANGUL_KEYCODE_H_
#define MOZC_HANGUL_KEYCODE_H_

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>

namespace mozc::hangul {

inline constexpr uint8_t kShift = 1;
inline constexpr uint8_t kAltGr = 2;

struct KeyStroke {
  std::string_view code;  // KeyboardEvent.code; "" for keys we do not know
  uint8_t modifiers = 0;  // kShift | kAltGr
  bool is_repeat = false;  // Host reports an auto-repeated keydown.
};

// Index of a supported code name, or -1.
int CodeIndex(std::string_view code);

// Shared representation for key mappings and keystroke provenance.
inline uint32_t PackKey(int code_index, uint8_t modifiers) {
  return static_cast<uint32_t>(code_index) << 8 | modifiers;
}

// "KeyQ", "Shift+KeyQ", "AltGr+Shift+Digit1" -> KeyStroke. The returned
// code points into a static table.
std::optional<KeyStroke> ParseKeyName(std::string_view name);
std::string KeyName(const KeyStroke& key);

// Windows keyboard scan code (set 1, as in KBDLLHOOKSTRUCT / lParam bits
// 16-23) and its extended (E0) flag -> code, or "" if not a key the engine
// handles (navigation, function keys, ...). The host decides how to route
// non-extended numpad keys when Num Lock is off.
std::string_view CodeFromWindowsScanCode(uint16_t scan_code, bool extended);

// US QWERTY legend: 'q' -> KeyQ, 'Q' -> Shift+KeyQ, ' ' -> Space.
std::optional<KeyStroke> FromUsChar(char32_t c);
// The character the key types on US QWERTY, or nullopt (e.g. IntlRo).
std::optional<char32_t> UsChar(const KeyStroke& key);

}  // namespace mozc::hangul

#endif  // MOZC_HANGUL_KEYCODE_H_
