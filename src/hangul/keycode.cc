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

#include "hangul/keycode.h"

#include <cstdint>
#include <iterator>
#include <optional>
#include <string>
#include <string_view>

#include "absl/strings/match.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/strip.h"

namespace mozc::hangul {
namespace {

struct KeyInfo {
  std::string_view code;
  uint16_t scan;  // set-1 scan code; 0xE0xx for extended keys
  char normal;    // US QWERTY, 0 if none
  char shifted;
};

// Writing-system keys of the UI Events code spec, plus the IME keys of JIS
// and Korean keyboards. Scan codes follow the spec's Windows column.
constexpr KeyInfo kKeys[] = {
    {"Backquote", 0x29, '`', '~'},    {"Digit1", 0x02, '1', '!'},
    {"Digit2", 0x03, '2', '@'},       {"Digit3", 0x04, '3', '#'},
    {"Digit4", 0x05, '4', '$'},       {"Digit5", 0x06, '5', '%'},
    {"Digit6", 0x07, '6', '^'},       {"Digit7", 0x08, '7', '&'},
    {"Digit8", 0x09, '8', '*'},       {"Digit9", 0x0A, '9', '('},
    {"Digit0", 0x0B, '0', ')'},       {"Minus", 0x0C, '-', '_'},
    {"Equal", 0x0D, '=', '+'},        {"IntlYen", 0x7D, 0, 0},
    {"KeyQ", 0x10, 'q', 'Q'},         {"KeyW", 0x11, 'w', 'W'},
    {"KeyE", 0x12, 'e', 'E'},         {"KeyR", 0x13, 'r', 'R'},
    {"KeyT", 0x14, 't', 'T'},         {"KeyY", 0x15, 'y', 'Y'},
    {"KeyU", 0x16, 'u', 'U'},         {"KeyI", 0x17, 'i', 'I'},
    {"KeyO", 0x18, 'o', 'O'},         {"KeyP", 0x19, 'p', 'P'},
    {"BracketLeft", 0x1A, '[', '{'},  {"BracketRight", 0x1B, ']', '}'},
    {"Backslash", 0x2B, '\\', '|'},   {"KeyA", 0x1E, 'a', 'A'},
    {"KeyS", 0x1F, 's', 'S'},         {"KeyD", 0x20, 'd', 'D'},
    {"KeyF", 0x21, 'f', 'F'},         {"KeyG", 0x22, 'g', 'G'},
    {"KeyH", 0x23, 'h', 'H'},         {"KeyJ", 0x24, 'j', 'J'},
    {"KeyK", 0x25, 'k', 'K'},         {"KeyL", 0x26, 'l', 'L'},
    {"Semicolon", 0x27, ';', ':'},    {"Quote", 0x28, '\'', '"'},
    {"IntlBackslash", 0x56, 0, 0},    {"KeyZ", 0x2C, 'z', 'Z'},
    {"KeyX", 0x2D, 'x', 'X'},         {"KeyC", 0x2E, 'c', 'C'},
    {"KeyV", 0x2F, 'v', 'V'},         {"KeyB", 0x30, 'b', 'B'},
    {"KeyN", 0x31, 'n', 'N'},         {"KeyM", 0x32, 'm', 'M'},
    {"Comma", 0x33, ',', '<'},        {"Period", 0x34, '.', '>'},
    {"Slash", 0x35, '/', '?'},        {"IntlRo", 0x73, 0, 0},
    {"Space", 0x39, ' ', ' '},
    {"Numpad0", 0x52, 0, 0},        {"Numpad1", 0x4F, 0, 0},
    {"Numpad2", 0x50, 0, 0},        {"Numpad3", 0x51, 0, 0},
    {"Numpad4", 0x4B, 0, 0},        {"Numpad5", 0x4C, 0, 0},
    {"Numpad6", 0x4D, 0, 0},        {"Numpad7", 0x47, 0, 0},
    {"Numpad8", 0x48, 0, 0},        {"Numpad9", 0x49, 0, 0},
    {"NumpadDecimal", 0x53, 0, 0},  {"NumpadAdd", 0x4E, 0, 0},
    {"NumpadSubtract", 0x4A, 0, 0}, {"NumpadMultiply", 0x37, 0, 0},
    {"NumpadDivide", 0xE035, 0, 0}, {"NumpadEnter", 0xE01C, 0, 0},
    {"NumpadEqual", 0x59, 0, 0},    {"NumpadComma", 0x7E, 0, 0},
    // IME keys (the host normally handles these itself).
    {"KanaMode", 0x70, 0, 0},         {"Convert", 0x79, 0, 0},
    {"NonConvert", 0x7B, 0, 0},       {"Lang1", 0x72, 0, 0},  // 한/영
    {"Lang2", 0x71, 0, 0},                                    // 한자
    {"Lang1", 0xE0F2, 0, 0},          {"Lang2", 0xE0F1, 0, 0},
};

}  // namespace

int CodeIndex(std::string_view code) {
  for (int i = 0; i < static_cast<int>(std::size(kKeys)); ++i) {
    if (kKeys[i].code == code) return i;
  }
  return -1;
}

std::optional<KeyStroke> ParseKeyName(std::string_view name) {
  KeyStroke key;
  while (true) {
    if (absl::ConsumePrefix(&name, "Shift+")) {
      key.modifiers |= kShift;
    } else if (absl::ConsumePrefix(&name, "AltGr+")) {
      key.modifiers |= kAltGr;
    } else {
      break;
    }
  }
  const int i = CodeIndex(name);
  if (i < 0) return std::nullopt;
  key.code = kKeys[i].code;
  return key;
}

std::string KeyName(const KeyStroke& key) {
  return absl::StrCat((key.modifiers & kAltGr) ? "AltGr+" : "",
                      (key.modifiers & kShift) ? "Shift+" : "", key.code);
}

std::string_view CodeFromWindowsScanCode(uint16_t scan_code, bool extended) {
  const uint16_t full = extended ? (0xE000 | scan_code) : scan_code;
  for (const KeyInfo& k : kKeys) {
    if (k.scan == full) return k.code;
  }
  return "";
}

std::optional<KeyStroke> FromUsChar(char32_t c) {
  for (const KeyInfo& k : kKeys) {
    if (k.normal != 0 && static_cast<char32_t>(k.normal) == c) {
      return KeyStroke{k.code, 0};
    }
    if (k.shifted != 0 && static_cast<char32_t>(k.shifted) == c &&
        k.code != "Space") {
      return KeyStroke{k.code, kShift};
    }
  }
  return std::nullopt;
}

std::optional<char32_t> UsChar(const KeyStroke& key) {
  const int i = CodeIndex(key.code);
  if (i < 0 || key.modifiers & kAltGr) return std::nullopt;
  const char c = (key.modifiers & kShift) ? kKeys[i].shifted : kKeys[i].normal;
  if (c == 0) return std::nullopt;
  return static_cast<char32_t>(c);
}

}  // namespace mozc::hangul
