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

#include "hangul/engine.h"

#include <algorithm>
#include <cstddef>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "hangul/condition.h"
#include "hangul/jamo.h"
#include "hangul/keycode.h"
#include "hangul/layout.h"

namespace mozc::hangul {
namespace {

constexpr int kL = static_cast<int>(Role::kL);
constexpr int kV = static_cast<int>(Role::kV);
constexpr int kT = static_cast<int>(Role::kT);
constexpr std::size_t kMaxSyllableStrokes = 32;

}  // namespace

bool Engine::Syllable::empty() const { return part_count() == 0; }

int Engine::Syllable::part_count() const {
  return static_cast<int>(slot[kL].parts.size() + slot[kV].parts.size() +
                          slot[kT].parts.size());
}

Role Engine::Syllable::last() const {
  Role role = Role::kNone;
  int seq = -1;
  for (int i = 0; i < 3; ++i) {
    if (!slot[i].parts.empty() && slot[i].parts.back().seq > seq) {
      seq = slot[i].parts.back().seq;
      role = static_cast<Role>(i);
    }
  }
  return role;
}

ConditionInput Engine::Syllable::AsInput() const {
  ConditionInput in;
  for (int i = 0; i < 3; ++i) in.slot[i] = slot[i].value();
  in.final_combined = slot[kT].parts.size() > 1;
  in.last = last();
  if (in.last != Role::kNone) {
    const KeyOrigin& origin =
        slot[static_cast<int>(in.last)].parts.back().origin;
    in.last_key = origin.key;
    in.last_repeat = origin.is_repeat;
  }
  return in;
}

Engine::Engine(std::shared_ptr<const CompiledLayout> layout,
               const Options& user_options)
    : layout_(std::move(layout)) {
  SetOptions(user_options);
}

void Engine::SetOptions(const Options& user_options) {
  options_ = layout_->options;
  options_.MergeFrom(user_options);
}

std::string Engine::Render(const Syllable& s, bool committing) const {
  const char32_t l = s.slot[kL].value();
  const char32_t v = s.slot[kV].value();
  const char32_t t = s.slot[kT].value();
  const bool has_initial = l != 0 && l != kLFiller;
  const bool has_medial = v != 0 && v != kVFiller;
  if (committing && !has_medial) {
    // KS X 1026-1 §§4.6, 5.1: flush L+T as two role-preserving
    // standalone letters. Keep L+Vf+T in preedit for FILL and undo.
    if (has_initial && t != 0) {
      return ToUtf8(std::u32string{l, kVFiller, kLFiller, kVFiller, t});
    }
    if (!has_initial && t == 0) return "";
  }
  const int filled = (l != 0) + (v != 0) + (t != 0);
  if (filled == 0) return "";
  std::u32string out;
  if (l != 0 && v != 0) {
    if (const std::optional<char32_t> syl = ComposeSyllable(l, v, t)) {
      out.push_back(*syl);
    }
  }
  const auto commit_policy = options_.commit_isolated_jamo();
  const auto isolated_policy =
      committing && commit_policy != Options::ISOLATED_JAMO_UNSPECIFIED
          ? commit_policy
          : options_.isolated_jamo();
  if (filled == 1 && s.tone_mark == 0 &&
      isolated_policy != Options::CONJOINING) {
    if (const char32_t c = ToCompat(l | v | t); c != 0) {
      out.push_back(c);
    }
  }
  // Conjoining jamo, with fillers for missing L / V (Unicode §3.12, KS X
  // 1026-1 §5).
  if (out.empty()) {
    out.push_back(l != 0 ? l : kLFiller);
    out.push_back(v != 0 ? v : kVFiller);
    if (t != 0) out.push_back(t);
  }
  if (s.tone_mark != 0) out.push_back(s.tone_mark);
  return ToUtf8(out);
}

std::string Engine::Preedit() const { return Render(cur_, false); }

Engine::JamoState Engine::jamo_state() const {
  return {cur_.slot[kL].value(), cur_.slot[kV].value(), cur_.slot[kT].value()};
}

std::string Engine::CommitPreedit() const { return Render(cur_, true); }

bool Engine::TryPlace(Syllable* s, Role role, char32_t jamo, char32_t alt,
                      KeyOrigin origin) {
  Slot& slot = s->slot[static_cast<int>(role)];
  if (!slot.parts.empty()) {
    // Combine only with the jamo typed just before (ㄹ,ㄱ -> ㄺ but not
    // ㄹ,ㅏ,ㄱ).
    if (s->last() != role) return false;
    const auto it = layout_->combine.find({slot.value(), jamo});
    if (it == layout_->combine.end()) return false;
    ConditionInput in = s->AsInput();
    in.repeat = origin.is_repeat;
    for (const CombineRule& rule : it->second) {
      if (rule.group == Combine::TENSE_BY_DOUBLE_STROKE &&
          (in.repeat || in.last_repeat)) {
        continue;
      }
      if (RuleActive(rule, options_) && rule.when.Eval(in)) {
        slot.parts.push_back({jamo, rule.result, alt, s->part_count(), origin});
        return true;
      }
    }
    return false;
  }
  if (options_.order() != Options::FILL) {
    for (int r = static_cast<int>(role) + 1; r < 3; ++r) {
      if (!s->slot[r].parts.empty()) return false;
    }
  }
  slot.parts.push_back({jamo, jamo, alt, s->part_count(), origin});
  return true;
}

void Engine::StartNew(Role role, char32_t jamo, char32_t alt, KeyOrigin origin,
                      std::string* commit) {
  *commit += Render(cur_, true);
  cur_ = Syllable();
  TryPlace(&cur_, role, jamo, alt, origin);  // always fits an empty syllable
  history_.clear();
  history_.emplace_back();  // Undo the new syllable, even after a silent flush.
}

bool Engine::TryNonChoseongCombine(const JamoSpec& spec, KeyOrigin origin) {
  // Only a lone initial typed with one shared-consonant key can turn into a
  // final, and only if the two finals combine (ㄱ ㅅ -> ㄳ).
  const Slot& l = cur_.slot[kL];
  if (!options_.non_choseong_combine() || spec.final == 0 ||
      l.parts.size() != 1 || l.parts[0].alt == 0 ||
      !cur_.slot[kV].parts.empty() || !cur_.slot[kT].parts.empty()) {
    return false;
  }
  Syllable t_only;
  TryPlace(&t_only, Role::kT, l.parts[0].alt, l.parts[0].jamo,
           l.parts[0].origin);
  if (!TryPlace(&t_only, Role::kT, spec.final, spec.initial, origin))
    return false;
  cur_ = t_only;
  return true;
}

bool Engine::TryMoveFinal(char32_t vowel, KeyOrigin origin,
                          std::string* commit) {
  Slot& t = cur_.slot[kT];
  if (t.parts.empty() || cur_.last() != Role::kT) return false;
  const Part last = t.parts.back();
  char32_t move = 0;
  if (last.alt != 0) {
    move = last.alt;
    t.parts.pop_back();
  } else if (const auto it = layout_->split.find(last.jamo);
             it != layout_->split.end() && t.parts.size() == 1) {
    move = it->second.move;
    t.parts.back() = {it->second.keep, it->second.keep, 0, last.seq,
                      last.origin};
  } else {
    return false;
  }
  *commit += Render(cur_, true);
  cur_ = Syllable();
  TryPlace(&cur_, Role::kL, move, 0, last.origin);
  TryPlace(&cur_, Role::kV, vowel, 0, origin);
  RebuildHistory();
  return true;
}

void Engine::ApplyJamo(const JamoSpec& spec, KeyOrigin origin,
                       std::string* commit) {
  if (spec.either) {
    // A shared consonant is a final once the syllable has L and V, else an
    // initial.
    const bool has_l = !cur_.slot[kL].parts.empty();
    const bool has_v = !cur_.slot[kV].parts.empty();
    const bool as_final =
        has_v && (has_l || options_.lone_vowel_takes_final()) &&
        spec.final != 0;
    const bool as_initial =
        !as_final && spec.initial != 0 &&
        (!has_v || (options_.order() == Options::FILL && !has_l));
    if (as_final && TryPlace(&cur_, Role::kT, spec.final, spec.initial, origin))
      return;
    if (as_initial &&
        TryPlace(&cur_, Role::kL, spec.initial, spec.final, origin)) {
      return;
    }
    if (TryNonChoseongCombine(spec, origin)) return;
    if (spec.initial != 0) {
      StartNew(Role::kL, spec.initial, spec.final, origin, commit);
    } else {
      StartNew(Role::kT, spec.final, 0, origin, commit);
    }
    return;
  }
  if (TryPlace(&cur_, spec.role, spec.jamo, 0, origin)) return;
  if (spec.role == Role::kV && options_.move_final() &&
      TryMoveFinal(spec.jamo, origin, commit)) {
    return;
  }
  StartNew(spec.role, spec.jamo, 0, origin, commit);
}

Engine::Syllable Engine::WithoutLatest(const Syllable& s) {
  Syllable out = s;
  const Role last = s.last();
  if (last != Role::kNone) out.slot[static_cast<int>(last)].parts.pop_back();
  return out;
}

void Engine::RebuildHistory() {
  // After a commit the new syllable did not come from keystrokes on an empty
  // state, so derive its undo steps by removing jamo newest first.
  history_.clear();
  for (Syllable s = cur_; !s.empty();) {
    s = WithoutLatest(s);
    history_.push_back(s);
  }
  std::reverse(history_.begin(), history_.end());
}

Result Engine::ProcessKey(const KeyStroke& key) {
  Result result;
  const KeyOutput* out = nullptr;
  const int code = CodeIndex(key.code);
  const KeyOrigin origin{PackKey(code, key.modifiers), key.is_repeat};
  if (const auto it = layout_->keys.find(origin.key);
      code >= 0 && it != layout_->keys.end()) {
    ConditionInput in = cur_.AsInput();
    in.repeat = origin.is_repeat;
    for (const KeyOutput& o : it->second) {
      if (o.when.Eval(in)) {
        out = &o;
        break;
      }
    }
  }
  if (out == nullptr) {
    result = Flush();
    result.consumed = false;
    return result;
  }
  const bool history_full = history_.size() >= kMaxSyllableStrokes;
  if (out->tone_mark != 0) {
    const char32_t l = cur_.slot[kL].value();
    const char32_t v = cur_.slot[kV].value();
    const bool has_initial_or_final =
        (l != 0 && l != kLFiller) || cur_.slot[kT].value() != 0;
    // KS X 1026-1 §5.4 attaches bangjeom to a syllable block. A
    // standalone letter (§5.1) or a filler alone has no syllable tone.
    if (v == 0 || v == kVFiller || !has_initial_or_final) {
      result.consumed = false;
      result.preedit = Preedit();
      return result;
    }
    if (!history_full) history_.push_back(cur_);
    cur_.tone_mark = out->tone_mark;
    // The mark belongs to this syllable even when its undo history is full.
    if (history_full) return Flush();
    result.preedit = Preedit();
    return result;
  }
  if (out->is_text) {
    result = Flush();
    result.commit += out->text;
    return result;
  }
  // Bound undo snapshots and per-syllable order indices even for cycles in
  // the combination graph. Keep the complete older syllable in the commit.
  if (cur_.tone_mark != 0 || history_full) {
    result = Flush();
  }
  history_.push_back(cur_);
  ApplyJamo(out->jamo, origin, &result.commit);
  result.preedit = Preedit();
  return result;
}

Result Engine::Backspace() {
  Result result;
  if (cur_.empty()) {
    result.consumed = false;
    return result;
  }
  if (options_.backspace_by_syllable()) return DeleteSyllable();
  if (history_.empty()) {  // A composing syllable normally has undo history.
    cur_ = WithoutLatest(cur_);
  } else {
    cur_ = history_.back();
    history_.pop_back();
  }
  result.preedit = Preedit();
  return result;
}

Result Engine::DeleteSyllable() {
  Result result;
  result.consumed = !cur_.empty();
  Reset();
  return result;
}

Result Engine::Flush() {
  Result result;
  result.commit = CommitPreedit();
  Reset();
  return result;
}

void Engine::Reset() {
  cur_ = Syllable();
  history_.clear();
}

}  // namespace mozc::hangul
