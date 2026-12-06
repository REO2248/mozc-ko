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

// The Hangul composition engine: keys in, {commit, preedit} out. No OS or
// Mozc types; one Engine per input context.
//
// State is one syllable under composition with an L, V and T slot. Each slot
// keeps the jamo entered into it (with the slot value after each one), so a
// final can give its last jamo to the next syllable (도깨비불) and
// Backspace can return to any earlier uncommitted state exactly. Slots accept
// any conjoining jamo, including old Hangul ones.

#ifndef MOZC_HANGUL_ENGINE_H_
#define MOZC_HANGUL_ENGINE_H_

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

#include "hangul/condition.h"
#include "hangul/jamo.h"
#include "hangul/keycode.h"
#include "hangul/layout.h"

namespace mozc::hangul {

struct Result {
  // Text to insert into the document, before the preedit. UTF-8.
  std::string commit;
  // The whole preedit after this event (replaces the previous one). UTF-8.
  std::string preedit;
  // false: the engine did not use the key. The host inserts `commit` and
  // then handles the key itself (types it, deletes a character, ...).
  bool consumed = true;
};

class Engine {
 public:
  // `user_options` override the layout's default options (fields set there
  // win).
  explicit Engine(std::shared_ptr<const CompiledLayout> layout,
                  const Options& user_options = Options());

  // Replaces the user settings; takes effect from the next event and keeps
  // the composition.
  void SetOptions(const Options& user_options);
  // Layout defaults merged with the user settings.
  const Options& options() const { return options_; }

  // A physical key (KeyboardEvent.code + modifiers). Caps Lock, Ctrl/Alt
  // shortcuts and IME keys are the host's business.
  Result ProcessKey(const KeyStroke& key);
  // Undoes the last keystroke of the current syllable. Not consumed when
  // nothing is being composed.
  Result Backspace();
  // Drops the whole syllable under composition (Gulja-style delete).
  Result DeleteSyllable();
  // Commits whatever is being composed.
  Result Flush();
  // Drops the composition without committing.
  void Reset();

  struct JamoState {
    char32_t initial = 0;
    char32_t medial = 0;
    char32_t final = 0;
  };

  std::string Preedit() const;
  std::string CommitPreedit() const;
  // Role-preserving conjoining jamo slot values for the syllable under
  // composition. Surface preedit text alone cannot represent these roles.
  JamoState jamo_state() const;
  bool IsComposing() const { return !cur_.empty(); }
  const CompiledLayout& layout() const { return *layout_; }

 private:
  struct KeyOrigin {
    uint32_t key;
    bool is_repeat;
  };
  struct Part {
    char32_t jamo = 0;         // as entered
    char32_t value_after = 0;  // slot value once this part was added
    // The same key's jamo in the other role: the L form of a final (so it
    // can move to the next syllable) or the T form of an initial. 0: none.
    char32_t alt = 0;
    int seq;  // entry order within this syllable
    KeyOrigin origin;
  };
  struct Slot {
    std::vector<Part> parts;
    char32_t value() const { return parts.empty() ? 0 : parts.back().value_after; }
  };
  struct Syllable {
    Slot slot[3];
    char32_t tone_mark = 0;
    bool empty() const;
    int part_count() const;
    Role last() const;  // slot of the most recent part
    ConditionInput AsInput() const;
  };

  bool TryPlace(Syllable* s, Role role, char32_t jamo, char32_t alt,
                KeyOrigin origin);
  bool TryNonChoseongCombine(const JamoSpec& spec, KeyOrigin origin);
  bool TryMoveFinal(char32_t vowel, KeyOrigin origin, std::string* commit);
  void ApplyJamo(const JamoSpec& spec, KeyOrigin origin, std::string* commit);
  void StartNew(Role role, char32_t jamo, char32_t alt, KeyOrigin origin,
                std::string* commit);
  std::string Render(const Syllable& s, bool committing) const;
  static Syllable WithoutLatest(const Syllable& s);
  void RebuildHistory();

  std::shared_ptr<const CompiledLayout> layout_;
  Options options_;
  Syllable cur_;
  // States before each keystroke of the current syllable, oldest first.
  std::vector<Syllable> history_;
};

}  // namespace mozc::hangul

#endif  // MOZC_HANGUL_ENGINE_H_
