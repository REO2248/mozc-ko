// Copyright 2026, mozc-ko contributors.
// SPDX-License-Identifier: BSD-3-Clause

#ifndef MOZC_KO_TYPO_KEYBOARD_GEOMETRY_H_
#define MOZC_KO_TYPO_KEYBOARD_GEOMETRY_H_

namespace mozc::ko_typo {

// Physical positions of writing keys, independent of the Hangul keymap.
enum class KeyboardGeometry { kAnsi, kJis, kIso };

}  // namespace mozc::ko_typo

#endif  // MOZC_KO_TYPO_KEYBOARD_GEOMETRY_H_
