// Copyright 2026, mozc-ko contributors.
// SPDX-License-Identifier: BSD-3-Clause

#include "session/korean_session.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <fstream>
#include <initializer_list>
#include <iostream>
#include <iterator>
#include <memory>
#include <optional>
#include <random>
#include <sstream>
#include <string>
#include <string_view>
#include <thread>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

#ifdef _WIN32
#include "base/password_manager.h"
#endif
#include "base/file_util.h"
#include "base/process_mutex.h"
#include "base/system_util.h"
#include "hangul/jamo.h"
#include "hangul/layout.h"
#include "hangul/layout.pb.h"
#include "hanja/dictionary.h"
#include "hanja/history.h"
#include "rules_cc/cc/runfiles/runfiles.h"
#include "session/korean_edit.h"
#include "session/korean_hanja_rank.h"
#include "testing/gunit.h"
#include "testing/mozctest.h"

namespace mozc {
namespace {

TEST(KoreanSessionTest, SelectsSecondSpacingCandidateAsAWholeReplacement) {
  KoreanSession session(KoreanLayout::kDubeolsik);
  const std::string original = "학교에갑니다";
  ASSERT_TRUE(session.StartSpacingReconversion(original));
  ASSERT_TRUE(session.HasSpacingCandidates());
  ASSERT_EQ(session.candidates()->size(), 2);
  const std::string expected = session.candidates()->at(1).text;
  session.MarkHanjaPresented();
  const auto output = session.SendKey(
      {.kind = KoreanSession::Key::Kind::kPhysical,
       .candidate_action = KoreanSession::Key::CandidateAction::kSelectNumber,
       .candidate_number = 1},
      true);
  ASSERT_TRUE(output.hanja_commit);
  EXPECT_EQ(output.hanja_commit->original, original);
  EXPECT_TRUE(output.hanja_commit->choices.empty());
  EXPECT_EQ(output.commit, expected);
  EXPECT_FALSE(session.HasSpacingCandidates());
}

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

TEST(KoreanSessionTest, HeldWordDefersStableSyllablesUntilBoundary) {
  KoreanSession session(KoreanLayout::kDubeolsik);
  session.SetHeldWordMode(true);
  for (const uint8_t scan : {0x22, 0x25, 0x13, 0x13, 0x15}) {
    const auto output = session.SendKey(Physical(scan), true);
    EXPECT_TRUE(output.consumed);
    EXPECT_TRUE(output.commit.empty());
  }
  EXPECT_EQ(session.Preedit(), "학교");
  const auto space = session.SendKey({.kind = Kind::kSpace}, true);
  EXPECT_EQ(space.commit, "학교 ");
  EXPECT_TRUE(space.preedit.empty());
}

TEST(KoreanSessionTest, HeldWordBackspaceCrossesHeldSyllables) {
  KoreanSession session(KoreanLayout::kDubeolsik);
  session.SetHeldWordMode(true);
  for (const uint8_t scan : {0x22, 0x25, 0x13, 0x13, 0x15}) {
    ASSERT_TRUE(session.SendKey(Physical(scan), true).consumed);
  }
  ASSERT_EQ(session.Preedit(), "학교");
  EXPECT_EQ(session.SendKey({.kind = Kind::kBackspace}, true).preedit, "학ㄱ");
  EXPECT_EQ(session.SendKey({.kind = Kind::kBackspace}, true).preedit, "학");
  EXPECT_EQ(session.SendKey({.kind = Kind::kBackspace}, true).preedit, "하");
  const auto enter = session.SendKey({.kind = Kind::kEnter}, true);
  EXPECT_EQ(enter.commit, "하");
}

TEST(KoreanSessionTest, HeldWordIsBoundedAndWrittenInOrder) {
  KoreanSession held(KoreanLayout::kDubeolsik);
  KoreanSession plain(KoreanLayout::kDubeolsik);
  held.SetHeldWordMode(true);
  std::string held_text;
  std::string plain_text;
  size_t flushes = 0;
  for (int i = 0; i < 200; ++i) {
    const auto output = held.SendKey(Physical(0x13), true);
    ASSERT_TRUE(output.consumed);
    ASSERT_LE(output.preedit.size(), 192u) << "the held word stays bounded";
    if (!output.commit.empty()) {
      ++flushes;
      held_text += output.commit;
    }
    plain_text += plain.SendKey(Physical(0x13), true).commit;
  }
  EXPECT_GT(flushes, 0) << "a long run is flushed before its boundary";
  held_text += held.SendKey({.kind = Kind::kSpace}, true).commit;
  plain_text += plain.SendKey({.kind = Kind::kSpace}, true).commit;
  EXPECT_EQ(held_text, plain_text);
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

TEST(KoreanSessionTest, KukgyuLayoutIsSelectableAndUsesItsKeymap) {
  KoreanSession::PrepareLayouts();
  KoreanSession session(KoreanLayout::kDubeolsikKukgyu);
  const Step steps[] = {
      {Physical(0x14), "ㅎ"},    // T
      {Physical(0x24), "하"},    // J
      {Physical(0x21), "한"},    // F
      {{Kind::kSpace}, "", "한 "},
      {Physical(0x1F), "ㄱ"},    // S
      {Physical(0x26), "그"},    // L
      {Physical(0x13), "글"},    // R
      {Physical(0x12), "ㄷ", "글"},  // E starts the next syllable
      {Physical(0x24), "다"},    // J
      {Physical(0x13), "달"},    // R
      {Physical(0x1F), "닭"},    // S: ㄹ+ㄱ = ㄺ
      {Physical(0x1F, true), "ㄲ", "닭"},  // Shift+S starts the next syllable
      {Physical(0x14), "ㅎ", "ㄲ"},        // T
      {Physical(0x24), "하"},              // J
      {Physical(0x1F), "학"},              // S: ㄱ final
      {{Kind::kEnter}, "", "학"},
  };
  for (const Step& step : steps) {
    CheckStep(session, step);
  }
}

TEST(KoreanSessionTest, FirstKeyUsesPreparedLayoutOrBuiltinFallback) {
  KoreanSession::PrepareLayouts();
  const auto custom = hangul::LoadLayout(R"(
    id: "example" base: "dubeolsik"
    key { key: "KeyR" jamo: "Lㄴ" }
  )");
  ASSERT_TRUE(custom.ok()) << custom.status();
  KoreanSession custom_session(KoreanLayout::kDubeolsik);
  custom_session.SetInputMethod(KoreanLayout::kDubeolsik, {}, *custom);
  CheckStep(custom_session, {Physical(0x13), "ㄴ"});

  KoreanSession fallback(KoreanLayout::kDubeolsik);
  fallback.SetInputMethod(KoreanLayout::kDubeolsik, {}, nullptr);
  CheckStep(fallback, {Physical(0x13), "ㄱ"});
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


TEST(KoreanNoSpaceTest, BackspaceUndoesOnlyNewAutomaticSpaceOnce) {
  KoreanSession session(KoreanLayout::kDubeolsik);
  session.SetNoSpaceMode(true);
  constexpr std::string_view keys = "dhsmfskfTlrkwhgdkdy";
  KoreanSession::Output output;
  bool automatic_space = false;
  for (char letter : keys) {
    const bool shift = letter >= 'A' && letter <= 'Z';
    output = session.SendKey(
        Physical(kLetterScans[letter - (shift ? 'A' : 'a')], shift), true);
    automatic_space = output.preedit.find(' ') != std::string::npos;
    if (automatic_space) break;
  }
  ASSERT_TRUE(automatic_space);
  const auto spaces = [](std::string_view text) {
    return std::count(text.begin(), text.end(), ' ');
  };
  const std::string raw = session.RawNoSpacePreedit();
  const size_t before_spaces = spaces(output.preedit);

  const auto undo = session.SendKey({Kind::kBackspace}, true);
  EXPECT_TRUE(undo.consumed);
  EXPECT_TRUE(undo.commit.empty());
  EXPECT_EQ(session.RawNoSpacePreedit(), raw);
  EXPECT_EQ(spaces(undo.preedit), before_spaces - 1);

  session.SendKey({Kind::kBackspace}, true);
  EXPECT_NE(session.RawNoSpacePreedit(), raw);
}

TEST(KoreanNoSpaceTest, RepeatedBoundaryUndoIsLearnedAsAJoin) {
  const auto clear_history = [] {
    for (int attempt = 0; attempt < 100; ++attempt) {
      if (KoreanSuggestionModel::ClearHistory()) return true;
      std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    return false;
  };
  constexpr std::string_view keys = "dhsmfskfTlrkwhgdkdy";
  const auto type_until_space = [&keys](KoreanSession& session) {
    KoreanSession::Output output;
    for (char letter : keys) {
      const bool shift = letter >= 'A' && letter <= 'Z';
      output = session.SendKey(
          Physical(kLetterScans[letter - (shift ? 'A' : 'a')], shift), true);
      if (output.preedit.find(' ') != std::string::npos) break;
    }
    return output;
  };
  const auto spaces = [](std::string_view text) {
    return std::count(text.begin(), text.end(), ' ');
  };

  KoreanSession session(KoreanLayout::kDubeolsik);
  session.SetNoSpaceMode(true);
  session.EnableSuggestions(
      {.spacing = true, .learning = true});
  ASSERT_TRUE(clear_history());
  ASSERT_TRUE(KoreanSuggestionModel::WaitForHistorySaveForTest());
  const auto first = type_until_space(session);
  ASSERT_NE(first.preedit.find(' '), std::string::npos);
  const size_t learned_spaces = spaces(first.preedit);
  const auto first_undo = session.SendKey({Kind::kBackspace}, true);
  ASSERT_EQ(spaces(first_undo.preedit), learned_spaces - 1);
  session.SendKey({.kind = Kind::kEnter}, true);
  ASSERT_TRUE(KoreanSuggestionModel::WaitForHistorySaveForTest());

  session.Reset();
  session.SetNoSpaceMode(true);
  const auto second = type_until_space(session);
  ASSERT_EQ(spaces(second.preedit), learned_spaces);
  const auto second_undo = session.SendKey({Kind::kBackspace}, true);
  ASSERT_EQ(spaces(second_undo.preedit), learned_spaces - 1);
  session.SendKey({.kind = Kind::kEnter}, true);
  ASSERT_TRUE(KoreanSuggestionModel::WaitForHistorySaveForTest());

  session.Reset();
  session.SetNoSpaceMode(true);
  const auto learned = type_until_space(session);
  ASSERT_LT(6, learned.preedit.size());
  EXPECT_NE(learned.preedit[6], ' ');
  EXPECT_TRUE(clear_history());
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

TEST(KoreanNoSpaceTest, KeepsLongInputEditableUntilSyllableLimit) {
  KoreanSession session(KoreanLayout::kDubeolsik);
  session.SetNoSpaceMode(true);
  constexpr size_t kLimit = KoreanSession::kMaxNoSpaceSyllables;
  std::string keys;
  for (size_t i = 0; i < kLimit - 2; ++i) keys += "rk";
  std::string committed;
  TypeLetters(session, keys + "rks", &committed);
  const auto jamo = TypeLetters(session, "e", &committed);
  EXPECT_TRUE(committed.empty());
  EXPECT_EQ(session.RawNoSpacePreedit().size(), kLimit * 3);
  EXPECT_TRUE(jamo.preedit.ends_with("간ㄷ") ||
              jamo.preedit.ends_with("간 ㄷ"));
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
  constexpr size_t kPadding = KoreanSession::kMaxNoSpaceSyllables - 64;
  constexpr size_t kStableGaps = kPadding + 58;
  for (size_t i = 0; i < kPadding; ++i) TypeLetters(session, "rk");
  const auto before = TypeLetters(session, kKeys.substr(0, kKeys.size() - 1));
  const std::string frozen = Decisions(before.preedit, kStableGaps);
  ASSERT_EQ(frozen.substr(kPadding + 49, 2), "10");  // 강의 실청소가
  std::string committed;
  const auto after = TypeLetters(session, "l", &committed);
  ASSERT_FALSE(committed.empty());
  EXPECT_EQ(Decisions(committed + after.preedit, kStableGaps), frozen);
  const auto escaped = session.SendKey(
      {.kind = Kind::kBoundary, .candidate_action = CandidateAction::kCancel},
      true);
  EXPECT_EQ(escaped.preedit, session.RawNoSpacePreedit());
  EXPECT_EQ(session.SendKey({Kind::kEnter}, true).commit, escaped.preedit);
  EXPECT_EQ(Decisions(committed + escaped.preedit, kStableGaps),
            Decisions(committed, kStableGaps));
}

TEST(KoreanNoSpaceTest, PinnedJoinsSurviveMultipleCutsWithoutAddedSpaces) {
  KoreanSession session(KoreanLayout::kDubeolsik);
  session.SetNoSpaceMode(true);
  std::string keys, raw;
  for (size_t i = 1; i < KoreanSession::kMaxNoSpaceSyllables; ++i) {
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
  std::string expected = raw;
  for (int i = 0; i < 25; ++i) expected += "가";
  EXPECT_EQ(committed + session.SendKey({Kind::kEnter}, true).commit, expected);
}

TEST(KoreanNoSpaceTest, RolloverCommitsThePinnedSeparatorExactlyOnce) {
  KoreanSession session(KoreanLayout::kDubeolsik);
  session.SetNoSpaceMode(true);
  std::string keys, raw;
  for (size_t i = 1; i < KoreanSession::kMaxNoSpaceSyllables; ++i) {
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
  for (size_t i = 33; i < KoreanSession::kMaxNoSpaceSyllables; ++i) {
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

TEST_F(KoreanHanjaTest, SeededLongKeySequences) {
  constexpr unsigned kSeed = 0x53455353;
  constexpr Key kEscape{.kind = Kind::kBoundary,
                        .candidate_action = CandidateAction::kCancel};
  constexpr Key kCommands[] = {
      {Kind::kHanja},
      {Kind::kSpace},
      {Kind::kEnter},
      {Kind::kToggle},
      {Kind::kToggleNoSpace},
      {Kind::kBackspace},
      kEscape,
      {.kind = Kind::kBoundary, .candidate_action = CandidateAction::kNext},
  };
  constexpr uint8_t kOnsets[] = {0x13, 0x1F, 0x20, 0x22};  // R S D G
  constexpr uint8_t kVowels[] = {0x24, 0x25, 0x26};        // J K L
  KoreanSession::PrepareHanjaModels();
  request.learn = false;
  for (const auto layout :
       {KoreanLayout::kDubeolsik, KoreanLayout::kSebeolsik390,
        KoreanLayout::kSebeolsikFinal, KoreanLayout::kDubeolsikOld,
        KoreanLayout::kSebeolsikOld}) {
    SCOPED_TRACE(static_cast<int>(layout));
    session.SetInputMethod(layout, {});
    session.SetNoSpaceMode(true);
    session.SetNoSpaceToggleEnabled(true);
    std::mt19937 random(kSeed);
    bool active = true;
    bool committed_no_space_prefix = false;
    int hanja_offers = 0;
    for (int i = 0; i < 4096; ++i) {
      // Include long stretches without commit keys, as well as short,
      // repeatable Hanja sequences amid the random transitions.
      const uint8_t scan = kLetterScans[random() % std::size(kLetterScans)];
      const bool shift = random() % 5 == 0;
      const bool repeat = random() % 12 == 0;
      Key key = Physical(scan, shift, repeat);
      auto key_request = request;
      if (const int phase = i % 512; phase == 0) {
        key = {Kind::kEnter};
      } else if (phase == 1) {
        key = {Kind::kHanja};
        key_request.reading = "학교";
      } else if (phase == 2) {
        key = i == 2 ? kEscape : kCommands[random() % std::size(kCommands)];
      } else if (layout == KoreanLayout::kDubeolsik && i < 396) {
        // Alternating onsets and vowels creates a long no-space composition
        // that must cross the partial-commit boundary before Backspace.
        key = i % 2 == 1 ? Physical(kOnsets[random() % std::size(kOnsets)])
                         : Physical(kVowels[random() % std::size(kVowels)]);
      } else if (layout == KoreanLayout::kDubeolsik && i < 400) {
        key = Physical(i % 2 == 0 ? 0x13 : 0x25);  // End with R K R K.
      } else if (layout == KoreanLayout::kDubeolsik && i == 400) {
        ASSERT_TRUE(committed_no_space_prefix);
        ASSERT_TRUE(session.HasNoSpacePreedit());
        key = {Kind::kBackspace};
      } else if (phase >= 256 && random() % 4 == 0) {
        key = kCommands[random() % std::size(kCommands)];
      }
      SCOPED_TRACE(i);
      SCOPED_TRACE(kSeed);
      const bool was_composing = session.IsComposing();
      const bool had_hanja = session.HasHanja();
      const bool check_long_backspace =
          layout == KoreanLayout::kDubeolsik && i == 400;
      std::string expected_raw;
      std::string before_long_backspace;
      if (check_long_backspace) {
        before_long_backspace = session.RawNoSpacePreedit();
        expected_raw = before_long_backspace;
        constexpr std::string_view kLastSyllable = "가";
        ASSERT_TRUE(expected_raw.ends_with(kLastSyllable));
        expected_raw.resize(expected_raw.size() - kLastSyllable.size());
        expected_raw += "ㄱ";
      }
      std::string reading;
      if (key.kind == Kind::kHanja && key_request.reading.empty() && active) {
        reading = session.HasNoSpacePreedit() ? session.FocusedNoSpaceReading()
                                              : session.Preedit();
        key_request.reading = reading;
      }
      const auto output = session.SendKey(key, active, &key_request);
      if (key.kind == Kind::kBackspace) {
        ASSERT_TRUE(output.commit.empty());
        if (active && was_composing) ASSERT_TRUE(output.consumed);
      }
      if (check_long_backspace) {
        if (session.RawNoSpacePreedit() == before_long_backspace) {
          // The first Backspace undid a newly shown automatic space. The next
          // one must resume ordinary syllable deletion.
          const auto second = session.SendKey(key, active, &key_request);
          ASSERT_TRUE(second.commit.empty());
          ASSERT_TRUE(second.consumed);
        }
        ASSERT_EQ(session.RawNoSpacePreedit(), expected_raw);
      }
      if (key.candidate_action == CandidateAction::kCancel && had_hanja) {
        ASSERT_FALSE(session.HasHanja());
        ASSERT_TRUE(output.commit.empty());
      }
      if (i < 400 && output.segmented_preedit && !output.commit.empty()) {
        committed_no_space_prefix = true;
      }
      if (output.toggle) active = !active;
      if (key.kind == Kind::kHanja && session.HasHanja()) {
        ++hanja_offers;
        session.MarkHanjaPresented();
      }
      ASSERT_TRUE(hangul::DecodeUtf8(output.commit));
      const auto decoded = hangul::DecodeUtf8(output.preedit);
      ASSERT_TRUE(decoded);
      if (output.segmented_preedit) {
        std::string joined;
        for (const auto& segment : output.segmented_preedit->segment()) {
          const auto text = hangul::DecodeUtf8(segment.value());
          ASSERT_TRUE(text);
          ASSERT_EQ(text->size(), segment.value_length());
          joined += segment.value();
        }
        ASSERT_EQ(joined, output.preedit);
        ASSERT_LE(output.segmented_preedit->cursor(), decoded->size());
      }
      if (const auto* candidates = session.candidates(); candidates) {
        ASSERT_LT(session.candidate_index(), candidates->size());
        for (const auto& row : *candidates) {
          ASSERT_TRUE(hangul::DecodeUtf8(row.text));
          ASSERT_TRUE(hangul::DecodeUtf8(row.annotation));
        }
      }
    }
    EXPECT_GT(hanja_offers, 0);
    session.Reset();
  }
}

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

TEST_F(KoreanHanjaTest,
       NounSpanPreservesOriginalUnconvertedBytesAndLearnsNoun) {
  // NFD suffix must survive unchanged when the target is normalized for lookup.
  const std::string original = "학교에서";
  ASSERT_TRUE(Open(original).hanja_ui_only);
  ASSERT_NE(session.candidates(), nullptr);
  EXPECT_EQ(session.candidate_reading(), "학교");
  EXPECT_EQ(session.candidates()->front().text, "學校");
  const auto result = session.SendKey(Number(0), true);
  ASSERT_TRUE(result.hanja_commit);
  EXPECT_EQ(result.commit, "學校에서");
  EXPECT_EQ(result.hanja_commit->original, original);
  ASSERT_EQ(result.hanja_commit->choices.size(), 1);
  EXPECT_EQ(result.hanja_commit->choices.front().reading, "학교");
  EXPECT_EQ(result.hanja_commit->choices.front().text, "學校");
}

TEST_F(KoreanHanjaTest, HanjaCyclesCompoundSpansAndPerCharacterMode) {
  ASSERT_TRUE(Open("학교생활").hanja_ui_only);
  EXPECT_EQ(session.candidate_reading(), "학교생활");
  EXPECT_EQ(session.SendKey(Number(0), true).commit, "學校生活");

  ASSERT_TRUE(Open("학교생활").hanja_ui_only);
  Open({});
  EXPECT_EQ(session.candidate_reading(), "학교");
  Open({});
  EXPECT_EQ(session.candidate_reading(), "생활");
  Open({});
  EXPECT_EQ(session.candidate_reading(), "학");
  Open({});
  EXPECT_EQ(session.candidate_reading(), "학교생활");
  session.CancelHanja();

  ASSERT_TRUE(Open("학교생활에서").hanja_ui_only);
  EXPECT_EQ(session.candidate_reading(), "학교");
  Open({});
  EXPECT_EQ(session.candidate_reading(), "생활");
  Open({});
  EXPECT_EQ(session.candidate_reading(), "학");
  Open({});
  EXPECT_EQ(session.candidate_reading(), "학교");
  Open({});
  ASSERT_NE(session.candidates(), nullptr);
  EXPECT_EQ(session.candidate_reading(), "생활");
  EXPECT_EQ(session.SendKey(Number(0), true).commit, "학교生活에서");
}

TEST_F(KoreanHanjaTest, ContextRanksWithHistoryAndFallsBackOnUncertainty) {
  auto history = std::make_shared<hanja::History>();
  history->Remember({"사기", "士氣"});
  request.history = history;
  request.right_context = " 혐의를 조사했다";
  ASSERT_TRUE(Open("사기를").hanja_ui_only);
  ASSERT_NE(session.candidates(), nullptr);
  EXPECT_EQ(session.candidates()->front().text, "詐欺");
  session.CancelHanja();
  request.left_context = "부대 ";
  ASSERT_TRUE(Open("사기를").hanja_ui_only);
  ASSERT_NE(session.candidates(), nullptr);
  EXPECT_EQ(session.candidates()->front().text, "士氣");
  session.CancelHanja();
  request.left_context = "부대\n";
  request.right_context = {};
  request.history.reset();
  ASSERT_TRUE(Open("사기를").hanja_ui_only);
  ASSERT_NE(session.candidates(), nullptr);
  EXPECT_EQ(session.candidates()->front().text,
            request.dictionary->LookupExact("사기").front().text);
}

TEST_F(KoreanHanjaTest, NoHistoryRequestMakesNoLearningChoices) {
  request.learn = false;
  ASSERT_TRUE(Open("학교에서").hanja_ui_only);
  const auto output = session.SendKey(Number(0), true);
  ASSERT_TRUE(output.hanja_commit);
  EXPECT_EQ(output.commit, "學校에서");
  EXPECT_TRUE(output.hanja_commit->choices.empty());
  EXPECT_EQ(output.hanja_commit->history, nullptr);
}

TEST_F(KoreanHanjaTest, ContextUsesDistanceAndInflectedPredicates) {
  auto history = std::make_shared<hanja::History>();
  history->Remember({"방문", "訪問"});
  request.history = history;
  // The learned cue 닫히 is the VV stem of 닫히지, two eojeol away.
  request.right_context = " 아직 닫히지 않았다.";
  Open("방문");
  ASSERT_NE(session.candidates(), nullptr);
  EXPECT_EQ(session.candidates()->front().text, "房門");
  session.CancelHanja();

  // A period between the reading and cue prevents promotion.
  request.right_context = ". 아직 닫히지 않았다.";
  Open("방문");
  ASSERT_NE(session.candidates(), nullptr);
  EXPECT_EQ(session.candidates()->front().text, "訪問");
}

TEST_F(KoreanHanjaTest, NearbySurfaceCueWinsOverTwoDistantCues) {
  request.left_context = "연승과 패배 이후 ";
  request.right_context = " 혐의가 제기됐다.";
  Open("사기");
  ASSERT_NE(session.candidates(), nullptr);
  EXPECT_EQ(session.candidates()->front().text, "詐欺");
}

TEST_F(KoreanHanjaTest, ConjugatingAnAuthoredCuePreservesItsSense) {
  request.left_context = "과거 ";
  for (const std::string_view predicate : {" 확인했다.", " 확인했어요."}) {
    SCOPED_TRACE(predicate);
    request.right_context = predicate;
    Open("병력을");
    ASSERT_EQ(session.candidate_reading(), "병력");
    ASSERT_NE(session.candidates(), nullptr);
    EXPECT_EQ(session.candidates()->front().text, "病歷");
    session.CancelHanja();
  }
}

TEST_F(KoreanHanjaTest, WeakCueFallsBackToFrequencyPrior) {
  // 밝혔다 supports 立場, but at distance 3 it scores only 8. A weak cue
  // must not suppress the frequency prior and leave the dictionary order.
  const auto words = HanjaContextWords("밝혔다 어제 관계자들이 ", {});
  std::vector<KoreanSuggestion> rows;
  for (const auto& candidate : request.dictionary->LookupExact("입장")) {
    if (std::ranges::find(rows, candidate.text, &KoreanSuggestion::text) ==
        rows.end()) {
      rows.push_back({std::string(candidate.text), {}});
    }
  }
  ASSERT_GE(rows.size(), 2);
  auto frequency = rows;
  RankHanjaByFrequency("입장", frequency);
  ASSERT_EQ(frequency.front().text, "立場");
  RankHanjaByContext("입장", words, false, rows);
  EXPECT_EQ(rows.front().text, frequency.front().text);
}

TEST_F(KoreanHanjaTest, ContextCanMatchTopicsWithoutRegisteredSurfaceCues) {
  request.right_context = " 경찰이 수사를 시작했다.";
  EXPECT_FALSE(HasHanjaSurfaceCue(
      "사기", HanjaContextWords({}, request.right_context), false));
  Open("사기");
  ASSERT_NE(session.candidates(), nullptr);
  EXPECT_EQ(session.candidates()->front().text, "詐欺");
  session.CancelHanja();
  request.right_context = " 경찰이 말했다.";
  Open("사기");
  ASSERT_NE(session.candidates(), nullptr);
  EXPECT_EQ(session.candidates()->front().text, "士氣");
}

TEST_F(KoreanHanjaTest, StrongFrequencyPriorRespectsHistoryAndContextPolicy) {
  request.right_context = " 하나만 챙겼다.";
  Open("우산");
  ASSERT_NE(session.candidates(), nullptr);
  EXPECT_EQ(session.candidates()->front().text, "雨傘");
  session.CancelHanja();

  auto history = std::make_shared<hanja::History>();
  history->Remember({"우산", "雨霰"});
  request.history = history;
  Open("우산");
  ASSERT_NE(session.candidates(), nullptr);
  EXPECT_EQ(session.candidates()->front().text, "雨霰");
  session.CancelHanja();

  request.history.reset();
  request.right_context = {};
  Open("우산");
  ASSERT_NE(session.candidates(), nullptr);
  EXPECT_EQ(session.candidates()->front().text,
            request.dictionary->LookupExact("우산").front().text);
}

TEST_F(KoreanHanjaTest, AuthoredContextHasAtLeast200DictionaryHomophones) {
  std::unordered_map<std::string, std::unordered_set<std::string>> senses;
  std::istringstream input(Read("_main/hanja/context_examples.tsv"));
  for (std::string line; std::getline(input, line);) {
    if (line.empty() || line.starts_with('#')) continue;
    SCOPED_TRACE(line);
    std::istringstream fields(line);
    std::string reading;
    std::string spelling;
    std::string sentence;
    ASSERT_TRUE(std::getline(fields, reading, '\t'));
    ASSERT_TRUE(std::getline(fields, spelling, '\t'));
    ASSERT_TRUE(std::getline(fields, sentence));
    ASSERT_TRUE(senses[reading].insert(spelling).second);
    const auto items = request.dictionary->LookupExact(reading);
    EXPECT_NE(std::ranges::find(items, spelling, &hanja::Candidate::text),
              items.end());
    const auto open = sentence.find('[');
    ASSERT_NE(open, std::string::npos);
    const auto close = sentence.find(']', open + 1);
    ASSERT_NE(close, std::string::npos);
    ASSERT_GT(close, open + 1);
    const std::string context =
        " " + sentence.substr(open + 1, close - open - 1);
    request.right_context = context;
    Open(reading);
    request.right_context = {};
    for (size_t i = 0;
         i < reading.size() && session.candidate_reading() != reading; ++i) {
      Open({});
    }
    ASSERT_EQ(session.candidate_reading(), reading);
    ASSERT_NE(session.candidates(), nullptr);
    EXPECT_EQ(session.candidates()->front().text, spelling);
    session.CancelHanja();
  }
  EXPECT_GE(std::ranges::count_if(
                senses,
                [](const auto& reading) { return reading.second.size() >= 2; }),
            200);
}

TEST_F(KoreanHanjaTest, ExpandedTrainingIsDictionaryBackedAndDocumentDisjoint) {
  std::unordered_set<std::string> held_out;
  std::istringstream evaluation(
      Read("_main/session/testdata/hanja_document_eval.tsv"));
  for (std::string line; std::getline(evaluation, line);) {
    if (line.empty() || line.starts_with('#')) continue;
    auto sentence = line.substr(line.rfind('\t') + 1);
    std::erase(sentence, '{');
    std::erase(sentence, '}');
    EXPECT_TRUE(held_out.insert(std::move(sentence)).second);
  }
  std::unordered_map<std::string, std::unordered_set<std::string>> readings;
  std::unordered_set<std::string> sentences;
  for (const char* file : {"_main/hanja/context_examples.tsv",
                           "_main/hanja/context_expansion.tsv"}) {
    std::istringstream training(Read(file));
    for (std::string line; std::getline(training, line);) {
      if (line.empty() || line.starts_with('#')) continue;
      SCOPED_TRACE(line);
      std::istringstream fields(line);
      std::string reading, spelling, sentence;
      ASSERT_TRUE(std::getline(fields, reading, '\t'));
      ASSERT_TRUE(std::getline(fields, spelling, '\t'));
      ASSERT_TRUE(std::getline(fields, sentence));
      ASSERT_NE(sentence.find('['), std::string::npos);
      ASSERT_NE(sentence.find(']'), std::string::npos);
      std::erase(sentence, '[');
      std::erase(sentence, ']');
      EXPECT_NE(sentence.find(reading), std::string::npos);
      EXPECT_TRUE(sentences.insert(sentence).second);
      EXPECT_FALSE(held_out.contains(sentence));
      const auto candidates = request.dictionary->LookupExact(reading);
      EXPECT_NE(std::ranges::find(candidates, spelling, &hanja::Candidate::text),
                candidates.end());
      readings[reading].insert(spelling);
    }
  }
  EXPECT_GE(sentences.size(), 1000);
  EXPECT_GE(std::ranges::count_if(
                readings, [](const auto& item) { return item.second.size() > 1; }),
            300);
}

TEST_F(KoreanHanjaTest, MeasuresDocumentHoldoutRanking) {
  std::istringstream data(Read("_main/session/testdata/hanja_document_eval.tsv"));
  std::unordered_set<std::string> documents;
  size_t sentences = 0;
  for (std::string line; std::getline(data, line);) {
    if (line.empty() || line.starts_with('#')) continue;
    SCOPED_TRACE(line);
    std::istringstream fields(line);
    std::string document, source_line, reading, spelling, sentence;
    ASSERT_TRUE(std::getline(fields, document, '\t'));
    ASSERT_TRUE(std::getline(fields, source_line, '\t'));
    ASSERT_TRUE(std::getline(fields, reading, '\t'));
    ASSERT_TRUE(std::getline(fields, spelling, '\t'));
    ASSERT_TRUE(std::getline(fields, sentence));
    const auto open = sentence.find('{');
    const auto close = sentence.find('}');
    ASSERT_LT(open, close);
    ASSERT_LT(close, sentence.size());
    ASSERT_TRUE(std::string_view(sentence).substr(open + 1).starts_with(reading));

    std::vector<KoreanSuggestion> rows;
    std::unordered_set<std::string_view> seen;
    for (const auto& candidate : request.dictionary->LookupExact(reading)) {
      if (seen.insert(candidate.text).second) {
        rows.push_back({std::string(candidate.text), {}});
      }
    }
    ASSERT_GT(rows.size(), 1);
    ASSERT_NE(std::ranges::find(rows, spelling, &KoreanSuggestion::text),
              rows.end());
    const auto words = HanjaContextWords(std::string_view(sentence).substr(0, open),
                                         std::string_view(sentence).substr(close + 1));
    auto frequency = rows;
    RankHanjaByFrequency(reading, frequency);
    auto legacy = rows;
    RankHanjaByLegacyContext(reading, words, legacy);
    auto ranked = rows;
    RankHanjaByContext(reading, words, false, ranked);
    const auto top_three = [&](const auto& candidates) {
      const auto end = candidates.begin() + std::min<size_t>(3, candidates.size());
      return std::find_if(candidates.begin(), end, [&](const auto& row) {
        return row.text == spelling;
      }) != end;
    };

    request.left_context = std::string_view(sentence).substr(0, open);
    request.right_context = std::string_view(sentence).substr(close + 1);
    Open(std::string_view(sentence).substr(open + 1, close - open - 1));
    const bool resolved = session.candidate_reading() == reading;
    const bool key_hit =
        resolved && session.candidates()->front().text == spelling;
    session.CancelHanja();
    request.left_context = {};
    request.right_context = {};

    // One row per fixed example for paired document bootstrap and wrong
    // promotion counts. A changed but still incorrect top row counts as wrong.
    std::cout << "hanja_eval\t" << document << '\t' << source_line << '\t'
              << reading << '\t' << HasHanjaSurfaceCue(reading, words, false)
              << '\t' << (rows.front().text == spelling) << '\t'
              << (frequency.front().text == spelling) << '\t'
              << (ranked.front().text == spelling) << '\t'
              << (rows.front().text != ranked.front().text) << '\t'
              << (frequency.front().text != ranked.front().text) << '\t'
              << top_three(rows) << '\t' << top_three(ranked) << '\t'
              << resolved << '\t' << key_hit << '\t'
              << HasHanjaSurfaceCue(reading, words, true) << '\t'
              << (legacy.front().text == spelling) << '\t'
              << (legacy.front().text != ranked.front().text) << '\n';
    ++sentences;
    documents.insert(document);
  }
  EXPECT_GE(sentences, 300);
  EXPECT_GE(documents.size(), 9);
}

TEST_F(KoreanHanjaTest, MeasuresHeldOutSpansAndHomophoneAccuracy) {
  struct Example {
    std::string eojeol;
    std::string span;
    std::string spelling;
    std::string left;
    std::string right;
    size_t span_begin = 0;
  };
  std::vector<Example> examples;
  std::istringstream input(Read("_main/session/testdata/hanja_holdout.tsv"));
  for (std::string line; std::getline(input, line);) {
    if (line.empty() || line.starts_with('#')) continue;
    std::istringstream fields(line);
    Example example;
    std::string sentence;
    ASSERT_TRUE(std::getline(fields, example.eojeol, '\t'));
    ASSERT_TRUE(std::getline(fields, example.span, '\t'));
    ASSERT_TRUE(std::getline(fields, example.spelling, '\t'));
    ASSERT_TRUE(std::getline(fields, sentence));
    const auto marked = sentence.find("{" + example.eojeol + "}");
    ASSERT_NE(marked, std::string::npos);
    example.left = sentence.substr(0, marked);
    example.right = sentence.substr(marked + example.eojeol.size() + 2);
    if (example.span != "-") {
      example.span_begin = example.eojeol.find(example.span);
      ASSERT_NE(example.span_begin, std::string::npos);
    }
    if (!example.spelling.empty()) {
      const auto candidates = request.dictionary->LookupExact(example.span);
      EXPECT_NE(std::ranges::find(candidates, example.spelling,
                                  &hanja::Candidate::text),
                candidates.end())
          << line;
      EXPECT_FALSE(HasHanjaSurfaceCue(
          example.span, HanjaContextWords(example.left, example.right), true))
          << line;
    }
    examples.push_back(std::move(example));
  }
  ASSERT_GE(examples.size(), 120);
  size_t span_hits = 0;
  size_t negatives = 0;
  size_t negative_hits = 0;
  size_t noninitial = 0;
  size_t noninitial_hits = 0;
  size_t senses = 0;
  size_t reached = 0;
  size_t top1[2] = {};
  size_t top3[2] = {};
  std::vector<double> latency_us;
  using Clock = std::chrono::steady_clock;
  double cold_us = 0.0;
  for (int iteration = 0; iteration < 40; ++iteration) {
    for (const auto& example : examples) {
      for (int context = 0; context <= 1; ++context) {
        request.left_context = context ? example.left : std::string_view();
        request.right_context = context ? example.right : std::string_view();
        const auto start = Clock::now();
        Open(example.eojeol);
        const double elapsed =
            std::chrono::duration<double, std::micro>(Clock::now() - start)
                .count();
        if (iteration == 0) {
          // Noninitial nouns are reachable through the regular Hanja cycle.
          if (example.span_begin > 0) {
            for (size_t press = 0;
                 press < example.eojeol.size() && session.HanjaNounSpan() &&
                 session.HanjaNounSpan()->begin != example.span_begin;
                 ++press) {
              Open({});
            }
          }
          const auto reading = session.candidate_reading();
          if (context) {
            const auto span = session.HanjaNounSpan();
            const auto* candidates = session.candidates();
            const bool span_matches =
                example.span == "-"
                    ? !span &&
                          (!candidates || candidates->front().text == reading)
                    : span ==
                              KoreanSession::HanjaSpan{
                                  example.span_begin,
                                  example.span_begin + example.span.size()} &&
                          reading == example.span;
            span_hits += span_matches;
            if (example.span == "-") {
              ++negatives;
              negative_hits += span_matches;
            }
            if (example.span_begin > 0) {
              ++noninitial;
              noninitial_hits += span_matches;
            }
            senses += !example.spelling.empty();
          }
          if (!example.spelling.empty() && reading == example.span) {
            reached += context;
            const auto& rows = *session.candidates();
            top1[context] += rows.front().text == example.spelling;
            const auto end = rows.begin() + std::min<size_t>(3, rows.size());
            top3[context] +=
                std::find_if(rows.begin(), end, [&](const auto& row) {
                  return row.text == example.spelling;
                }) != end;
          }
          cold_us = std::max(cold_us, elapsed);
        } else if (context) {
          latency_us.push_back(elapsed);
        }
        session.CancelHanja();
      }
    }
  }
  std::ranges::sort(latency_us);
  const double p95 = latency_us[(latency_us.size() * 95 + 99) / 100 - 1];
  const auto interval = [](size_t hits, size_t count) {
    const double n = count;
    const double p = hits / n;
    constexpr double z = 1.96;
    const double denominator = 1 + z * z / n;
    const double center = (p + z * z / (2 * n)) / denominator;
    const double half =
        z * std::sqrt(p * (1 - p) / n + z * z / (4 * n * n)) / denominator;
    std::ostringstream out;
    out << hits << '/' << count << " [" << 100 * (center - half) << ", "
        << 100 * (center + half) << "%]";
    return out.str();
  };
  std::cout << "Held-out noun target " << interval(span_hits, examples.size())
            << "; negative " << interval(negative_hits, negatives)
            << "; noninitial " << interval(noninitial_hits, noninitial)
            << "; homophones reached " << interval(reached, senses)
            << "; baseline top-1 " << interval(top1[0], senses) << ", top-3 "
            << interval(top3[0], senses) << "; context top-1 "
            << interval(top1[1], senses) << ", top-3 "
            << interval(top3[1], senses) << "; Hanja session p95 " << p95
            << " us across " << latency_us.size()
            << " warm presses; first-pass max " << cold_us << " us\n";
  EXPECT_GE(top1[1], top1[0]);
  EXPECT_GE(top3[1], top3[0]);
  EXPECT_LT(p95, 5000.0);
}

TEST_F(KoreanHanjaTest, NativeIlDefaultsToHangulOnBothFallbackRoutes) {
  request.left_context = "밀린 ";
  request.right_context = " 처리했다";
  Open("일부터");
  EXPECT_FALSE(session.HanjaNounSpan());
  EXPECT_EQ(session.candidate_reading(), "일");
  ASSERT_NE(session.candidates(), nullptr);
  const auto& candidates = *session.candidates();
  EXPECT_EQ(candidates.front().text, "일");
  EXPECT_NE(std::ranges::find(candidates, std::string_view("日"),
                             &KoreanSuggestion::text),
            candidates.end());
  EXPECT_NE(std::ranges::find(candidates, std::string_view("一"),
                             &KoreanSuggestion::text),
            candidates.end());
  session.CancelHanja();
  request.right_context = " 많다";
  for (std::string_view target : {"일", "일이"}) {
    SCOPED_TRACE(target);
    Open(target);
    EXPECT_FALSE(session.HanjaNounSpan());
    EXPECT_EQ(session.candidate_reading(), target);
    ASSERT_NE(session.candidates(), nullptr);
    EXPECT_EQ(session.candidates()->front().text, target);
    const std::string_view hanja = target == "일" ? "一" : "一二";
    EXPECT_NE(std::ranges::find(*session.candidates(), hanja,
                                &KoreanSuggestion::text),
              session.candidates()->end());
    const auto output = session.SendKey({Kind::kEnter}, true);
    ASSERT_TRUE(output.hanja_commit);
    EXPECT_EQ(output.commit, target);
    EXPECT_TRUE(output.hanja_commit->choices.empty());
  }
}

TEST_F(KoreanHanjaTest, KnownNounWinsBeforeParticlesAndCopulaEndings) {
  for (const auto& [eojeol, noun, converted] :
       {std::array<std::string_view, 3>{"생활", "생활", "生活"},
        {"생활이라면", "생활", "生活이라면"},
        {"반장을", "반장", "班長을"},
        {"학생들에게", "학생", "學生들에게"}}) {
    SCOPED_TRACE(eojeol);
    Open(eojeol);
    ASSERT_NE(session.candidates(), nullptr);
    EXPECT_EQ(session.candidate_reading(), noun);
    EXPECT_EQ(session.HanjaNounSpan(),
              (KoreanSession::HanjaSpan{0, noun.size()}));
    const auto output = session.SendKey({Kind::kEnter}, true);
    ASSERT_TRUE(output.hanja_commit);
    EXPECT_EQ(output.commit, converted);
  }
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

TEST_F(KoreanHanjaTest, AwaitingPresentationKeepsARequestedList) {
  // The window was requested but the renderer has not acknowledged it yet.
  TypeHak();
  Open("학");
  ASSERT_NE(session.candidates(), nullptr);
  const std::string expected = session.candidates()->front().text;
  ASSERT_FALSE(session.DiscardStaleHanja(/*awaiting_presentation=*/true));
  const auto result = session.SendKey({Kind::kEnter}, true);
  ASSERT_TRUE(result.hanja_commit);
  EXPECT_EQ(result.commit, expected);
}

TEST_F(KoreanHanjaTest, AwaitingPresentationDoesNotReviveAClearedHistory) {
  // A requested but unacknowledged list still belongs to the history it was
  // personalized from; Clear must discard it even before the receipt arrives.
  auto snapshot = hanja::History::Load();
  ASSERT_TRUE(snapshot.Save({{"학", "學"}}));
  request.history = std::make_shared<hanja::History>(hanja::History::Load());
  TypeHak();
  Open("학");
  ASSERT_NE(session.candidates(), nullptr);
  ASSERT_TRUE(hanja::History::Clear());
  EXPECT_TRUE(session.DiscardStaleHanja(/*awaiting_presentation=*/true));
  EXPECT_FALSE(session.HasHanja());
  EXPECT_FALSE(session.SendKey({Kind::kEnter}, true).hanja_commit);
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

TEST_F(HanjaHistoryTest, UnconfirmedSettingsKeepChoicesAcrossSnapshotRefresh) {
  using Policy = hanja::PendingChoices::Policy;
  hanja::PendingChoices pending;
  pending.Queue(std::make_shared<const hanja::History>(hanja::History::Load()),
                {{"학", "學"}});
  pending.Flush(Policy::kUnconfirmed);
  EXPECT_TRUE(hanja::History::Load().Preferred("학").empty());

  pending.Queue(
      std::make_shared<const hanja::History>(hanja::History::ReadSnapshot()),
      {{"교", "校"}});
  pending.Flush(Policy::kEnabled);
  const auto persisted = hanja::History::Load();
  EXPECT_EQ(persisted.Preferred("학"), "學");
  EXPECT_EQ(persisted.Preferred("교"), "校");
}

TEST_F(HanjaHistoryTest, FailedSaveRetriesAndKeepsMostRecentChoice) {
  using Policy = hanja::PendingChoices::Policy;
  const auto snapshot =
      std::make_shared<const hanja::History>(hanja::History::Load());
  hanja::PendingChoices pending;
  pending.Queue(snapshot, {{"학", "學"}, {"교", "校"}});
  const std::string temporary_file = FileUtil::JoinPath(
      SystemUtil::GetUserProfileDirectory(), "hanja-history.db.tmp");
  ASSERT_TRUE(FileUtil::CreateDirectory(temporary_file).ok());
  pending.Flush(Policy::kEnabled);
  EXPECT_TRUE(hanja::History::Load().Preferred("학").empty());

  ASSERT_TRUE(FileUtil::RemoveDirectory(temporary_file).ok());
  pending.Queue(snapshot, {{"학", "鶴"}});
  pending.Flush(Policy::kEnabled);
  const auto persisted = hanja::History::Load();
  EXPECT_EQ(persisted.Preferred("학"), "鶴");
  EXPECT_EQ(persisted.Preferred("교"), "校");
}

TEST_F(HanjaHistoryTest, ClearAndDisabledSettingsDiscardPendingChoices) {
  using Policy = hanja::PendingChoices::Policy;
  hanja::PendingChoices pending;
  pending.Queue(std::make_shared<const hanja::History>(hanja::History::Load()),
                {{"학", "學"}});
  {
    ProcessMutex writer("hanja-history");
    ASSERT_TRUE(writer.Lock());
    pending.Flush(Policy::kEnabled);
  }
  ASSERT_TRUE(hanja::History::Clear());
  pending.Flush(Policy::kEnabled);
  EXPECT_TRUE(hanja::History::Load().Preferred("학").empty());

  const auto current =
      std::make_shared<const hanja::History>(hanja::History::Load());
  pending.Queue(current, {{"안", "安"}});
  pending.Flush(Policy::kDisabled);
  pending.Queue(current, {{"교", "校"}});
  pending.Flush(Policy::kEnabled);
  const auto persisted = hanja::History::Load();
  EXPECT_TRUE(persisted.Preferred("학").empty());
  EXPECT_TRUE(persisted.Preferred("안").empty());
  EXPECT_EQ(persisted.Preferred("교"), "校");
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

std::chrono::steady_clock::time_point FrozenSuggestionTime() {
  return {};
}

void TypeScans(KoreanSession& session,
               std::initializer_list<std::pair<uint8_t, bool>> keys) {
  for (const auto& [scan, shift] : keys) {
    ASSERT_TRUE(
        session.SendKey(Physical(scan, shift), true, nullptr, true).consumed);
  }
}

TEST(KoreanSessionTest, TabArmsMovesAndCommitsSuggestionsWithoutText) {
  KoreanSession session(KoreanLayout::kDubeolsik);
  session.EnableSuggestions({.now = FrozenSuggestionTime});
  // dlTtmqsl composes 있습니 and offers the completion 있습니다.
  TypeScans(session, {{0x20, false}, {0x26, false}, {0x14, true},
                      {0x14, false}, {0x32, false}, {0x10, false},
                      {0x1f, false}, {0x26, false}});
  ASSERT_TRUE(session.HasSuggestions());
  const auto* rows = session.candidates();
  ASSERT_GE(rows->size(), 2);
  const Key tab{.kind = Kind::kBoundary,
                .candidate_action = CandidateAction::kTab};
  session.MarkHanjaPresented();
  const Key shift_tab{.kind = Kind::kBoundary,
                      .shift = true,
                      .candidate_action = CandidateAction::kTab};
  const Key enter{.kind = Kind::kEnter};

  // The first Tab only arms the list on its first row.
  auto output = session.SendKey(tab, true, nullptr, true);
  EXPECT_TRUE(output.consumed);
  EXPECT_TRUE(output.suggestion_ui_only);
  EXPECT_TRUE(output.commit.empty());
  EXPECT_TRUE(session.SuggestionArmed());
  EXPECT_EQ(session.candidate_index(), 0);

  // Tab and Shift+Tab move the highlight with wraparound and never commit.
  session.MarkHanjaPresented();
  output = session.SendKey(tab, true, nullptr, true);
  EXPECT_TRUE(output.suggestion_ui_only);
  EXPECT_TRUE(output.commit.empty());
  EXPECT_EQ(session.candidate_index(), 1);
  session.MarkHanjaPresented();
  output = session.SendKey(shift_tab, true, nullptr, true);
  EXPECT_EQ(session.candidate_index(), 0);
  session.MarkHanjaPresented();
  output = session.SendKey(shift_tab, true, nullptr, true);
  EXPECT_EQ(session.candidate_index(), rows->size() - 1);

  // Enter commits the highlighted row.
  const std::string expected = rows->back().text;
  session.MarkHanjaPresented();
  output = session.SendKey(enter, true, nullptr, true);
  EXPECT_EQ(output.commit, expected);
  EXPECT_EQ(output.suggestion_original, "있습니");
  EXPECT_FALSE(session.HasSuggestions());
}

TEST(KoreanSessionTest, ArmedNumberKeyCommitsFocusedSuggestion) {
  KoreanSession session(KoreanLayout::kDubeolsik);
  session.EnableSuggestions({.now = FrozenSuggestionTime});
  ASSERT_TRUE(session.SuggestNumberOrDate("123"));
  const auto* rows = session.candidates();
  ASSERT_GT(rows->size(), 1);
  const std::string expected = rows->front().text;
  session.MarkHanjaPresented();
  const auto armed = session.SendKey(
      {.kind = Kind::kBoundary,
       .candidate_action = CandidateAction::kTab},
      true, nullptr, true);
  EXPECT_TRUE(armed.suggestion_ui_only);
  EXPECT_TRUE(armed.commit.empty());
  session.MarkHanjaPresented();
  const auto output = session.SendKey(
      {.kind = Kind::kPhysical,
       .scan_code = 0x02,
       .candidate_action = CandidateAction::kSelectNumber},
      true, nullptr, true);
  EXPECT_EQ(output.commit, expected);
  EXPECT_EQ(output.suggestion_original, "123");
}

TEST(KoreanSessionTest,
     BackspaceAcrossCommittedSyllableKeepsSuggestionContext) {
  KoreanSession session(KoreanLayout::kDubeolsik);
  session.EnableSuggestions({.learning = true, .now = FrozenSuggestionTime});
  const auto key = [&](Key k) { return session.SendKey(k, true, nullptr, true); };
  TypeScans(session, {{0x22, false}, {0x25, false}, {0x13, false},
                      {0x13, false}, {0x15, false}});  // 학교
  EXPECT_EQ(key({.kind = Kind::kSpace}).commit, "교 ");
  // 학교이 keeps two committed syllables in the suggestion word prefix.
  TypeScans(session, {{0x22, false}, {0x25, false}, {0x13, false},
                      {0x13, false}, {0x15, false}, {0x20, false},
                      {0x26, false}});
  EXPECT_EQ(session.Preedit(), "이");
  // Two consumed Backspaces empty the preedit syllable; the third crosses
  // into committed text and deletes 교.
  EXPECT_TRUE(key({.kind = Kind::kBackspace}).consumed);
  EXPECT_TRUE(key({.kind = Kind::kBackspace}).consumed);
  const auto crossed = key({.kind = Kind::kBackspace});
  EXPECT_FALSE(crossed.consumed);
  EXPECT_TRUE(crossed.commit.empty());
  const auto space = key({.kind = Kind::kSpace});
  ASSERT_TRUE(space.suggestion_learning);
  EXPECT_EQ(space.suggestion_learning->previous, "학교");
  EXPECT_EQ(space.suggestion_learning->word, "학");
}

TEST(KoreanSessionTest, BackspaceOverSpacePromotesPreviousWord) {
  KoreanSession session(KoreanLayout::kDubeolsik);
  session.EnableSuggestions({.learning = true, .now = FrozenSuggestionTime});
  const auto key = [&](Key k) { return session.SendKey(k, true, nullptr, true); };
  TypeScans(session, {{0x22, false}, {0x25, false}, {0x13, false},
                      {0x13, false}, {0x15, false}});  // 학교
  EXPECT_EQ(key({.kind = Kind::kSpace}).commit, "교 ");
  // The unconsumed Backspace deletes the separating space, so the previous
  // word becomes the current word prefix again.
  const auto crossed = key({.kind = Kind::kBackspace});
  EXPECT_FALSE(crossed.consumed);
  TypeScans(session, {{0x20, false}, {0x26, false}});  // 이
  EXPECT_EQ(key({.kind = Kind::kSpace}).commit, "이 ");
  TypeScans(session, {{0x22, false}, {0x25, false}});  // 하
  const auto space = key({.kind = Kind::kSpace});
  ASSERT_TRUE(space.suggestion_learning);
  EXPECT_EQ(space.suggestion_learning->previous, "학교이");
  EXPECT_EQ(space.suggestion_learning->word, "하");
}

TEST(KoreanSessionTest, ConsumedBackspaceKeepsTypoStrokesReplayable) {
  KoreanSession session(KoreanLayout::kDubeolsik);
  session.EnableSuggestions(
      {.completion = false, .typo = true, .now = FrozenSuggestionTime});
  const auto key = [&](Key k) { return session.SendKey(k, true, nullptr, true); };
  const auto type = [&](std::initializer_list<std::pair<uint8_t, bool>> keys) {
    TypeScans(session, keys);
  };
  const auto has_typo_row = [&] {
    const auto* rows = session.candidates();
    return rows && std::ranges::any_of(
                      *rows, [](const auto& row) {
                        return row.text == "살짝" &&
                               row.annotation == "오타 수정";
                      });
  };
  // tkfwkr composes 살작, a one-key typo of 살짝. The last syllable ends
  // in the final ㄱ, so one Backspace removes a plain stroke.
  type({{0x14, false}, {0x25, false}, {0x21, false}, {0x11, false},
        {0x25, false}, {0x13, false}});
  ASSERT_TRUE(has_typo_row());
  // The remaining strokes must still reproduce the shortened word so typo
  // correction stays live after the deleted jamo is typed again.
  EXPECT_TRUE(key({.kind = Kind::kBackspace}).consumed);
  type({{0x13, false}});  // retype ㄱ, restoring 살작
  EXPECT_TRUE(has_typo_row());
}

}  // namespace
}  // namespace mozc
