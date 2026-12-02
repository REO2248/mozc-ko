// Copyright 2026, mozc-ko contributors.
// SPDX-License-Identifier: BSD-3-Clause

#include "session/korean_session.h"

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "session/korean_edit.h"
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

std::string CheckStep(KoreanSession& session, const Step& step) {
  SCOPED_TRACE(static_cast<int>(step.key.scan_code));
  const bool needed = session.IsComposing() &&
                      step.key.kind != Kind::kModifier &&
                      step.key.kind != Kind::kKeyUp;
  EXPECT_EQ(session.NeedsKey(step.key, step.active), needed || step.consumed);
  EXPECT_EQ(session.NeedsKey(step.key, step.active), needed || step.consumed);
  const auto output = session.SendKey(step.key, step.active);
  EXPECT_EQ(output.preedit, step.preedit);
  EXPECT_EQ(output.commit, step.commit);
  EXPECT_EQ(output.consumed, step.consumed);
  EXPECT_EQ(output.toggle, step.toggle);
  return output.commit;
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

TEST(KoreanSessionTest, DubeolsikMedialsAndCompoundFinalDeletion) {
  KoreanSession session(KoreanLayout::kDubeolsik);
  const Step steps[] = {
      {Physical(0x13), "ㄱ"},      {Physical(0x25), "가"},
      {Physical(0x1f), "간"},      {Physical(0x25), "나", "가"},
      {{Kind::kSpace}, "", "나 "}, {Physical(0x12), "ㄷ"},
      {Physical(0x25), "다"},      {Physical(0x21), "달"},
      {Physical(0x13), "닭"},      {{Kind::kBackspace}, "달"},
      {Physical(0x13), "닭"},      {Physical(0x20), "ㅇ", "닭"},
      {Physical(0x26), "이"},      {{Kind::kEnter}, "", "이"},
      {Physical(0x13), "ㄱ"},      {Physical(0x23), "고"},
      {Physical(0x18), "괘"},      {{Kind::kBackspace}, "고"},
      {{Kind::kBackspace}, "ㄱ"},  {{Kind::kBackspace}, ""},
  };
  std::string committed;
  for (const auto& step : steps) {
    committed += CheckStep(session, step);
  }
  EXPECT_EQ(committed, "가나 닭이");
}

TEST(KoreanSessionTest, SebeolsikFinalSingleStrokeAndDistinctInitials) {
  KoreanSession session(KoreanLayout::kSebeolsikFinal);
  const Step steps[] = {
      {Physical(0x16), "ㄷ"},
      {Physical(0x21), "다"},
      {Physical(0x03, true), "닭"},
      {{Kind::kBackspace}, "다"},
      {Physical(0x08, true), "", "다“"},
      {Physical(0x25), "ㄱ"},
      {Physical(0x31), "ㅅ", "ㄱ"},
      {Physical(0x21), "사"},
      {{Kind::kEnter}, "", "사"},
  };
  std::string committed;
  for (const auto& step : steps) {
    committed += CheckStep(session, step);
  }
  EXPECT_EQ(committed, "다“ㄱ사");
}

TEST(KoreanSessionTest, SebeolsikNumberRowNumpadAndExtendedScans) {
  for (const auto layout :
       {KoreanLayout::kSebeolsik390, KoreanLayout::kSebeolsikFinal}) {
    KoreanSession session(layout);
    CheckStep(session, {Physical(0x25), "ㄱ"});
    CheckStep(session, {Physical(0x21), "가"});
    CheckStep(session, {Physical(0x03), "갔"});
    CheckStep(session, {Physical(0x4f), "", "갔", false});  // Num Lock on.
    CheckStep(session, {Physical(0x25), "ㄱ"});
    CheckStep(session, {{Kind::kBoundary}, "", "ㄱ", false});  // Num Lock off.
    CheckStep(session, {Physical(0x25), "ㄱ"});
    CheckStep(session,
              {{.kind = Kind::kPhysical, .scan_code = 0x35, .extended = true},
               "",
               "ㄱ",
               false});
    CheckStep(session, {Physical(0x25), "ㄱ"});
    CheckStep(session, {Physical(0x35), "고"});  // Non-E0 slash is a vowel.
  }
}

TEST(KoreanSessionTest, FinalSyllableBeforeNativeBoundaryKeys) {
  const Key keys[] = {
      Physical(0x0f),  // Tab.
      Physical(0x01),  // Escape.
      Physical(0x33),  // Comma.
      Physical(0x02),  // Number row.
      Physical(0x4f),  // Numpad.
      {.kind = Kind::kPhysical, .scan_code = 0x4b, .extended = true},  // Left.
      {.kind = Kind::kPhysical, .scan_code = 0x47, .extended = true},  // Home.
      {.kind = Kind::kPhysical, .scan_code = 0x4f, .extended = true},  // End.
      {Kind::kBoundary},  // Ctrl+V, AltGr or another modified operation.
      Physical(0),        // No scan code.
  };
  for (const auto& key : keys) {
    KoreanSession session(KoreanLayout::kDubeolsik);
    CheckStep(session, {Physical(0x12), "ㄷ"});
    CheckStep(session, {Physical(0x25), "다"});
    CheckStep(session, {Physical(0x21), "달"});
    CheckStep(session, {Physical(0x13), "닭"});
    CheckStep(session, {key, "", "닭", false});
    CheckStep(session, {{Kind::kBackspace}, "", "", false});
  }
}

TEST(KoreanSessionTest, HangulWordSpaceEnterAndDirectInput) {
  KoreanSession session(KoreanLayout::kDubeolsik);
  const Step word[] = {
      {Physical(0x22), "ㅎ"}, {Physical(0x25), "하"},
      {Physical(0x1f), "한"}, {Physical(0x13), "ㄱ", "한"},
      {Physical(0x32), "그"}, {Physical(0x21), "글"},
  };
  std::string document;
  for (const auto& step : word) {
    document += CheckStep(session, step);
  }
  document += CheckStep(session, {{Kind::kSpace}, "", "글 "});
  document += CheckStep(session, {{Kind::kSpace}, "", " "});
  for (const auto& step : word) {
    document += CheckStep(session, step);
  }
  document += CheckStep(session, {{Kind::kEnter}, "", "글"});
  CheckStep(session, {{Kind::kEnter}, "", "", false});
  EXPECT_EQ(document, "한글  한글");

  CheckStep(session, {{Kind::kHanja}, ""});
  CheckStep(session, {Physical(0x13), "ㄱ"});
  CheckStep(session, {{Kind::kModifier}, "ㄱ", "", false});  // Caps/Shift.
  CheckStep(session, {{Kind::kToggle}, "", "ㄱ", true, true, true});
  CheckStep(session, {{Kind::kKeyUp}, "", "", false, false});
  for (const auto key :
       {Key{Kind::kSpace}, Key{Kind::kEnter}, Key{Kind::kBackspace},
        Physical(0x33), Physical(0x13)}) {
    CheckStep(session, {key, "", "", false, false});
  }
}

KoreanSession WithDalk() {
  KoreanSession session(KoreanLayout::kDubeolsik);
  for (uint8_t scan : {0x12, 0x25, 0x21, 0x13}) {
    session.SendKey(Physical(scan), true);
  }
  return session;
}

using EditStep = KoreanEdit::Step;
using EditResult = KoreanEdit::Result;

struct FakeTextStore {
  std::string text = "닭";
  std::vector<std::string> calls;
  std::optional<EditStep> blocked;
  bool reject_start = false;
  bool reject_caret = false;
  bool current = true;

  EditResult Apply(const KoreanEdit& edit, EditStep step) {
    if (!current) {
      return EditResult::kInvalidated;
    }
    if (step == blocked) {
      calls.push_back("blocked");
      return EditResult::kRetry;
    }
    switch (step) {
      case EditStep::kReplace:
        calls.push_back("replace");
        text = edit.output.commit.empty() ? edit.output.preedit
                                          : edit.output.commit;
        break;
      case EditStep::kCaret:
        if (reject_caret) {
          calls.push_back("caret denied");
          return EditResult::kRetry;
        }
        break;
      case EditStep::kEnd:
        calls.push_back("end");
        break;
      case EditStep::kBeginPreedit:
        calls.push_back("start");
        text += edit.output.preedit;
        if (reject_start) {
          calls.push_back("anchored commit");
          return EditResult::kCommittedPreedit;
        }
        break;
      case EditStep::kDone:
        break;
    }
    return EditResult::kApplied;
  }
};

TEST(KoreanEditTest, RefusedSyncCommitsBeforeSpaceOrNativeComma) {
  for (const auto key : {Key{Kind::kSpace}, Physical(0x33)}) {
    auto session = WithDalk();
    bool queued = false;
    FakeTextStore host;
    EXPECT_TRUE(
        DeliverKoreanKey([]() -> std::optional<bool> { return std::nullopt; },
                         [&] {
                           queued = true;
                           return true;
                         }));
    EXPECT_TRUE(queued);
    EXPECT_EQ(host.text, "닭");
    auto output = session.SendKey(key, true);
    KoreanEdit edit(std::move(session), output, true);
    EXPECT_EQ(edit.Run([&](EditStep step) { return host.Apply(edit, step); }),
              EditResult::kApplied);
    if (!output.consumed) {
      host.calls.push_back("native comma");
      host.text += ',';
      EXPECT_EQ(host.calls,
                (std::vector<std::string>{"replace", "end", "native comma"}));
      EXPECT_EQ(host.text, "닭,");
    } else {
      EXPECT_EQ(host.text, "닭 ");
    }
  }
}

TEST(KoreanEditTest, PartialWriteIsNeverRepeatedAfterCaretAndEndFailure) {
  for (const auto key : {Key{Kind::kSpace}, Key{Kind::kBackspace}}) {
    auto session = WithDalk();
    if (key.kind == Kind::kBackspace) {
      for (int i = 0; i < 3; ++i) {
        session.SendKey(key, true);
      }
    }
    auto output = session.SendKey(key, true);
    KoreanEdit edit(std::move(session), output, true);
    FakeTextStore host;
    host.reject_caret = true;
    host.blocked = EditStep::kEnd;
    auto apply = [&](EditStep step) { return host.Apply(edit, step); };
    EXPECT_EQ(edit.Run(apply), EditResult::kRetry);
    EXPECT_TRUE(edit.applied_text());
    host.reject_caret = false;
    EXPECT_EQ(edit.Run(apply), EditResult::kRetry);
    host.blocked.reset();
    EXPECT_EQ(edit.Run(apply), EditResult::kApplied);
    EXPECT_EQ(host.calls, (std::vector<std::string>{"replace", "caret denied",
                                                    "blocked", "end"}));
    EXPECT_EQ(host.text, key.kind == Kind::kSpace ? "닭 " : "");
  }
}

TEST(KoreanEditTest, DeniedNewCompositionCommitsAtSavedPosition) {
  auto session = WithDalk();
  auto output = session.SendKey(Physical(0x25), true);
  KoreanEdit edit(std::move(session), output, true);
  FakeTextStore host;
  host.reject_start = true;
  EXPECT_EQ(edit.Run([&](EditStep step) { return host.Apply(edit, step); }),
            EditResult::kApplied);
  EXPECT_EQ(host.calls, (std::vector<std::string>{"replace", "end", "start",
                                                  "anchored commit"}));
  EXPECT_EQ(host.text, "달가");
  EXPECT_FALSE(edit.next.IsComposing());
}

TEST(KoreanEditTest, InvalidatedContextNeverStartsCompositionOrRepeatsWrite) {
  auto session = WithDalk();
  auto output = session.SendKey(Physical(0x25), true);
  KoreanEdit edit(std::move(session), output, true);
  FakeTextStore host;
  auto apply = [&](EditStep step) {
    const auto result = host.Apply(edit, step);
    if (step == EditStep::kEnd) {
      host.current = false;  // Host retired the old context during End.
    }
    return result;
  };
  EXPECT_EQ(edit.Run(apply), EditResult::kInvalidated);
  EXPECT_EQ(host.calls, (std::vector<std::string>{"replace", "end"}));
  EXPECT_EQ(host.text, "달");
}

TEST(KoreanEditTest, ClosingRemainsPendingAfterRejectedOrFailedEdit) {
  KoreanCloseRequest close{.pending = true, .requested = true};
  EXPECT_TRUE(close.Retry());
  EXPECT_TRUE(close.pending);
  EXPECT_FALSE(close.requested);

  close.requested = true;
  EXPECT_FALSE(close.Retry());
  EXPECT_TRUE(close.pending);
  EXPECT_FALSE(close.requested);

  close = {};
  EXPECT_FALSE(close.pending);
  EXPECT_FALSE(close.retried);
}

TEST(KoreanEditTest, MissingCarrierLeavesOriginalKeyToHost) {
  EXPECT_FALSE(
      DeliverKoreanKey([]() -> std::optional<bool> { return std::nullopt; },
                       [] { return false; }));
}

TEST(KoreanEditTest, RepeatedLockRefusalLeavesOriginalKeyWithCaller) {
  KoreanEditAttempts attempts;
  int denied = 0;
  EXPECT_FALSE(
      DeliverKoreanKey([]() -> std::optional<bool> { return std::nullopt; },
                       [&] {
                         while (attempts.Take()) {
                           ++denied;
                         }
                         return false;
                       }));
  EXPECT_EQ(denied, 2);
}

TEST(KoreanEditTest, RepeatedCaretRefusalKeepsWrittenSpaceAndAllowsNextKey) {
  auto session = WithDalk();
  auto output = session.SendKey({Kind::kSpace}, true);
  KoreanEdit edit(std::move(session), output, true);
  KoreanEditAttempts attempts;
  FakeTextStore host;
  host.blocked = EditStep::kCaret;
  auto apply = [&](EditStep step) { return host.Apply(edit, step); };
  EXPECT_EQ(edit.Run(apply), EditResult::kRetry);  // Synchronous attempt.
  while (attempts.Take()) {
    EXPECT_EQ(edit.Run(apply), EditResult::kRetry);
  }
  EXPECT_TRUE(attempts.exhausted());
  EXPECT_TRUE(edit.owns_key());
  EXPECT_EQ(host.text, "닭 ");
  EXPECT_EQ(host.calls, (std::vector<std::string>{"replace", "blocked",
                                                  "blocked", "blocked"}));
  KoreanEditAttempts following_key;
  EXPECT_TRUE(following_key.Take());
}

TEST(KoreanEditTest, RepeatedEndRefusalReleasesOneUntouchedNativeKey) {
  auto session = WithDalk();
  auto output = session.SendKey({Kind::kBoundary}, true);
  KoreanEdit edit(std::move(session), output, true);
  KoreanEditAttempts attempts;
  FakeTextStore host;
  host.blocked = EditStep::kEnd;
  while (attempts.Take()) {
    EXPECT_EQ(edit.Run([&](EditStep step) { return host.Apply(edit, step); }),
              EditResult::kRetry);
  }
  ASSERT_FALSE(edit.owns_key());
  ASSERT_TRUE(attempts.exhausted());
  host.calls.push_back("left");
  host.calls.push_back("next native");
  EXPECT_EQ(host.calls,
            (std::vector<std::string>{"replace", "blocked", "blocked", "left",
                                      "next native"}));
}

TEST(KoreanEditTest, FailedEndKeepsNativeLeftBehindAcceptedCaret) {
  auto session = WithDalk();
  auto output = session.SendKey({Kind::kBoundary}, true);
  KoreanEdit edit(std::move(session), output, true);
  FakeTextStore host;
  host.blocked = EditStep::kEnd;
  auto apply = [&](EditStep step) { return host.Apply(edit, step); };
  EXPECT_EQ(edit.Run(apply), EditResult::kRetry);
  EXPECT_FALSE(edit.owns_key());
  EXPECT_EQ(edit.Run(apply), EditResult::kRetry);
  host.blocked.reset();
  ASSERT_EQ(edit.Run(apply), EditResult::kApplied);
  ASSERT_FALSE(output.consumed);
  host.calls.push_back("left");
  EXPECT_EQ(host.calls, (std::vector<std::string>{"replace", "blocked",
                                                  "blocked", "end", "left"}));
}

TEST(KoreanEditTest, AcceptedHangulUsesOriginalModeBeforeExternalOff) {
  auto session = WithDalk();
  const bool open_at_keydown = true;
  bool compartment = false;
  auto key = session.SendKey(Physical(0x25), open_at_keydown);
  EXPECT_EQ(key.commit, "달");
  EXPECT_EQ(key.preedit, "가");
  EXPECT_EQ(session.SendKey({Kind::kBoundary}, compartment).commit, "가");
  EXPECT_FALSE(session.SendKey(Physical(0x25), compartment).consumed);
}

}  // namespace
}  // namespace mozc
