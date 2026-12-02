// Copyright 2026, mozc-ko contributors.
// SPDX-License-Identifier: BSD-3-Clause

#include "session/korean_session.h"

#include <cstdint>
#include <string_view>

#include "testing/gunit.h"

namespace mozc {
namespace {

using Key = KoreanSession::Key;
using Kind = Key::Kind;

Key Physical(uint8_t scan, bool shift = false, bool repeat = false) {
  return {.kind = Kind::kPhysical,
          .scan_code = scan,
          .shift = shift,
          .repeat = repeat};
}

struct Step {
  Key key;
  std::string_view preedit;
  std::string_view commit = "";
  bool consumed = true;
  bool active = true;
  bool toggle = false;
};

void CheckStep(KoreanSession& session, const Step& step) {
  SCOPED_TRACE(static_cast<int>(step.key.scan_code));
  const bool needed = session.IsComposing() && step.key.kind != Kind::kModifier;
  EXPECT_EQ(session.NeedsKey(step.key, step.active), needed || step.consumed);
  EXPECT_EQ(session.NeedsKey(step.key, step.active), needed || step.consumed);
  const auto output = session.SendKey(step.key, step.active);
  EXPECT_EQ(output.preedit, step.preedit);
  EXPECT_EQ(output.commit, step.commit);
  EXPECT_EQ(output.consumed, step.consumed);
  EXPECT_EQ(output.toggle, step.toggle);
}

TEST(KoreanSessionTest, DubeolsikFinalMigrationAndCommitBoundaries) {
  KoreanSession session(KoreanLayout::kDubeolsik);
  const Step steps[] = {
      {Physical(0x12), "ㄷ"},
      {Physical(0x25), "다"},
      {Physical(0x21), "달"},
      {Physical(0x13), "닭"},
      {Physical(0x25), "가", "달"},
      {{Kind::kBackspace}, "ㄱ"},
      {{Kind::kBackspace}, ""},
      {{Kind::kBackspace}, "", "", false},
      {Physical(0x13), "ㄱ"},
      {{Kind::kModifier}, "ㄱ", "", false},
      {Physical(0x25), "가"},
      {{Kind::kSpace}, "", "가 "},
      {{Kind::kSpace}, "", " "},
      {Physical(0x13), "ㄱ"},
      {Physical(0x33), "", "ㄱ", false},  // Comma passes through.
      {Physical(0x13), "ㄱ"},
      {{Kind::kBoundary}, "", "ㄱ", false},  // Cursor, shortcut, etc.
      {Physical(0x13), "ㄱ"},
      {{Kind::kEnter}, "", "ㄱ"},
      {{Kind::kEnter}, "", "", false},
  };
  for (const Step& step : steps) {
    CheckStep(session, step);
  }
}

TEST(KoreanSessionTest, Sebeolsik390KeepsFixedFinalAndMapsPhysicalKeys) {
  KoreanSession session(KoreanLayout::kSebeolsik390);
  const Step steps[] = {
      {Physical(0x25), "ㄱ"},  // K: initial ㄱ.
      {Physical(0x21), "가"},  // F: vowel ㅏ.
      {Physical(0x2d), "각"},  // X: final ㄱ.
      {Physical(0x21), "ㅏ", "각"},
      {{Kind::kSpace}, "", "ㅏ "},
      {Physical(0x25), "ㄱ"},
      {Physical(0x21), "가"},
      {Physical(0x14, true), "", "가;"},  // Shift+T is a layout symbol.
      {Physical(0x25), "ㄱ"},
      {Physical(0x33), "", "ㄱ", false},
      {Physical(0x25), "ㄱ"},
      {{Kind::kBackspace}, ""},
      {{Kind::kBackspace}, "", "", false},
  };
  for (const Step& step : steps) {
    CheckStep(session, step);
  }
}

TEST(KoreanSessionTest, RepeatDoesNotMakeATenseInitial) {
  KoreanSession session(KoreanLayout::kSebeolsik390);
  CheckStep(session, {Physical(0x25), "ㄱ"});
  CheckStep(session, {Physical(0x25, false, true), "ㄱ", "ㄱ"});
  session.Reset();
  CheckStep(session, {Physical(0x25), "ㄱ"});
  CheckStep(session, {Physical(0x25), "ㄲ"});
}

TEST(KoreanSessionTest, ToggleAndReservedHanja) {
  KoreanSession session(KoreanLayout::kDubeolsik);
  CheckStep(session, {Physical(0x13), "ㄱ"});
  CheckStep(session, {{Kind::kHanja}, "ㄱ"});
  CheckStep(session, {{.kind = Kind::kToggle, .repeat = true}, "ㄱ"});
  CheckStep(session, {{Kind::kToggle}, "", "ㄱ", true, true, true});
  CheckStep(session, {Physical(0x13), "", "", false, false});
  CheckStep(session, {{Kind::kHanja}, "", "", true, false});
  CheckStep(session, {{Kind::kToggle}, "", "", true, false, true});
  CheckStep(session, {Physical(0x13, true), "ㄲ"});
}

TEST(KoreanSessionTest, ExternalTerminationClearsTheEngine) {
  KoreanSession session(KoreanLayout::kSebeolsikFinal);
  CheckStep(session, {Physical(0x25), "ㄱ"});
  session.Reset();
  CheckStep(session, {{Kind::kBoundary}, "", "", false});
}

}  // namespace
}  // namespace mozc
