// Copyright 2026, mozc-ko contributors.
// SPDX-License-Identifier: BSD-3-Clause

#include "ko_typo/edits.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <iterator>
#include <optional>
#include <span>
#include <string_view>
#include <tuple>
#include <utility>
#include <vector>

#include "hangul/keycode.h"
#include "hangul/layout.h"
#include "ko_typo/keyboard_geometry.h"
#include "ko_typo/replay.h"

namespace mozc::ko_typo::internal {
namespace {

using hangul::KeyStroke;

// Coordinates in quarter-key units. The number row starts at Backquote.
struct Position {
  std::string_view code;
  int x;
  int row;
};

std::optional<Position> OnKeyboard(Position pos, KeyboardGeometry geometry) {
  if (pos.code == "IntlBackslash" && geometry != KeyboardGeometry::kIso) {
    return std::nullopt;
  }
  if ((pos.code == "IntlYen" || pos.code == "IntlRo") &&
      geometry != KeyboardGeometry::kJis) {
    return std::nullopt;
  }
  if (pos.code == "Backquote" && geometry == KeyboardGeometry::kJis) {
    return std::nullopt;  // Half-width/full-width mode key.
  }
  if (pos.code == "Backslash" && geometry != KeyboardGeometry::kAnsi) {
    pos = {"Backslash", 51, 2};
  }
  return pos;
}

constexpr Position kKeyboard[] = {
    {"Backquote", 0, 0},    {"Digit1", 4, 0},        {"Digit2", 8, 0},
    {"Digit3", 12, 0},      {"Digit4", 16, 0},       {"Digit5", 20, 0},
    {"Digit6", 24, 0},      {"Digit7", 28, 0},       {"Digit8", 32, 0},
    {"Digit9", 36, 0},      {"Digit0", 40, 0},       {"Minus", 44, 0},
    {"Equal", 48, 0},       {"IntlYen", 52, 0},      {"KeyQ", 6, 1},
    {"KeyW", 10, 1},        {"KeyE", 14, 1},         {"KeyR", 18, 1},
    {"KeyT", 22, 1},        {"KeyY", 26, 1},         {"KeyU", 30, 1},
    {"KeyI", 34, 1},        {"KeyO", 38, 1},         {"KeyP", 42, 1},
    {"BracketLeft", 46, 1}, {"BracketRight", 50, 1}, {"Backslash", 54, 1},
    {"KeyA", 7, 2},         {"KeyS", 11, 2},         {"KeyD", 15, 2},
    {"KeyF", 19, 2},        {"KeyG", 23, 2},         {"KeyH", 27, 2},
    {"KeyJ", 31, 2},        {"KeyK", 35, 2},         {"KeyL", 39, 2},
    {"Semicolon", 43, 2},   {"Quote", 47, 2},        {"IntlBackslash", 5, 3},
    {"KeyZ", 9, 3},         {"KeyX", 13, 3},         {"KeyC", 17, 3},
    {"KeyV", 21, 3},        {"KeyB", 25, 3},         {"KeyN", 29, 3},
    {"KeyM", 33, 3},        {"Comma", 37, 3},        {"Period", 41, 3},
    {"Slash", 45, 3},       {"IntlRo", 49, 3},
};

bool Adjacent(const Position& a, const Position& b) {
  const int dx = std::abs(a.x - b.x);
  const int dy = std::abs(a.row - b.row);
  return (dy == 0 && dx == 4) || (dy == 1 && dx <= 3);
}

uint32_t Id(KeyStroke key) {
  return hangul::PackKey(hangul::CodeIndex(key.code), key.modifiers);
}

bool Same(KeyStroke a, KeyStroke b) {
  return a.code == b.code && a.modifiers == b.modifiers &&
         a.is_repeat == b.is_repeat;
}

bool HasOnlyConstantConditions(const hangul::CompiledLayout& layout) {
  const auto constant = [](const auto& binding) {
    return binding.when.constant().has_value();
  };
  return std::ranges::all_of(layout.keys, [&](const auto& entry) {
           return std::ranges::all_of(entry.second, constant);
         }) &&
         std::ranges::all_of(layout.combine, [&](const auto& entry) {
           return std::ranges::all_of(entry.second, constant);
         });
}

bool SameJamoBinding(const hangul::CompiledLayout& layout, uint32_t a,
                     uint32_t b) {
  const auto lookup = [&](uint32_t key) -> const hangul::KeyOutput* {
    const auto it = layout.keys.find(key);
    if (it == layout.keys.end() || it->second.size() != 1) return nullptr;
    const auto& output = it->second.front();
    return !output.is_text && output.when.constant().value_or(false) ? &output
                                                                    : nullptr;
  };
  const auto x = lookup(a);
  const auto y = lookup(b);
  const auto jamo = [](const hangul::JamoSpec& j) {
    return std::tie(j.either, j.role, j.jamo, j.initial, j.final);
  };
  return x && y && jamo(x->jamo) == jamo(y->jamo);
}

int LetterFinger(KeyStroke key) {
  if (key.code.size() != 4 || !key.code.starts_with("Key") ||
      key.code.back() < 'A' || key.code.back() > 'Z') {
    return -1;
  }
  // ANSI touch-typing fingers, indexed by A–Z, left pinky (0) to right (7).
  constexpr std::array kFingers{0, 3, 2, 2, 2, 3, 3, 4, 5, 4, 5, 6, 4,
                               4, 6, 7, 0, 3, 1, 3, 4, 3, 1, 1, 4, 0};
  return kFingers[key.code.back() - 'A'];
}

}  // namespace

int Cost(Edit edit) {
  constexpr std::array kCosts{4, 6, 5, 4, 3};
  return kCosts[static_cast<size_t>(edit)];
}

int TouchTypingCost(Edit edit, KeyStroke typed, KeyStroke corrected) {
  const int cost = Cost(edit);
  if (edit == Edit::kShift && typed.modifiers == 0 &&
      (typed.code == "KeyR" || typed.code == "KeyE" || typed.code == "KeyQ" ||
       typed.code == "KeyT" || typed.code == "KeyW")) {
    return cost - 2;  // Missed Shift on a two-set tense consonant.
  }
  if (edit != Edit::kSubstitute && edit != Edit::kTranspose) return cost;
  const int a = LetterFinger(typed);
  const int b = LetterFinger(corrected);
  if (a < 0 || b < 0) return cost;
  const bool favored =
      edit == Edit::kSubstitute ? a == b : (a < 4) != (b < 4);
  return favored ? cost - 2 : cost + 2;
}

std::vector<KeyStroke> Neighbors(KeyStroke key, KeyboardGeometry geometry) {
  const auto source = std::ranges::find(kKeyboard, key.code, &Position::code);
  std::vector<KeyStroke> result;
  if (source == std::end(kKeyboard)) return result;
  const auto pos = OnKeyboard(*source, geometry);
  if (!pos) return result;
  for (const Position& candidate : kKeyboard) {
    const auto target = OnKeyboard(candidate, geometry);
    if (target && Adjacent(*pos, *target)) {
      result.push_back({candidate.code, key.modifiers, key.is_repeat});
    }
  }
  return result;
}

KeyboardEdits::KeyboardEdits(const hangul::CompiledLayout& layout,
                             KeyboardGeometry geometry) {
  constexpr uint8_t kModifiers[] = {0, hangul::kShift, hangul::kAltGr,
                                    hangul::kShift | hangul::kAltGr};
  const auto produces_hangul = [&](KeyStroke key) {
    const auto it = layout.keys.find(Id(key));
    return it != layout.keys.end() &&
           std::ranges::any_of(it->second, [](const hangul::KeyOutput& out) {
             return !out.is_text || IsModernWord(out.text);
           });
  };
  // Identical jamo bindings are interchangeable only when later bindings and
  // combination rules cannot observe the previous stroke's identity.
  const bool check_shift_aliases = HasOnlyConstantConditions(layout);
  for (const Position& pos : kKeyboard) {
    if (!OnKeyboard(pos, geometry)) continue;
    writing_keys_.insert(pos.code);
    for (const uint8_t modifiers : kModifiers) {
      const KeyStroke key{pos.code, modifiers};
      KeyStroke shifted = key;
      shifted.modifiers ^= hangul::kShift;
      const bool shift_alias =
          check_shift_aliases && SameJamoBinding(layout, Id(key), Id(shifted));
      if (produces_hangul(key) &&
          !(shift_alias && (key.modifiers & hangul::kShift))) {
        alphabet_.push_back(key);
      }

      for (const KeyStroke neighbor : Neighbors(key, geometry)) {
        if (produces_hangul(neighbor)) {
          substitutions_[Id(key)].push_back(neighbor);
        }
      }

      if (!shift_alias && produces_hangul(shifted)) {
        shifts_.emplace(Id(key), shifted);
      }
    }
  }
}

bool KeyboardEdits::IsWritingKey(KeyStroke key) const {
  return key.code.size() <= std::string_view("IntlBackslash").size() &&
         key.modifiers <= (hangul::kShift | hangul::kAltGr) &&
         writing_keys_.contains(key.code);
}

bool KeyboardEdits::Visit(
    std::span<const KeyStroke> keys,
    absl::FunctionRef<bool(std::span<const KeyStroke>, Edit, size_t)> visit)
    const {
  std::vector<KeyStroke> edited(keys.begin(), keys.end());
  edited.reserve(keys.size() + 1);
  for (size_t i = 0; i <= keys.size(); ++i) {
    const auto emit = [&](Edit edit) { return visit(edited, edit, i); };
    if (i < keys.size()) {
      const KeyStroke key = keys[i];
      const uint32_t id = Id(key);

      if (const auto it = shifts_.find(id); it != shifts_.end()) {
        edited[i] = it->second;
        edited[i].is_repeat = key.is_repeat;
        if (!emit(Edit::kShift)) return false;
      }
      if (const auto it = substitutions_.find(id); it != substitutions_.end()) {
        for (KeyStroke neighbor : it->second) {
          neighbor.is_repeat = key.is_repeat;
          edited[i] = neighbor;
          if (!emit(Edit::kSubstitute)) return false;
        }
      }
      edited[i] = key;

      if (i + 1 < keys.size() && !Same(key, keys[i + 1])) {
        std::swap(edited[i], edited[i + 1]);
        if (!emit(Edit::kTranspose)) return false;
        std::swap(edited[i], edited[i + 1]);
      }
      if (i == 0 || !Same(key, keys[i - 1])) {
        edited.erase(edited.begin() + i);
        if (!edited.empty() && !emit(Edit::kDelete)) return false;
        edited.insert(edited.begin() + i, key);
      }
    }

    edited.insert(edited.begin() + i, KeyStroke{});
    for (const KeyStroke key : alphabet_) {
      if (i > 0 && Same(key, keys[i - 1])) continue;
      edited[i] = key;
      if (!emit(Edit::kInsert)) return false;
    }
    edited.erase(edited.begin() + i);
  }
  return true;
}

}  // namespace mozc::ko_typo::internal
