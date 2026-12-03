// Copyright 2026, mozc-ko contributors.
// SPDX-License-Identifier: BSD-3-Clause

#include "session/korean_session.h"

#include <cstdint>
#include <fstream>
#include <iterator>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#ifdef _WIN32
#include "base/password_manager.h"
#include "base/process_mutex.h"
#endif

#include "hanja/dictionary.h"
#include "hanja/history.h"
#include "rules_cc/cc/runfiles/runfiles.h"
#include "hangul/layout.pb.h"
#include "session/korean_edit.h"
#include "testing/gunit.h"
#include "testing/mozctest.h"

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

TEST(KoreanSessionTest, OldHangulPhysicalKeysAndToneUndo) {
  KoreanSession session(KoreanLayout::kDubeolsikOld);
  CheckStep(session, {Physical(0x22), "ᄒᅠ"});        // G
  CheckStep(session, {Physical(0x25, true), "ᄒᆞ"});  // Shift+K
  CheckStep(session, {Physical(0x1f), "ᄒᆞᆫ"});       // S
  CheckStep(session, {Physical(0x1a, true), "ᄒᆞᆫ〮"});
  CheckStep(session, {{Kind::kBackspace}, "ᄒᆞᆫ"});
  CheckStep(session, {Physical(0x29, true), "", "ᄒᆞᆫ"});

  session.SetInputMethod(KoreanLayout::kSebeolsikOld, {});
  CheckStep(session, {Physical(0x32), "ᄒᅠ"});        // M
  CheckStep(session, {Physical(0x35, true), "ᄒᆞ"});  // Shift+Slash
  CheckStep(session, {Physical(0x1f), "ᄒᆞᆫ"});       // S (fixed final)
  CheckStep(session, {Physical(0x1b, true), "ᄒᆞᆫ〯"});
  CheckStep(session, {{Kind::kEnter}, "", "ᄒᆞᆫ〯"});
}

TEST(KoreanSessionTest, ChangesLayoutAndCompositionOptionsBetweenWords) {
  KoreanSession session(KoreanLayout::kDubeolsik);
  CheckStep(session, {Physical(0x25), "ㅏ"});
  CheckStep(session, {{Kind::kEnter}, "", "ㅏ"});

  hangul::Options options;
  options.set_backspace_by_syllable(true);
  session.SetInputMethod(KoreanLayout::kSebeolsik390, options);
  CheckStep(session, {Physical(0x25), "ㄱ"});
  CheckStep(session, {Physical(0x21), "가"});
  CheckStep(session, {{Kind::kBackspace}, ""});

  session.SetInputMethod(KoreanLayout::kSebeolsik390, {});
  CheckStep(session, {Physical(0x25), "ㄱ"});
  CheckStep(session, {Physical(0x21), "가"});
  CheckStep(session, {{Kind::kBackspace}, "ㄱ"});
}

TEST(KoreanSessionTest, ToggleAndHanjaWithoutData) {
  KoreanSession session(KoreanLayout::kDubeolsik);
  CheckStep(session, {Physical(0x13), "ㄱ"});
  CheckStep(session, {{Kind::kHanja}, "ㄱ"});
  CheckStep(session, {{.kind = Kind::kToggle, .repeat = true}, "ㄱ"});
  CheckStep(session, {{Kind::kToggle}, "", "ㄱ", true, true, true});
  CheckStep(session, {Physical(0x13), "", "", false, false});
  CheckStep(session, {{Kind::kHanja}, "", "", false, false});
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

using CandidateAction = Key::CandidateAction;
using SpacingEdit = Key::SpacingEdit;

constexpr uint8_t kLetterScans[] = {
    0x1e, 0x30, 0x2e, 0x20, 0x12, 0x21, 0x22, 0x23, 0x17,
    0x24, 0x25, 0x26, 0x32, 0x31, 0x18, 0x19, 0x10, 0x13,
    0x1f, 0x14, 0x16, 0x2f, 0x11, 0x2d, 0x15, 0x2c,
};

KoreanSession::Output TypeLetters(KoreanSession& session, std::string_view keys,
                                  std::string* committed = nullptr,
                                  bool allow_no_space = true) {
  KoreanSession::Output output;
  for (char letter : keys) {
    const bool shift = letter >= 'A' && letter <= 'Z';
    const int index = letter - (shift ? 'A' : 'a');
    output = session.SendKey(Physical(kLetterScans[index], shift), true,
                             nullptr, false, {}, false, allow_no_space);
    if (committed) {
      committed->append(output.commit);
    } else {
      EXPECT_TRUE(output.commit.empty());
    }
  }
  return output;
}

Key Focus(bool left, bool resize = false) {
  return {.kind = Kind::kBoundary,
          .shift = resize,
          .horizontal_arrow = true,
          .candidate_action =
              left ? CandidateAction::kPrevious : CandidateAction::kNext};
}

Key EditSpacing(SpacingEdit edit) {
  return {.kind = Kind::kBoundary, .spacing_edit = edit};
}

TEST(KoreanNoSpaceTest, ProposalAndCommitKeys) {
  KoreanSession session(KoreanLayout::kDubeolsik);
  const Key toggle{Kind::kToggleNoSpace};
  ASSERT_FALSE(session.NoSpaceMode());
  EXPECT_FALSE(session.NeedsKey(toggle, true));
  EXPECT_FALSE(session.SendKey(toggle, true).consumed);
  session.SetNoSpaceToggleEnabled(true);
  EXPECT_FALSE(session.NeedsKey(toggle, false));
  EXPECT_TRUE(session.SendKey(toggle, true).consumed);
  ASSERT_TRUE(session.NoSpaceMode());
  constexpr std::string_view kInput = "dhsmfskfTlrkwhgdkdy";
  const auto output = TypeLetters(session, kInput);
  using Segment = commands::Preedit::Segment;
  EXPECT_EQ(output.preedit, "오늘 날씨가 좋아요");
  ASSERT_TRUE(output.segmented_preedit);
  ASSERT_EQ(output.segmented_preedit->segment_size(), 3);
  EXPECT_EQ(output.segmented_preedit->segment(0).value(), "오늘 ");
  EXPECT_EQ(output.segmented_preedit->segment(1).annotation(),
            Segment::UNDERLINE);
  EXPECT_EQ(output.segmented_preedit->segment(2).annotation(),
            Segment::HIGHLIGHT);
  EXPECT_EQ(session.SendKey({Kind::kSpace}, true).commit, output.preedit);
  EXPECT_EQ(session.SendKey({Kind::kSpace}, true).commit, " ");
  TypeLetters(session, kInput);
  EXPECT_EQ(session.SendKey({Kind::kEnter}, true).commit, output.preedit);
  TypeLetters(session, kInput);
  const auto escaped = session.SendKey(
      {.kind = Kind::kBoundary, .candidate_action = CandidateAction::kCancel},
      true);
  EXPECT_TRUE(escaped.consumed);
  EXPECT_TRUE(escaped.commit.empty());
  EXPECT_EQ(escaped.preedit, "오늘날씨가좋아요");
  EXPECT_TRUE(session.IsComposing());
  EXPECT_EQ(session.SendKey({Kind::kEnter}, true).commit, escaped.preedit);
  EXPECT_FALSE(session.IsComposing());
  EXPECT_TRUE(session.NoSpaceMode());
  EXPECT_TRUE(session.SendKey(toggle, true).consumed);
  EXPECT_FALSE(session.NoSpaceMode());
  EXPECT_TRUE(
      session.SendKey({.kind = Kind::kToggleNoSpace, .repeat = true}, true)
          .consumed);
  EXPECT_FALSE(session.NoSpaceMode());
}

TEST(KoreanNoSpaceTest, FocusCaretSplitJoinResizeAndPinnedAppend) {
  KoreanSession session(KoreanLayout::kDubeolsik);
  session.SetNoSpaceMode(true);
  auto result = TypeLetters(session, "rkskekfk");  // 가나다라
  ASSERT_TRUE(result.segmented_preedit);
  for (int i = 0; i < result.segmented_preedit->segment_size(); ++i) {
    session.SendKey(Focus(true), true);
  }
  for (int i = 1; i < result.segmented_preedit->segment_size(); ++i) {
    session.SendKey(EditSpacing(SpacingEdit::kJoin), true);
  }
  ASSERT_EQ(session.Preedit(), "가나다라");
  EXPECT_EQ(session.SendKey(EditSpacing(SpacingEdit::kCaretLeft), true)
                .segmented_preedit->cursor(),
            3);
  EXPECT_EQ(session.SendKey(EditSpacing(SpacingEdit::kCaretLeft), true)
                .segmented_preedit->cursor(),
            2);
  EXPECT_EQ(session.SendKey(EditSpacing(SpacingEdit::kCaretRight), true)
                .segmented_preedit->cursor(),
            3);
  session.SendKey(EditSpacing(SpacingEdit::kCaretLeft), true);
  EXPECT_EQ(session.SendKey(EditSpacing(SpacingEdit::kSplit), true).preedit,
            "가나 다라");
  EXPECT_EQ(session.FocusedNoSpaceReading(), "가나");
  session.SendKey(Focus(false), true);
  EXPECT_EQ(session.FocusedNoSpaceReading(), "다라");
  session.SendKey(Focus(true), true);
  EXPECT_EQ(session.SendKey(Focus(true, /*resize=*/true), true).preedit,
            "가 나다라");
  EXPECT_EQ(session.SendKey(Focus(false, /*resize=*/true), true).preedit,
            "가나 다라");
  TypeLetters(session, "akqktk");  // 마바사
  EXPECT_TRUE(session.Preedit().starts_with("가나 다라"));
  for (int i = 0; i < 6; ++i) session.SendKey(Focus(true), true);
  EXPECT_TRUE(session.SendKey(EditSpacing(SpacingEdit::kJoin), true)
                  .preedit.starts_with("가나다라"));
  session.SendKey({Kind::kBackspace}, true);
  EXPECT_TRUE(TypeLetters(session, "k").preedit.starts_with("가나다라"));
}

TEST(KoreanNoSpaceTest, NoEffectInNormalAndProtectedInput) {
  KoreanSession session(KoreanLayout::kDubeolsik);
  std::string committed;
  auto normal = TypeLetters(session, "rksk", &committed);
  EXPECT_EQ(committed, "가");
  EXPECT_EQ(normal.preedit, "나");
  EXPECT_FALSE(normal.segmented_preedit);
  const auto shortcut = EditSpacing(SpacingEdit::kSplit);
  EXPECT_FALSE(session.NeedsKey(shortcut, true));
  EXPECT_FALSE(session.SendKey(shortcut, true).consumed);
  EXPECT_EQ(session.Preedit(), "나");
  EXPECT_EQ(session.SendKey({Kind::kSpace}, true).commit, "나 ");
  session.SetNoSpaceMode(true);
  committed.clear();
  const auto protected_output =
      TypeLetters(session, "rksk", &committed, /*allow_no_space=*/false);
  EXPECT_EQ(committed, "가");
  EXPECT_EQ(protected_output.preedit, "나");
  EXPECT_FALSE(protected_output.segmented_preedit);
  session.SendKey({Kind::kEnter}, true, nullptr, false, {}, false, false);
  TypeLetters(session, "dhsmfskfTlrkwhgdkdy");
  const auto transition =
      session.SendKey({Kind::kEnter}, false, nullptr, false, {}, false, false);
  EXPECT_EQ(transition.commit, "오늘날씨가좋아요");
  EXPECT_FALSE(transition.consumed);
  EXPECT_FALSE(transition.segmented_preedit);
  EXPECT_TRUE(session.NoSpaceMode());
}

TEST(KoreanNoSpaceTest, AutoCommitsBoundedStablePrefixes) {
  KoreanSession session(KoreanLayout::kDubeolsik);
  session.SetNoSpaceMode(true);
  constexpr std::string_view kKeys = "dhsmfskfTlrkwhgdkdy";
  const std::string one = "오늘날씨가좋아요";
  std::string committed;
  std::string expected;
  for (int i = 0; i < 25; ++i) {
    auto output = TypeLetters(session, kKeys, &committed);
    expected += one;
    EXPECT_LE(output.preedit.size(), 4 * KoreanSession::kMaxNoSpaceSyllables);
    EXPECT_TRUE(output.segmented_preedit);
  }
  ASSERT_FALSE(committed.empty());
  EXPECT_EQ(committed.back(), ' ');
  committed += session.SendKey({Kind::kEnter}, true).commit;
  std::erase(committed, ' ');
  EXPECT_EQ(committed, expected);
  EXPECT_FALSE(session.IsComposing());
}

TEST(KoreanNoSpaceTest, LoneJamoDoesNotCountAsThe64thSyllable) {
  KoreanSession session(KoreanLayout::kDubeolsik);
  session.SetNoSpaceMode(true);
  std::string keys;
  for (int i = 0; i < 62; ++i) keys += "rk";
  TypeLetters(session, keys + "rks");
  const auto jamo = TypeLetters(session, "e");
  EXPECT_TRUE(jamo.preedit.ends_with("간ㄷ") ||
              jamo.preedit.ends_with("간 ㄷ"));
  std::string committed;
  TypeLetters(session, "k", &committed);
  EXPECT_FALSE(committed.empty());
}

TEST(KoreanNoSpaceTest, EnterUsesTheConfiguredStandaloneJamoCommitForm) {
  KoreanSession session(KoreanLayout::kDubeolsik);
  hangul::Options options;
  options.set_isolated_jamo(hangul::Options::COMPAT);
  options.set_commit_isolated_jamo(hangul::Options::CONJOINING);
  session.SetInputMethod(KoreanLayout::kDubeolsik, options);
  session.SetNoSpaceMode(true);
  EXPECT_EQ(TypeLetters(session, "r").preedit, "ㄱ");
  EXPECT_EQ(session.SendKey({Kind::kEnter}, true).commit, "ᄀᅠ");
}

// Returns the visible split/join decisions for the first n Hangul gaps.
std::string Decisions(std::string_view text, size_t n) {
  std::string gaps(n, '0');
  size_t syllables = 0;
  for (unsigned char c : text) {
    if (c == ' ') {
      if (syllables && syllables <= n) gaps[syllables - 1] = '1';
    } else if ((c & 0xc0) != 0x80) {
      ++syllables;
    }
  }
  return gaps;
}

TEST(KoreanNoSpaceTest, RolloverPreservesEveryPreviouslyStableDecision) {
  KoreanSession session(KoreanLayout::kDubeolsik);
  session.SetNoSpaceMode(true);
  constexpr std::string_view kKeys =
      "wjajswjgkswjdrjwkdejrktjrlekflfrpdywhdfbquftnfiddlakwdmausanfrjsdmfgkskT"
      "lr"
      "vhwkdgkrhekTksrjtqnxjvytlfmfekfdkwnjdlfdpsmsrkddmltlfcjdthrkdPwjdehldjdl"
      "Tdmamfhwnsql";
  const auto before = TypeLetters(session, kKeys.substr(0, kKeys.size() - 1));
  const std::string frozen = Decisions(before.preedit, 58);
  ASSERT_EQ(frozen.substr(49, 2), "10");  // 강의 실청소가
  std::string committed;
  const auto after = TypeLetters(session, "l", &committed);
  ASSERT_FALSE(committed.empty());
  EXPECT_EQ(Decisions(committed + after.preedit, 58), frozen);
  const auto escaped = session.SendKey(
      {.kind = Kind::kBoundary, .candidate_action = CandidateAction::kCancel},
      true);
  EXPECT_EQ(escaped.preedit, session.RawNoSpacePreedit());
  EXPECT_EQ(session.SendKey({Kind::kEnter}, true).commit, escaped.preedit);
  EXPECT_EQ(Decisions(committed + escaped.preedit, 58),
            Decisions(committed, 58));
}

TEST(KoreanNoSpaceTest, PinnedJoinsSurviveMultipleCutsWithoutAddedSpaces) {
  KoreanSession session(KoreanLayout::kDubeolsik);
  session.SetNoSpaceMode(true);
  std::string keys, raw;
  for (int i = 0; i < 63; ++i) {
    keys += "rk";
    raw += "가";
  }
  auto output = TypeLetters(session, keys);
  // Join and re-pin the full segment with a split followed by a join.
  for (int i = 1; i < output.segmented_preedit->segment_size(); ++i) {
    session.SendKey(Focus(true), true);
  }
  for (int i = 1; i < output.segmented_preedit->segment_size(); ++i) {
    session.SendKey(EditSpacing(SpacingEdit::kJoin), true);
  }
  session.SendKey(EditSpacing(SpacingEdit::kCaretLeft), true);
  session.SendKey(EditSpacing(SpacingEdit::kSplit), true);
  ASSERT_EQ(session.SendKey(EditSpacing(SpacingEdit::kJoin), true).preedit,
            raw);
  std::string committed;
  output = TypeLetters(session, "rk", &committed);
  EXPECT_EQ(committed, raw.substr(0, 24 * 3));
  EXPECT_EQ(output.preedit, raw.substr(24 * 3) + "가");
  // Pin each newly entered syllable to the run and continue past another cut.
  for (int i = 0; i < 24; ++i) {
    output = TypeLetters(session, "rk", &committed);
    while (output.segmented_preedit->segment_size() > 1) {
      session.SendKey(Focus(true), true);
      output = session.SendKey(EditSpacing(SpacingEdit::kJoin), true);
    }
  }
  EXPECT_EQ(committed, raw.substr(0, 48 * 3));
  std::string expected;
  for (int i = 0; i < 88; ++i) expected += "가";
  EXPECT_EQ(committed + session.SendKey({Kind::kEnter}, true).commit, expected);
}

TEST(KoreanNoSpaceTest, RolloverCommitsThePinnedSeparatorExactlyOnce) {
  KoreanSession session(KoreanLayout::kDubeolsik);
  session.SetNoSpaceMode(true);
  std::string keys, raw;
  for (int i = 0; i < 63; ++i) {
    keys += "rk";
    raw += "가";
  }
  auto output = TypeLetters(session, keys);
  ASSERT_TRUE(output.segmented_preedit);
  for (int i = 1; i < output.segmented_preedit->segment_size(); ++i) {
    session.SendKey(Focus(true), true);
  }
  for (int i = 1; i < output.segmented_preedit->segment_size(); ++i) {
    session.SendKey(EditSpacing(SpacingEdit::kJoin), true);
  }
  for (int i = 0; i < 31; ++i) {
    session.SendKey(EditSpacing(SpacingEdit::kCaretLeft), true);
  }
  EXPECT_EQ(session.SendKey(EditSpacing(SpacingEdit::kSplit), true).preedit,
            raw.substr(0, 32 * 3) + " " + raw.substr(32 * 3));
  std::string committed;
  TypeLetters(session, "rk", &committed);
  ASSERT_EQ(committed, raw.substr(0, 32 * 3) + " ");
  session.SendKey(
      {.kind = Kind::kBoundary, .candidate_action = CandidateAction::kCancel},
      true);
  EXPECT_EQ(session.SendKey({Kind::kEnter}, true).commit,
            raw.substr(32 * 3) + "가");
}

Key Number(uint8_t index) {
  return {.kind = Kind::kPhysical,
          .candidate_action = CandidateAction::kSelectNumber,
          .candidate_number = index};
}

class KoreanHanjaTest : public testing::TestWithTempUserProfile {
 protected:
  static std::string Read(const char* path) {
    namespace runfiles = rules_cc::cc::runfiles;
    const std::unique_ptr<runfiles::Runfiles> files(
        runfiles::Runfiles::CreateForTest());
    if (!files) {
      return {};
    }
    std::ifstream file(files->Rlocation(path), std::ios::binary);
    return {std::istreambuf_iterator<char>(file), {}};
  }

  void SetUp() override {
    // Keep the backing bytes alive for all session candidate operations.
    static const std::string hanja_data = Read("_main/hanja/hanja.bin");
    static const std::string symbol_data = Read("_main/hanja/symbols.bin");
    static const auto dictionary = hanja::Dictionary::Open(hanja_data);
    static const auto symbols = hanja::SymbolTable::Open(symbol_data);
    ASSERT_TRUE(dictionary);
    ASSERT_TRUE(symbols);
    request.dictionary = &*dictionary;
    request.symbols = &*symbols;
  }

  KoreanSession::Output Open(std::string_view reading, bool active = true) {
    request.reading = reading;
    return session.SendKey({Kind::kHanja}, active, &request);
  }

  void TypeHak() {
    session.SendKey(Physical(0x22), true);
    session.SendKey(Physical(0x25), true);
    session.SendKey(Physical(0x13), true);
  }

  KoreanSession session{KoreanLayout::kDubeolsik};
  KoreanSession::HanjaRequest request{.learn = true};
};

TEST_F(KoreanHanjaTest, NoSpaceHanjaConvertsOnlyFocusedSegment) {
  session.SetNoSpaceMode(true);
  auto output = TypeLetters(session, "gkrrydpeh");  // 학교에도
  ASSERT_TRUE(output.segmented_preedit);
  for (int i = 0; i < output.segmented_preedit->segment_size(); ++i) {
    session.SendKey(Focus(true), true);
  }
  for (int i = 1; i < output.segmented_preedit->segment_size(); ++i) {
    session.SendKey(EditSpacing(SpacingEdit::kJoin), true);
  }
  session.SendKey(EditSpacing(SpacingEdit::kCaretLeft), true);
  session.SendKey(EditSpacing(SpacingEdit::kCaretLeft), true);
  session.SendKey(EditSpacing(SpacingEdit::kSplit), true);
  ASSERT_EQ(session.Preedit(), "학교 에도");
  const std::string reading = session.FocusedNoSpaceReading();
  ASSERT_EQ(reading, "학교");
  EXPECT_TRUE(Open(reading).hanja_ui_only);
  ASSERT_NE(session.candidates(), nullptr);
  const std::string candidate = session.candidates()->front().text;
  const auto committed = session.SendKey({Kind::kEnter}, true);
  ASSERT_TRUE(committed.hanja_commit);
  EXPECT_EQ(committed.hanja_commit->original, "학교 에도");
  EXPECT_EQ(committed.commit, candidate + " 에도");
  EXPECT_TRUE(session.NoSpaceMode());
}

TEST_F(KoreanHanjaTest, LiveSyllableOffersAnnotatedHanjaAndCommits) {
  TypeHak();
  ASSERT_EQ(session.Preedit(), "학");
  auto opened = Open(session.Preedit());
  EXPECT_TRUE(opened.hanja_ui_only);
  EXPECT_EQ(opened.preedit, "학");
  ASSERT_NE(session.candidates(), nullptr);
  size_t i = 0;
  for (; i < session.candidates()->size(); ++i) {
    if ((*session.candidates())[i].text == "學") {
      break;
    }
  }
  ASSERT_LT(i, session.candidates()->size());
  EXPECT_EQ((*session.candidates())[i].annotation, "배울 학");
  for (size_t step = 0; step < i; ++step) {
    session.SendKey(
        {.kind = Kind::kBoundary, .candidate_action = CandidateAction::kNext},
        true);
  }
  const auto output = session.SendKey({Kind::kEnter}, true);
  EXPECT_EQ(output.commit, "學");
  ASSERT_TRUE(output.hanja_commit);
  EXPECT_EQ(output.hanja_commit->original, "학");
  EXPECT_FALSE(session.IsComposing());
  EXPECT_EQ(session.candidates(), nullptr);
}

TEST_F(KoreanHanjaTest, WholeWordPrecedesIndividualCharacterChoices) {
  EXPECT_TRUE(Open("학교").hanja_ui_only);
  ASSERT_NE(session.candidates(), nullptr);
  EXPECT_EQ(session.candidate_reading(), "학교");
  EXPECT_EQ(session.candidates()->front().text, "學校");
  auto result = session.SendKey(Number(0), true);
  ASSERT_TRUE(result.hanja_commit);
  EXPECT_EQ(result.commit, "學校");
}

TEST_F(KoreanHanjaTest, UnknownWordFallsBackOneSyllableAtATime) {
  EXPECT_TRUE(Open("학똠교").hanja_ui_only);
  ASSERT_NE(session.candidates(), nullptr);
  EXPECT_EQ(session.candidate_reading(), "학");
  const std::string first = session.candidates()->front().text;
  EXPECT_TRUE(session.SendKey(Number(0), true).hanja_ui_only);
  EXPECT_EQ(session.candidate_reading(), "교");
  ASSERT_NE(session.candidates(), nullptr);
  const std::string last = session.candidates()->front().text;
  const auto output = session.SendKey(Number(0), true);
  ASSERT_TRUE(output.hanja_commit);
  EXPECT_EQ(output.hanja_commit->original, "학똠교");
  EXPECT_EQ(output.commit, first + "똠" + last);
  EXPECT_EQ(output.hanja_commit->choices.size(), 2);
}

TEST_F(KoreanHanjaTest, WordCanBeSwitchedToIndividualCharactersAndCancelled) {
  TypeHak();
  ASSERT_TRUE(Open("학교").hanja_ui_only);
  ASSERT_TRUE(Open({}).hanja_ui_only);
  EXPECT_EQ(session.candidate_reading(), "학");
  EXPECT_TRUE(session.SendKey(Number(0), true).hanja_ui_only);
  const auto output = session.SendKey(
      {.kind = Kind::kBoundary, .candidate_action = CandidateAction::kCancel},
      true);
  EXPECT_TRUE(output.hanja_ui_only);
  EXPECT_EQ(output.preedit, "학");
  EXPECT_TRUE(output.commit.empty());
  EXPECT_FALSE(output.hanja_commit);
  EXPECT_EQ(session.candidates(), nullptr);
  EXPECT_EQ(session.SendKey({Kind::kEnter}, true).commit, "학");
}

TEST_F(KoreanHanjaTest, ConsonantSymbolsPageAndUsePageLocalNumber) {
  session.SendKey(Physical(0x13), true);
  EXPECT_TRUE(Open("ㄱ").hanja_ui_only);
  ASSERT_NE(session.candidates(), nullptr);
  ASSERT_GT(session.candidates()->size(), KoreanSession::kHanjaPageSize);
  EXPECT_EQ((*session.candidates())[1].text, "！");
  session.SendKey(
      {.kind = Kind::kBoundary, .candidate_action = CandidateAction::kNextPage},
      true);
  EXPECT_EQ(session.candidate_index(), KoreanSession::kHanjaPageSize);
  const std::string selected =
      (*session.candidates())[KoreanSession::kHanjaPageSize].text;
  const auto output = session.SendKey(Number(0), true);
  EXPECT_EQ(output.commit, selected);
  ASSERT_TRUE(output.hanja_commit);
  EXPECT_TRUE(output.hanja_commit->choices.empty());
}

TEST_F(KoreanHanjaTest, LearningPromotesExplicitSelectionAndIsOptional) {
  Open("사기");
  ASSERT_NE(session.candidates(), nullptr);
  ASSERT_GE(session.candidates()->size(), 2);
  const std::string default_candidate = session.candidates()->front().text;
  const auto learned = session.SendKey(Number(1), true);
  ASSERT_TRUE(learned.hanja_commit);
  ASSERT_EQ(learned.hanja_commit->choices.size(), 1);
  auto history = std::make_shared<hanja::History>();
  history->Remember(learned.hanja_commit->choices.front());
  request.history = history;
  request.learn = false;
  Open("사기");
  ASSERT_NE(session.candidates(), nullptr);
  EXPECT_EQ(session.candidates()->front().text, learned.commit);
  const auto read_only = session.SendKey(Number(0), true);
  ASSERT_TRUE(read_only.hanja_commit);
  EXPECT_TRUE(read_only.hanja_commit->choices.empty());

  request.history.reset();
  Open("사기");
  ASSERT_NE(session.candidates(), nullptr);
  EXPECT_EQ(session.candidates()->front().text, default_candidate);
}

TEST_F(KoreanHanjaTest, SensitiveScopeCannotOpenOrLearnCandidates) {
  request.learn = true;
  EXPECT_FALSE(Open("사기", false).consumed);
  EXPECT_EQ(session.candidates(), nullptr);
  Open("사기");
  ASSERT_NE(session.candidates(), nullptr);
  const auto output = session.SendKey(Number(1), false);
  EXPECT_FALSE(output.consumed);
  EXPECT_FALSE(output.hanja_commit);
  EXPECT_TRUE(output.commit.empty());
  EXPECT_EQ(session.candidates(), nullptr);
}

TEST_F(KoreanHanjaTest, NormalizesDecomposedAndMixedHangulForLookup) {
  for (const auto original : {"학교", "학교"}) {
    Open(original);
    ASSERT_NE(session.candidates(), nullptr);
    EXPECT_EQ(session.candidate_reading(), "학교");
    EXPECT_EQ(session.candidates()->front().text, "學校");
    EXPECT_FALSE(session.candidates()->front().annotation.empty());
    const auto output = session.SendKey(Number(0), true);
    ASSERT_TRUE(output.hanja_commit);
    EXPECT_EQ(output.hanja_commit->original, original);
    EXPECT_EQ(output.hanja_commit->choices.front().reading, "학교");
    EXPECT_EQ(output.commit, "學校");
  }
}

TEST_F(KoreanHanjaTest, PerCharacterKeepPreservesOriginalJamo) {
  Open("학교");
  Open({});
  ASSERT_NE(session.candidates(), nullptr);
  ASSERT_EQ(session.candidates()->back().text, "학");
  while (session.candidate_index() + 1 < session.candidates()->size()) {
    session.SendKey(
        {.kind = Kind::kBoundary, .candidate_action = CandidateAction::kNext},
        true);
  }
  EXPECT_TRUE(session.SendKey({Kind::kEnter}, true).hanja_ui_only);
  EXPECT_EQ(session.candidate_reading(), "교");
  const auto result = session.SendKey(Number(0), true);
  ASSERT_TRUE(result.hanja_commit);
  EXPECT_EQ(result.hanja_commit->choices.size(), 1);
  EXPECT_TRUE(result.commit.starts_with("학"));
}

TEST_F(KoreanHanjaTest, LayoutPendingEnterAndSpaceCommitOriginalHangul) {
  for (const auto key : {Key{Kind::kEnter}, Key{Kind::kSpace}}) {
    TypeHak();
    Open("학");
    ASSERT_NE(session.candidates(), nullptr);
    ASSERT_TRUE(session.DiscardStaleHanja());
    const auto result = session.SendKey(key, true);
    EXPECT_FALSE(result.hanja_commit);
    EXPECT_EQ(result.commit, key.kind == Kind::kEnter ? "학" : "학 ");
  }
}

TEST_F(KoreanHanjaTest, LayoutReappearingEnablesCandidatesAfterNewRequest) {
  TypeHak();
  Open("학");
  ASSERT_TRUE(session.DiscardStaleHanja());
  Open("학");
  session.MarkHanjaPresented();
  ASSERT_FALSE(session.DiscardStaleHanja());
  EXPECT_TRUE(session.SendKey({Kind::kEnter}, true).hanja_commit);
}

TEST_F(KoreanHanjaTest, EnterAndNumberSelectNewPageBeforeRendererReply) {
  for (const auto select : {Key{Kind::kEnter}, Number(1)}) {
    Open("ㄱ");
    ASSERT_NE(session.candidates(), nullptr);
    session.MarkHanjaPresented();
    ASSERT_FALSE(session.DiscardStaleHanja());
    EXPECT_TRUE(session
                    .SendKey({.kind = Kind::kBoundary,
                              .candidate_action = CandidateAction::kNextPage},
                             true)
                    .hanja_ui_only);
    ASSERT_EQ(session.candidate_index(), KoreanSession::kHanjaPageSize);
    const size_t index = session.candidate_index() + select.candidate_number;
    const auto expected = (*session.candidates())[index].text;

    // The renderer hasn't acknowledged page two.
    ASSERT_FALSE(session.DiscardStaleHanja());
    const auto result = session.SendKey(select, true);
    ASSERT_TRUE(result.hanja_commit);
    EXPECT_EQ(result.commit, expected);
  }
}

TEST_F(KoreanHanjaTest, ClearCancelsAnOpenPerCharacterConversion) {
  auto snapshot = hanja::History::Load();
  ASSERT_TRUE(snapshot.Save({{"학", "學"}}));
  request.history = std::make_shared<hanja::History>(hanja::History::Load());
  Open("학교");
  Open({});
  ASSERT_NE(session.candidates(), nullptr);
  ASSERT_EQ(session.candidates()->front().text, "學");
  EXPECT_TRUE(session.SendKey(Number(0), true).hanja_ui_only);
  EXPECT_EQ(session.candidate_reading(), "교");

  session.MarkHanjaPresented();
  EXPECT_TRUE(session.HanjaHistoryIsCurrent(true));
  EXPECT_FALSE(session.HanjaHistoryIsCurrent(false));
  ASSERT_TRUE(hanja::History::Clear());
  EXPECT_FALSE(session.HanjaHistoryIsCurrent(true));
  EXPECT_TRUE(session.DiscardStaleHanja());
  EXPECT_FALSE(session.SendKey({Kind::kEnter}, true).hanja_commit);
  EXPECT_TRUE(hanja::History::Load().Preferred("학").empty());
}

using HanjaHistoryTest = testing::TestWithTempUserProfile;

TEST_F(HanjaHistoryTest, PersistsLatestChoiceAndCanBeCleared) {
  EXPECT_TRUE(hanja::History::Load().Preferred("사기").empty());
  const auto initial = hanja::History::Load();
  ASSERT_TRUE(initial.Save({{"사기", "詐欺"}, {"학교", "學校"}}));
  ASSERT_TRUE(initial.Save({{"사기", "士氣"}}));
  const auto history = hanja::History::Load();
  EXPECT_EQ(history.Preferred("사기"), "士氣");
  EXPECT_EQ(history.Preferred("학교"), "學校");
  ASSERT_TRUE(hanja::History::Clear());
  EXPECT_TRUE(hanja::History::Load().Preferred("사기").empty());
}

TEST_F(HanjaHistoryTest, ClearDiscardsSnapshotsHeldByOtherEditors) {
  auto first_editor = hanja::History::Load();
  ASSERT_TRUE(first_editor.Save({{"학", "學"}}));
  const auto open_conversion = hanja::History::Load();
  ASSERT_EQ(open_conversion.Preferred("학"), "學");

  ASSERT_TRUE(hanja::History::Clear());
  EXPECT_FALSE(open_conversion.IsCurrent());
  ASSERT_TRUE(open_conversion.Save({{"학", "鶴"}, {"교", "校"}}));
  const auto new_conversion = hanja::History::Load();
  EXPECT_TRUE(new_conversion.IsCurrent());
  EXPECT_TRUE(new_conversion.Preferred("학").empty());
  EXPECT_TRUE(new_conversion.Preferred("교").empty());
  ASSERT_TRUE(new_conversion.Save({{"교", "交"}}));
  EXPECT_EQ(hanja::History::Load().Preferred("교"), "交");
}

#ifdef _WIN32
TEST_F(HanjaHistoryTest, SharedPasswordInitializationHonorsProfileLock) {
  ProcessMutex existing_writer("encrypt-key");
  ASSERT_TRUE(existing_writer.Lock());
  std::string password;
  EXPECT_FALSE(PasswordManager::GetPassword(&password));
  EXPECT_TRUE(existing_writer.UnLock());
  ASSERT_TRUE(PasswordManager::GetPassword(&password));
  std::string readback;
  ASSERT_TRUE(PasswordManager::GetPassword(&readback));
  EXPECT_EQ(readback, password);
}
#endif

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

TEST(KoreanEditTest, HanjaWriteRefusedBeforeFocusRoundTripCannotRetry) {
  auto session = WithDalk();
  KoreanSession::Output output;
  output.commit = "學";
  output.hanja_commit.emplace("닭", std::vector<hanja::Choice>{});
  KoreanEdit edit(std::move(session), std::move(output), true);
  FakeTextStore host;
  host.blocked = EditStep::kReplace;
  const int selection_focus = 1;
  int live_focus = selection_focus;
  const auto matches_focus = [&] { return live_focus == selection_focus; };
  const auto apply = [&](EditStep step) { return host.Apply(edit, step); };
  ASSERT_EQ(edit.Run(apply, matches_focus), EditResult::kRetry);
  live_focus = 3;  // A -> B -> A, with the same text and selection.
  host.blocked.reset();
  EXPECT_EQ(edit.Run(apply, matches_focus), EditResult::kInvalidated);
  EXPECT_FALSE(edit.applied_text());
  EXPECT_EQ(host.text, "닭");
  EXPECT_EQ(host.calls, (std::vector<std::string>{"blocked"}));
}

TEST(KoreanEditTest,
     HanjaCaretRetryDoesNotMoveNewSelectionAfterFocusRoundTrip) {
  auto session = WithDalk();
  KoreanSession::Output output;
  output.commit = "學";
  output.hanja_commit.emplace("닭", std::vector<hanja::Choice>{});
  KoreanEdit edit(std::move(session), std::move(output), true);
  FakeTextStore host;
  host.reject_caret = true;
  bool matches = true;
  const auto matches_focus = [&] { return matches; };
  const auto apply = [&](EditStep step) { return host.Apply(edit, step); };
  ASSERT_EQ(edit.Run(apply, matches_focus), EditResult::kRetry);
  matches = false;
  host.reject_caret = false;
  EXPECT_EQ(edit.Run(apply, matches_focus), EditResult::kApplied);
  EXPECT_TRUE(edit.owns_key());
  EXPECT_EQ(host.text, "學");
  EXPECT_EQ(host.calls,
            (std::vector<std::string>{"replace", "caret denied", "end"}));
}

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
