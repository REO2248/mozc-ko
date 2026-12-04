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

#include "hangul/layout.h"

#include <algorithm>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/container/flat_hash_set.h"
#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/string_view.h"
#include "google/protobuf/io/tokenizer.h"
#include "google/protobuf/text_format.h"
#include "hangul/condition.h"
#include "hangul/jamo.h"
#include "hangul/keycode.h"
#include "hangul/layout.pb.h"

namespace mozc::hangul {
namespace {

#include "hangul/data/automaton_dubeolsik.inc"
#include "hangul/data/automaton_dubeolsik_old.inc"
#include "hangul/data/automaton_sebeolsik.inc"
#include "hangul/data/automaton_sebeolsik_old.inc"
#include "hangul/data/automaton_shin_sebeolsik.inc"
#include "hangul/data/automaton_sebeolsik_2014.inc"
#include "hangul/data/keymap_dubeolsik.inc"
#include "hangul/data/keymap_dubeolsik_kukgyu.inc"
#include "hangul/data/keymap_dubeolsik_old.inc"
#include "hangul/data/keymap_sebeolsik_390.inc"
#include "hangul/data/keymap_sebeolsik_final.inc"
#include "hangul/data/keymap_sebeolsik_old.inc"
#include "hangul/data/keymap_shin_sebeolsik_p2.inc"
#include "hangul/data/keymap_shin_sebeolsik_2012.inc"
#include "hangul/data/keymap_sebeolsik_2014.inc"

struct Builtin {
  DataKind kind;
  std::string_view id;
  std::string_view text;
};
constexpr Builtin kBuiltins[] = {
    {DataKind::kKeymap, "dubeolsik", kKeymapDubeolsik},
    {DataKind::kKeymap, "dubeolsik-kukgyu", kKeymapDubeolsikKukgyu},
    {DataKind::kKeymap, "sebeolsik-390", kKeymapSebeolsik390},
    {DataKind::kKeymap, "sebeolsik-final", kKeymapSebeolsikFinal},
    {DataKind::kKeymap, "dubeolsik-old", kKeymapDubeolsikOld},
    {DataKind::kKeymap, "sebeolsik-old", kKeymapSebeolsikOld},
    {DataKind::kKeymap, "shin-sebeolsik-p2", kKeymapShinSebeolsikP2},
    {DataKind::kKeymap, "shin-sebeolsik-2012", kKeymapShinSebeolsik2012},
    {DataKind::kKeymap, "sebeolsik-2014", kKeymapSebeolsik2014},
    {DataKind::kAutomaton, "dubeolsik", kAutomatonDubeolsik},
    {DataKind::kAutomaton, "sebeolsik", kAutomatonSebeolsik},
    {DataKind::kAutomaton, "dubeolsik-old", kAutomatonDubeolsikOld},
    {DataKind::kAutomaton, "sebeolsik-old", kAutomatonSebeolsikOld},
    {DataKind::kAutomaton, "shin-sebeolsik", kAutomatonShinSebeolsik},
    {DataKind::kAutomaton, "sebeolsik-2014", kAutomatonSebeolsik2014},
};

std::string_view KindName(DataKind kind) {
  return kind == DataKind::kKeymap ? "keymap" : "automaton";
}

constexpr int kMaxBaseDepth = 16;

class Collector : public google::protobuf::io::ErrorCollector {
 public:
  void RecordError(int line, google::protobuf::io::ColumnNumber column,
                   absl::string_view message) override {
    if (error_.empty()) {
      error_ = absl::StrCat("line ", line + 1, ":", column + 1, ": ", message);
    }
  }
  const std::string& error() const { return error_; }

 private:
  std::string error_;
};

absl::Status Annotate(const absl::Status& s, std::string_view where) {
  return absl::InvalidArgumentError(absl::StrCat(where, ": ", s.message()));
}

absl::StatusOr<char32_t> ParseFixed(std::string_view text, Role want,
                                    std::string_view where) {
  absl::StatusOr<JamoSpec> spec = ParseJamoSpec(text);
  if (!spec.ok()) return Annotate(spec.status(), where);
  if (spec->either || spec->role != want) {
    return absl::InvalidArgumentError(absl::StrCat(
        where, ": \"", text, "\" must be a ", std::string(1, RoleLetter(want)),
        " jamo"));
  }
  return spec->jamo;
}

absl::StatusOr<KeyOutput> CompileOutput(std::string_view when,
                                        const std::string* jamo,
                                        const std::string* text,
                                        std::string_view where) {
  KeyOutput out;
  absl::StatusOr<Condition> c = Condition::Parse(when);
  if (!c.ok()) return Annotate(c.status(), where);
  out.when = *std::move(c);
  if ((jamo != nullptr) == (text != nullptr)) {
    return absl::InvalidArgumentError(
        absl::StrCat(where, ": exactly one of jamo / text is required"));
  }
  if (text != nullptr) {
    if (text->size() > kMaxLayoutTextBytes) {
      return absl::InvalidArgumentError(absl::StrCat(
          where, ": text exceeds ", kMaxLayoutTextBytes, " UTF-8 bytes"));
    }
    const auto chars = DecodeUtf8(*text);
    if (!chars.has_value()) {
      return absl::InvalidArgumentError(
          absl::StrCat(where, ": text must be UTF-8"));
    }
    out.is_text = true;
    out.text = *text;
    if (chars->size() == 1 &&
        (chars->front() == 0x302E || chars->front() == 0x302F)) {
      out.tone_mark = chars->front();
    }
    return out;
  }
  absl::StatusOr<JamoSpec> spec = ParseJamoSpec(*jamo);
  if (!spec.ok()) return Annotate(spec.status(), where);
  out.jamo = *spec;
  return out;
}

// Applies one file on top of `layout`: entries defined in `proto` replace
// inherited ones; duplicates within `proto` are errors.
absl::Status ApplyKeymap(const Keymap& proto, CompiledLayout* layout) {
  if (proto.has_id()) layout->id = proto.id();
  if (proto.has_name()) layout->name = proto.name();
  if (proto.has_automaton()) layout->automaton_id = proto.automaton();

  absl::flat_hash_set<uint32_t> seen_keys;
  for (const Key& key : proto.key()) {
    const std::string where = absl::StrCat("key \"", key.key(), "\"");
    const std::optional<KeyStroke> k = ParseKeyName(key.key());
    if (!k.has_value()) {
      return absl::InvalidArgumentError(absl::StrCat(
          where, ": not a KeyboardEvent.code name (with optional Shift+ / "
                 "AltGr+)"));
    }
    const uint32_t packed = PackKey(CodeIndex(k->code), k->modifiers);
    if (!seen_keys.insert(packed).second) {
      return absl::InvalidArgumentError(absl::StrCat(where, ": defined twice"));
    }
    std::vector<KeyOutput> outputs;
    const bool has_short = key.has_jamo() || key.has_text();
    if (has_short == (key.case__size() > 0)) {
      return absl::InvalidArgumentError(
          absl::StrCat(where, ": use either jamo/text or case"));
    }
    if (has_short) {
      absl::StatusOr<KeyOutput> o =
          CompileOutput("", key.has_jamo() ? &key.jamo() : nullptr,
                        key.has_text() ? &key.text() : nullptr, where);
      if (!o.ok()) return o.status();
      outputs.push_back(*std::move(o));
    }
    for (int i = 0; i < key.case__size(); ++i) {
      const KeyCase& c = key.case_(i);
      absl::StatusOr<KeyOutput> o =
          CompileOutput(c.when(), c.has_jamo() ? &c.jamo() : nullptr,
                        c.has_text() ? &c.text() : nullptr, where);
      if (!o.ok()) return o.status();
      if (o->when.constant() == false) {
        return absl::InvalidArgumentError(absl::StrCat(
            where, ": case ", i + 1, " has an always-false condition"));
      }
      if (o->when.constant() == true && i + 1 < key.case__size()) {
        return absl::InvalidArgumentError(absl::StrCat(
            where, ": unconditional case ", i + 1, " must be last"));
      }
      outputs.push_back(*std::move(o));
    }
    layout->keys[packed] = std::move(outputs);
  }
  return absl::OkStatus();
}

absl::Status ApplyAutomaton(const Automaton& proto, CompiledLayout* layout) {

  absl::flat_hash_map<std::pair<char32_t, char32_t>, std::vector<CombineRule>>
      combine;
  for (const Combine& c : proto.combine()) {
    const std::string where =
        absl::StrCat("combine ", c.a(), " + ", c.b(), " -> ", c.result());
    absl::StatusOr<JamoSpec> a = ParseJamoSpec(c.a());
    if (!a.ok()) return Annotate(a.status(), where);
    if (a->either) {
      return absl::InvalidArgumentError(
          absl::StrCat(where, ": combine needs role-fixed jamo (L/V/T)"));
    }
    // All three must have the same role: a combination never changes a
    // jamo's role (no L+L->T), so no jamo is duplicated or lost.
    absl::StatusOr<char32_t> b = ParseFixed(c.b(), a->role, where);
    if (!b.ok()) return b.status();
    absl::StatusOr<char32_t> r = ParseFixed(c.result(), a->role, where);
    if (!r.ok()) return r.status();
    if (*r == a->jamo) {
      return absl::InvalidArgumentError(
          absl::StrCat(where, ": self-loop (result equals the first jamo)"));
    }
    absl::StatusOr<Condition> when = Condition::Parse(c.when());
    if (!when.ok()) return Annotate(when.status(), where);
    if (when->constant() == false) {
      return absl::InvalidArgumentError(
          absl::StrCat(where, ": always-false condition"));
    }
    std::vector<CombineRule>& rules = combine[{a->jamo, *b}];
    for (const CombineRule& rule : rules) {
      if ((rule.group == Combine::ALWAYS || rule.group == c.group()) &&
          rule.when.constant() == true) {
        return absl::InvalidArgumentError(absl::StrCat(
            where,
            ": unreachable (an earlier unconditional rule covers this group)"));
      }
    }
    rules.push_back({*std::move(when), *r, c.group()});
  }
  for (auto& [pair, rules] : combine) layout->combine[pair] = std::move(rules);

  absl::flat_hash_set<char32_t> seen_split;
  for (const Split& s : proto.split()) {
    const std::string where = absl::StrCat("split ", s.jamo());
    absl::StatusOr<char32_t> j = ParseFixed(s.jamo(), Role::kT, where);
    if (!j.ok()) return j.status();
    absl::StatusOr<char32_t> keep = ParseFixed(s.keep(), Role::kT, where);
    if (!keep.ok()) return keep.status();
    absl::StatusOr<char32_t> move = ParseFixed(s.move(), Role::kL, where);
    if (!move.ok()) return move.status();
    if (!seen_split.insert(*j).second) {
      return absl::InvalidArgumentError(absl::StrCat(where, ": defined twice"));
    }
    layout->split[*j] = {*keep, *move};
  }

  layout->options.MergeFrom(proto.options());
  return absl::OkStatus();
}

template <typename T>
absl::StatusOr<T> ParseText(std::string_view text) {
  T proto;
  Collector collector;
  google::protobuf::TextFormat::Parser parser;
  parser.SetRecursionLimit(32);
  parser.RecordErrorsTo(&collector);
  if (!parser.ParseFromString(std::string(text), &proto)) {
    return absl::InvalidArgumentError(collector.error());
  }
  return proto;
}

DataResolver OrBuiltin(const DataResolver& resolver) {
  return resolver ? resolver : DataResolver(BuiltinText);
}

// Parses `text` and its `base` chain; returns the files base-most first.
template <typename T>
absl::StatusOr<std::vector<T>> LoadChain(std::string_view text, DataKind kind,
                                         const DataResolver& resolve) {
  std::vector<T> chain;
  absl::flat_hash_set<std::string> visited;
  std::string current(text);
  while (true) {
    absl::StatusOr<T> proto = ParseText<T>(current);
    if (!proto.ok()) {
      return chain.empty()
                 ? proto.status()
                 : Annotate(proto.status(),
                            absl::StrCat("base \"", chain.back().base(), "\""));
    }
    if (proto->has_id() && !visited.insert(proto->id()).second) {
      return absl::InvalidArgumentError(
          absl::StrCat("base loop at \"", proto->id(), "\""));
    }
    chain.push_back(*std::move(proto));
    if (!chain.back().has_base()) break;
    if (chain.size() > kMaxBaseDepth) {
      return absl::InvalidArgumentError("base chain too deep");
    }
    const std::string& base = chain.back().base();
    if (visited.contains(base)) {
      return absl::InvalidArgumentError(
          absl::StrCat("base loop at \"", base, "\""));
    }
    std::optional<std::string> base_text = resolve(kind, base);
    if (!base_text.has_value()) {
      return absl::NotFoundError(
          absl::StrCat("unknown base ", KindName(kind), " \"", base, "\""));
    }
    current = *std::move(base_text);
  }
  std::reverse(chain.begin(), chain.end());
  return chain;
}

absl::Status ApplyAutomatonChain(std::string_view text,
                                 const DataResolver& resolver,
                                 CompiledLayout* layout) {
  auto chain = LoadChain<Automaton>(text, DataKind::kAutomaton, resolver);
  if (!chain.ok()) {
    return layout->automaton_id.empty()
               ? chain.status()
               : Annotate(chain.status(),
                          absl::StrCat("automaton ", layout->automaton_id));
  }
  for (const auto& automaton : *chain) {
    if (absl::Status status = ApplyAutomaton(automaton, layout); !status.ok()) {
      return Annotate(status, absl::StrCat("automaton ", automaton.id()));
    }
  }
  return absl::OkStatus();
}

}  // namespace

absl::Status ValidateAutomaton(std::string_view text,
                               const DataResolver& resolver) {
  CompiledLayout layout;
  return ApplyAutomatonChain(text, OrBuiltin(resolver), &layout);
}

bool RuleActive(const CombineRule& rule, const Options& options) {
  switch (rule.group) {
    case Combine::TENSE_BY_DOUBLE_STROKE:
      return options.tense_by_double_stroke();
    case Combine::COMPOUND_FINAL_BY_STROKES:
      return options.compound_final_by_strokes();
    case Combine::COMPOUND_VOWEL_BY_STROKES:
      return options.compound_vowel_by_strokes();
    default:
      return true;
  }
}

std::vector<std::string> BuiltinIds(DataKind kind) {
  std::vector<std::string> ids;
  for (const Builtin& b : kBuiltins) {
    if (b.kind == kind) ids.emplace_back(b.id);
  }
  return ids;
}

std::optional<std::string> BuiltinText(DataKind kind, std::string_view id) {
  for (const Builtin& b : kBuiltins) {
    if (b.kind == kind && b.id == id) return std::string(b.text);
  }
  return std::nullopt;
}

absl::StatusOr<Keymap> ParseKeymap(std::string_view text) {
  return ParseText<Keymap>(text);
}

absl::StatusOr<Automaton> ParseAutomaton(std::string_view text) {
  return ParseText<Automaton>(text);
}

absl::StatusOr<std::shared_ptr<const CompiledLayout>> LoadLayout(
    std::string_view keymap_text, const DataResolver& resolver,
    std::string_view automaton_id) {
  const DataResolver resolve = OrBuiltin(resolver);
  auto layout = std::make_shared<CompiledLayout>();
  absl::StatusOr<std::vector<Keymap>> keymaps =
      LoadChain<Keymap>(keymap_text, DataKind::kKeymap, resolve);
  if (!keymaps.ok()) return Annotate(keymaps.status(), "keymap");
  for (const Keymap& k : *keymaps) {
    if (absl::Status s = ApplyKeymap(k, layout.get()); !s.ok()) {
      return Annotate(s, absl::StrCat("keymap ", k.id()));
    }
  }
  if (!automaton_id.empty()) layout->automaton_id = automaton_id;
  if (layout->automaton_id.empty()) {
    return absl::InvalidArgumentError(
        absl::StrCat("keymap ", layout->id, " names no automaton"));
  }
  std::optional<std::string> text =
      resolve(DataKind::kAutomaton, layout->automaton_id);
  if (!text.has_value()) {
    return absl::NotFoundError(
        absl::StrCat("unknown automaton \"", layout->automaton_id, "\""));
  }
  if (absl::Status status = ApplyAutomatonChain(*text, resolve, layout.get());
      !status.ok()) {
    return status;
  }
  if (layout->keys.empty()) {
    return absl::InvalidArgumentError(
        absl::StrCat("keymap ", layout->id, ": no effective key mappings"));
  }
  return layout;
}

absl::StatusOr<std::shared_ptr<const CompiledLayout>> LoadBuiltinLayout(
    std::string_view keymap_id, std::string_view automaton_id) {
  std::optional<std::string> text = BuiltinText(DataKind::kKeymap, keymap_id);
  if (!text.has_value()) {
    return absl::NotFoundError(
        absl::StrCat("no built-in keymap \"", keymap_id, "\""));
  }
  return LoadLayout(*text, nullptr, automaton_id);
}

}  // namespace mozc::hangul
