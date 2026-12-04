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

#include "hangul/condition.h"

#include <cstddef>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "hangul/jamo.h"
#include "hangul/keycode.h"

namespace mozc::hangul {
namespace {

constexpr size_t kMaxLength = 1000;  // bounds recursion depth
constexpr std::string_view kWhitespace = " \t\n\r\f\v";

bool IsWordChar(char c) {
  return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') ||
         (c >= '0' && c <= '9') || c == '_' || c == '+';
}

std::optional<Role> SlotOf(std::string_view w) {
  if (w == "L") return Role::kL;
  if (w == "V") return Role::kV;
  if (w == "T") return Role::kT;
  return std::nullopt;
}

}  // namespace

class Condition::Parser {
 public:
  Parser(std::string_view text, Condition* out) : text_(text), out_(out) {}

  absl::Status Run() {
    absl::StatusOr<int> root = Or();
    if (!root.ok()) return root.status();
    if (!Peek().empty()) return Error("unexpected token");
    out_->root_ = *root;
    return absl::OkStatus();
  }

 private:
  void SkipSpace() {
    while (pos_ < text_.size() &&
           kWhitespace.find(text_[pos_]) != std::string_view::npos) {
      ++pos_;
    }
  }

  // Returns the next token without consuming it: an operator, a word, or a
  // single non-ASCII character.
  std::string_view Peek() {
    SkipSpace();
    if (pos_ >= text_.size()) return {};
    const std::string_view rest = text_.substr(pos_);
    for (std::string_view op : {"&&", "||", "==", "!="}) {
      if (rest.substr(0, 2) == op) return rest.substr(0, 2);
    }
    const char c = rest[0];
    if (c == '(' || c == ')' || c == '!') return rest.substr(0, 1);
    if (IsWordChar(c)) {
      size_t n = 1;
      while (n < rest.size() && IsWordChar(rest[n])) ++n;
      return rest.substr(0, n);
    }
    if (static_cast<unsigned char>(c) >= 0x80) {
      size_t n = 1;
      while (n < rest.size() && (static_cast<unsigned char>(rest[n]) & 0xC0) == 0x80) {
        ++n;
      }
      return rest.substr(0, n);
    }
    return rest.substr(0, 1);
  }

  std::string_view Next() {
    const std::string_view t = Peek();
    pos_ += t.size();
    return t;
  }

  absl::Status Error(std::string_view what) {
    return absl::InvalidArgumentError(absl::StrCat(
        "condition \"", text_, "\": ", what, " at offset ", pos_));
  }

  int Add(Node n) {
    out_->nodes_.push_back(n);
    return static_cast<int>(out_->nodes_.size()) - 1;
  }

  absl::StatusOr<int> Or() {
    absl::StatusOr<int> lhs = And();
    while (lhs.ok() && Peek() == "||") {
      Next();
      absl::StatusOr<int> rhs = And();
      if (!rhs.ok()) return rhs;
      lhs = Add({Op::kOr, *lhs, *rhs});
    }
    return lhs;
  }

  absl::StatusOr<int> And() {
    absl::StatusOr<int> lhs = Not();
    while (lhs.ok() && Peek() == "&&") {
      Next();
      absl::StatusOr<int> rhs = Not();
      if (!rhs.ok()) return rhs;
      lhs = Add({Op::kAnd, *lhs, *rhs});
    }
    return lhs;
  }

  absl::StatusOr<int> Not() {
    if (Peek() == "!") {
      Next();
      absl::StatusOr<int> operand = Not();
      if (!operand.ok()) return operand;
      return Add({Op::kNot, *operand});
    }
    return Primary();
  }

  absl::StatusOr<int> Primary() {
    const std::string_view t = Next();
    if (t.empty()) return Error("unexpected end");
    if (t == "(") {
      absl::StatusOr<int> e = Or();
      if (!e.ok()) return e;
      if (Next() != ")") return Error("expected ')'");
      return e;
    }
    if (t == "true") return Add({Op::kTrue});
    if (t == "false") return Add({Op::kFalse});
    if (t == "repeat") return Add({Op::kRepeat});
    if (t == "last_repeat") return Add({Op::kLastRepeat});
    if (t == "T_combined") return Add({Op::kFinalCombined});
    if (t == "last_key") {
      const std::string_view op = Next();
      if (op != "==" && op != "!=") {
        return Error("expected == or != after last_key");
      }
      const std::string_view key = Next();
      Node n{Op::kLastKeyIs};
      if (key != "none") {
        const auto parsed = ParseKeyName(key);
        if (!parsed) return Error("expected a physical key name or none");
        n.key = PackKey(CodeIndex(parsed->code), parsed->modifiers);
      }
      const int i = Add(n);
      return op == "==" ? i : Add({Op::kNot, i});
    }
    if (t == "last") {
      const std::string_view op = Next();
      if (op != "==" && op != "!=") return Error("expected == or != after last");
      const std::string_view w = Next();
      Node n{Op::kLastIs};
      if (w == "none") {
        n.slot = Role::kNone;
      } else if (const std::optional<Role> r = SlotOf(w); r.has_value()) {
        n.slot = *r;
      } else {
        return Error("expected L, V, T or none");
      }
      const int i = Add(n);
      return op == "==" ? i : Add({Op::kNot, i});
    }
    const std::optional<Role> slot = SlotOf(t);
    if (!slot.has_value()) {
      return Error(absl::StrCat("unknown word \"", t, "\""));
    }
    const std::string_view op = Peek();
    if (op != "==" && op != "!=") return Add({Op::kFilled, -1, -1, *slot});
    Next();
    const std::string_view v = Next();
    Node n{Op::kSlotIs, -1, -1, *slot};
    if (v != "none") {
      absl::StatusOr<char32_t> j = ParseJamoOfRole(v, *slot);
      if (!j.ok()) return Error(j.status().message());
      n.jamo = *j;
    }
    const int i = Add(n);
    return op == "==" ? i : Add({Op::kNot, i});
  }

  std::string_view text_;
  size_t pos_ = 0;
  Condition* out_;
};

absl::StatusOr<Condition> Condition::Parse(std::string_view text) {
  Condition c;
  if (text.size() > kMaxLength) {
    return absl::InvalidArgumentError("condition too long");
  }
  if (text.find_first_not_of(kWhitespace) == std::string_view::npos) return c;
  if (absl::Status s = Parser(text, &c).Run(); !s.ok()) return s;
  return c;
}

bool Condition::Eval(const ConditionInput& in) const {
  return root_ < 0 || EvalNode(root_, in);
}

std::optional<bool> Condition::constant() const {
  return root_ < 0 ? std::optional<bool>(true) : ConstantNode(root_);
}

std::optional<bool> Condition::ConstantNode(int i) const {
  const Node& n = nodes_[i];
  switch (n.op) {
    case Op::kTrue:
      return true;
    case Op::kFalse:
      return false;
    case Op::kNot:
      if (const auto value = ConstantNode(n.a); value.has_value())
        return !*value;
      return std::nullopt;
    case Op::kAnd:
    case Op::kOr: {
      const bool decisive = n.op == Op::kOr;
      const auto a = ConstantNode(n.a);
      const auto b = ConstantNode(n.b);
      if (a == decisive || b == decisive) return decisive;
      if (a.has_value() && b.has_value()) return !decisive;
      return std::nullopt;
    }
    default:
      return std::nullopt;
  }
}

bool Condition::EvalNode(int i, const ConditionInput& in) const {
  const Node& n = nodes_[i];
  switch (n.op) {
    case Op::kTrue: return true;
    case Op::kFalse: return false;
    case Op::kFilled: return in.slot[static_cast<int>(n.slot)] != 0;
    case Op::kSlotIs: return in.slot[static_cast<int>(n.slot)] == n.jamo;
    case Op::kLastIs: return in.last == n.slot;
    case Op::kLastKeyIs:
      return in.last_key == n.key;
    case Op::kRepeat:
      return in.repeat;
    case Op::kLastRepeat:
      return in.last_repeat;
    case Op::kFinalCombined:
      return in.final_combined;
    case Op::kNot: return !EvalNode(n.a, in);
    case Op::kAnd: return EvalNode(n.a, in) && EvalNode(n.b, in);
    case Op::kOr: return EvalNode(n.a, in) || EvalNode(n.b, in);
  }
  return false;
}

}  // namespace mozc::hangul
