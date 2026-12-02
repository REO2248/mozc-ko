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

#include "hangul/test_case_runner.h"

#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_join.h"
#include "absl/strings/str_replace.h"
#include "absl/strings/str_split.h"
#include "absl/strings/strip.h"
#include "hangul/engine.h"
#include "hangul/jamo.h"
#include "hangul/keycode.h"
#include "hangul/layout.h"

namespace mozc::hangul {
namespace {

constexpr std::string_view kEmpty = "–";     // U+2013
constexpr std::string_view kSpace = "␠";     // U+2420
constexpr std::string_view kArrow = "→";     // U+2192
constexpr std::string_view kBar = "｜";      // U+FF5C

std::string Show(const std::string& s) {
  return s.empty() ? std::string(kEmpty) : absl::StrReplaceAll(s, {{" ", kSpace}});
}

absl::StatusOr<std::string> ExpandRoles(std::string_view inner) {
  char32_t slot[3] = {0, 0, 0};
  for (std::string_view item : absl::StrSplit(inner, ',')) {
    item = absl::StripAsciiWhitespace(item);
    absl::StatusOr<JamoSpec> spec = ParseJamoSpec(item);
    if (!spec.ok()) return spec.status();
    if (spec->either) return absl::InvalidArgumentError("C is not a slot");
    slot[static_cast<int>(spec->role)] = spec->jamo;
  }
  std::u32string out;
  out.push_back(slot[0] != 0 ? slot[0] : kLFiller);
  out.push_back(slot[1] != 0 ? slot[1] : kVFiller);
  if (slot[2] != 0) out.push_back(slot[2]);
  return ToUtf8(out);
}

}  // namespace

absl::StatusOr<std::string> ExpandExpectation(std::string_view text) {
  text = absl::StripAsciiWhitespace(text);
  if (text == kEmpty) return std::string();
  std::string out;
  while (!text.empty()) {
    if (absl::ConsumePrefix(&text, kSpace)) {
      out += ' ';
    } else if (text[0] == '{') {
      const size_t close = text.find('}');
      if (close == std::string_view::npos) {
        return absl::InvalidArgumentError("missing '}'");
      }
      absl::StatusOr<std::string> s = ExpandRoles(text.substr(1, close - 1));
      if (!s.ok()) return s.status();
      out += *s;
      text.remove_prefix(close + 1);
    } else {
      out += text[0];
      text.remove_prefix(1);
    }
  }
  return out;
}

std::string RunTestCase(std::shared_ptr<const CompiledLayout> layout,
                        const TestCase& test) {
  const std::string name = absl::StrCat(layout->id, " / ", test.name());
  const std::vector<std::string_view> keys =
      absl::StrSplit(test.keys(), ' ', absl::SkipEmpty());
  const std::vector<std::string_view> steps =
      absl::StrSplit(test.expect(), kArrow);
  if (keys.size() != steps.size()) {
    return absl::StrCat(name, ": ", keys.size(), " keys but ", steps.size(),
                        " expected steps");
  }
  Engine engine(layout, test.options());
  std::vector<std::string> actual, expected;
  bool ok = true;
  for (size_t i = 0; i < keys.size(); ++i) {
    const std::string_view k = keys[i];
    Result r;
    std::optional<KeyStroke> typed;
    if (k == "BS" || k == "Backspace") {
      r = engine.Backspace();
    } else if (k == "Flush") {
      r = engine.Flush();
    } else if (k == "Reset") {
      engine.Reset();
      r.preedit = engine.Preedit();
    } else if (k == "DelSyl") {
      r = engine.DeleteSyllable();
    } else {
      // A code name, or one character as the US QWERTY legend shorthand.
      typed = ParseKeyName(k);
      if (const std::optional<std::u32string> u = DecodeUtf8(k);
          !typed.has_value() && u.has_value() && u->size() == 1) {
        typed = FromUsChar((*u)[0]);
      }
      if (!typed.has_value()) {
        return absl::StrCat(name, ": bad key \"", k, "\"");
      }
      r = engine.ProcessKey(*typed);
    }
    if (!r.consumed && typed.has_value()) {
      // The host types the key itself (US QWERTY output, for the record).
      if (const std::optional<char32_t> c = UsChar(*typed)) {
        AppendUtf8(*c, &r.commit);
      }
    }
    const std::vector<std::string_view> sides =
        absl::StrSplit(steps[i], kBar);
    if (sides.size() != 2) {
      return absl::StrCat(name, ": step ", i + 1, " needs commit｜preedit");
    }
    absl::StatusOr<std::string> want_commit = ExpandExpectation(sides[0]);
    absl::StatusOr<std::string> want_preedit = ExpandExpectation(sides[1]);
    if (!want_commit.ok() || !want_preedit.ok()) {
      return absl::StrCat(name, ": step ", i + 1, ": ",
                          (want_commit.ok() ? want_preedit : want_commit)
                              .status()
                              .message());
    }
    ok = ok && *want_commit == r.commit && *want_preedit == r.preedit;
    expected.push_back(absl::StrCat(Show(*want_commit), kBar, Show(*want_preedit)));
    actual.push_back(absl::StrCat(Show(r.commit), kBar, Show(r.preedit)));
  }
  if (ok) return "";
  const std::string sep = absl::StrCat(" ", kArrow, " ");
  return absl::StrCat(name, " [", test.keys(), "]\n  expected: ",
                      absl::StrJoin(expected, sep),
                      "\n  actual:   ", absl::StrJoin(actual, sep));
}

std::vector<std::string> RunLayoutTests(
    std::shared_ptr<const CompiledLayout> layout) {
  std::vector<std::string> failures;
  for (const TestCase& t : layout->tests) {
    if (std::string f = RunTestCase(layout, t); !f.empty()) {
      failures.push_back(std::move(f));
    }
  }
  return failures;
}

}  // namespace mozc::hangul
