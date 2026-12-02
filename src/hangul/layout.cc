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
#include "hangul/layout.pb.h"

namespace mozc::hangul {
namespace {

#include "hangul/layouts/dubeolsik.inc"
#include "hangul/layouts/sebeolsik_390.inc"
#include "hangul/layouts/sebeolsik_final.inc"

struct Builtin {
  std::string_view id;
  std::string_view text;
};
constexpr Builtin kBuiltins[] = {
    {"dubeolsik", kDubeolsikLayout},
    {"sebeolsik-390", kSebeolsik390Layout},
    {"sebeolsik-final", kSebeolsikFinalLayout},
};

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
    if (!DecodeUtf8(*text).has_value() || text->empty()) {
      return absl::InvalidArgumentError(
          absl::StrCat(where, ": text must be non-empty UTF-8"));
    }
    out.is_text = true;
    out.text = *text;
    return out;
  }
  absl::StatusOr<JamoSpec> spec = ParseJamoSpec(*jamo);
  if (!spec.ok()) return Annotate(spec.status(), where);
  out.jamo = *spec;
  return out;
}

// Applies one file on top of `layout`: entries defined in `proto` replace
// inherited ones; duplicates within `proto` are errors.
absl::Status ApplyFile(const Layout& proto, CompiledLayout* layout) {
  if (proto.has_id()) layout->id = proto.id();
  if (proto.has_name()) layout->name = proto.name();

  absl::flat_hash_set<char32_t> seen_keys;
  for (const Key& key : proto.key()) {
    const std::string where = absl::StrCat("key \"", key.key(), "\"");
    const std::optional<std::u32string> k = DecodeUtf8(key.key());
    if (!k.has_value() || k->size() != 1) {
      return absl::InvalidArgumentError(
          absl::StrCat(where, ": key must be exactly one character"));
    }
    if (!seen_keys.insert((*k)[0]).second) {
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
      if (!c.has_when() && i + 1 < key.case__size()) {
        return absl::InvalidArgumentError(absl::StrCat(
            where, ": a case without `when` must be the last case"));
      }
      absl::StatusOr<KeyOutput> o =
          CompileOutput(c.when(), c.has_jamo() ? &c.jamo() : nullptr,
                        c.has_text() ? &c.text() : nullptr, where);
      if (!o.ok()) return o.status();
      outputs.push_back(*std::move(o));
    }
    layout->keys[(*k)[0]] = std::move(outputs);
  }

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
    absl::StatusOr<Condition> when = Condition::Parse(c.when());
    if (!when.ok()) return Annotate(when.status(), where);
    std::vector<CombineRule>& rules = combine[{a->jamo, *b}];
    // Rules for one pair are tried in order; one after an unconditional rule
    // could never apply.
    if (!rules.empty() && rules.back().unconditional) {
      return absl::InvalidArgumentError(
          absl::StrCat(where, ": unreachable (pair already has a rule without "
                              "`when`)"));
    }
    rules.push_back({*std::move(when), *r, !c.has_when()});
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

  if (proto.has_options()) {
    const Options& o = proto.options();
    if (o.has_order() && o.order() != Options::ORDER_UNSPECIFIED) {
      layout->order = o.order();
    }
    if (o.has_move_final()) layout->move_final = o.move_final();
    if (o.has_isolated_jamo() &&
        o.isolated_jamo() != Options::ISOLATED_JAMO_UNSPECIFIED) {
      layout->isolated_jamo = o.isolated_jamo();
    }
  }
  layout->tests.assign(proto.test().begin(), proto.test().end());
  return absl::OkStatus();
}

absl::StatusOr<Layout> ParseText(std::string_view text) {
  Layout proto;
  Collector collector;
  google::protobuf::TextFormat::Parser parser;
  parser.RecordErrorsTo(&collector);
  if (!parser.ParseFromString(std::string(text), &proto)) {
    return absl::InvalidArgumentError(collector.error());
  }
  return proto;
}

}  // namespace

std::vector<std::string> BuiltinLayoutIds() {
  std::vector<std::string> ids;
  for (const Builtin& b : kBuiltins) ids.emplace_back(b.id);
  return ids;
}

std::optional<std::string> BuiltinLayoutText(std::string_view id) {
  for (const Builtin& b : kBuiltins) {
    if (b.id == id) return std::string(b.text);
  }
  return std::nullopt;
}

absl::StatusOr<std::shared_ptr<const CompiledLayout>> LoadLayout(
    std::string_view textproto, const LayoutResolver& resolver) {
  const LayoutResolver& resolve =
      resolver ? resolver : LayoutResolver(BuiltinLayoutText);
  // Collect the chain: this file, its base, the base's base, ...
  std::vector<Layout> chain;
  absl::flat_hash_set<std::string> visited;
  std::string text(textproto);
  while (true) {
    absl::StatusOr<Layout> proto = ParseText(text);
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
    std::optional<std::string> base_text = resolve(base);
    if (!base_text.has_value()) {
      return absl::NotFoundError(absl::StrCat("unknown base \"", base, "\""));
    }
    text = *std::move(base_text);
  }
  auto layout = std::make_shared<CompiledLayout>();
  for (auto it = chain.rbegin(); it != chain.rend(); ++it) {
    if (absl::Status s = ApplyFile(*it, layout.get()); !s.ok()) {
      return Annotate(s, it->has_id() ? it->id() : "layout");
    }
  }
  return layout;
}

absl::StatusOr<std::shared_ptr<const CompiledLayout>> LoadBuiltinLayout(
    std::string_view id) {
  std::optional<std::string> text = BuiltinLayoutText(id);
  if (!text.has_value()) {
    return absl::NotFoundError(absl::StrCat("no built-in layout \"", id, "\""));
  }
  return LoadLayout(*text);
}

}  // namespace mozc::hangul
