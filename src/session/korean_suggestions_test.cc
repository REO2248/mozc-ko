// Copyright 2026, mozc-ko contributors.
// SPDX-License-Identifier: BSD-3-Clause

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdint>
#include <iostream>
#include <string>
#include <string_view>
#include <vector>

#include "session/korean_session.h"
#include "testing/gunit.h"

namespace mozc {
namespace {

using Key = KoreanSession::Key;
using Kind = Key::Kind;
using Action = Key::CandidateAction;

Key Physical(char c) {
  constexpr std::array<uint8_t, 26> scans{
      0x1e, 0x30, 0x2e, 0x20, 0x12, 0x21, 0x22, 0x23, 0x17,
      0x24, 0x25, 0x26, 0x32, 0x31, 0x18, 0x19, 0x10, 0x13,
      0x1f, 0x14, 0x16, 0x2f, 0x11, 0x2d, 0x15, 0x2c,
  };
  const bool shift = c >= 'A' && c <= 'Z';
  return {.kind = Kind::kPhysical,
          .scan_code = scans[c - (shift ? 'A' : 'a')],
          .shift = shift};
}

std::string Type(KoreanSession& session, std::string_view keys,
                 bool permitted = true) {
  std::string committed;
  for (char c : keys) {
    committed += session.SendKey(Physical(c), true, nullptr, permitted).commit;
  }
  return committed;
}

bool HasRow(const KoreanSession& session, std::string_view value) {
  const auto* rows = session.candidates();
  return rows &&
         std::ranges::find(*rows, value, &KoreanSession::Candidate::text) !=
             rows->end();
}

bool HasAnnotation(const KoreanSession& session, std::string_view annotation) {
  const auto* rows = session.candidates();
  return rows && std::ranges::find(*rows, annotation,
                                   &KoreanSession::Candidate::annotation) !=
                     rows->end();
}

// Functional tests exercise candidate contents independently of build speed.
auto FrozenSuggestionTime() { return std::chrono::steady_clock::time_point{}; }

TEST(KoreanSuggestionsTest, CompletionReplacesWholeEojeolOnTab) {
  KoreanSession session(KoreanLayout::kDubeolsik);
  session.EnableSuggestions({.now = FrozenSuggestionTime});
  EXPECT_EQ(Type(session, "dlTtmqsl"), "있습");
  ASSERT_EQ(session.Preedit(), "니");
  ASSERT_TRUE(HasAnnotation(session, "완성"));
  const auto replacement = session.candidates()->front().text;
  session.MarkHanjaPresented();
  const auto selected = session.SendKey(
      {.kind = Kind::kBoundary, .candidate_action = Action::kTab}, true,
      nullptr, true);
  EXPECT_EQ(selected.suggestion_original, "있습니");
  EXPECT_EQ(selected.commit, replacement);
  EXPECT_TRUE(selected.preedit.empty());
}

TEST(KoreanSuggestionsTest, TypingSpaceAndPlainEnterMatchHangulOnlySession) {
  KoreanSession session(KoreanLayout::kDubeolsik);
  session.EnableSuggestions({.now = FrozenSuggestionTime});
  KoreanSession baseline(KoreanLayout::kDubeolsik);
  for (const Key& key :
       {Physical('g'), Physical('k'), Physical('r'), Physical('r'),
        Physical('y'), Key{.kind = Kind::kEnter}, Physical('d'), Physical('l'),
        Physical('T'),
        Key{.kind = Kind::kBoundary, .candidate_action = Action::kNext},
        Key{.kind = Kind::kSpace}}) {
    session.MarkHanjaPresented();
    if (key.candidate_action == Action::kNext) {
      EXPECT_TRUE(session.SendKey(key, true, nullptr, true).suggestion_ui_only);
      continue;
    }
    const auto expected = baseline.SendKey(key, true);
    const auto actual = session.SendKey(key, true, nullptr, true);
    EXPECT_EQ(actual.commit, expected.commit);
    EXPECT_EQ(actual.preedit, expected.preedit);
    EXPECT_EQ(actual.consumed, expected.consumed);
    EXPECT_FALSE(actual.suggestion_original);
  }
  EXPECT_EQ(session.candidate_reading(), "");
  EXPECT_TRUE(HasAnnotation(session, "다음 단어"));
  // A writing key dismisses the zero-query rows. It can show rows for the new
  // syllable using the same keystroke.
  const auto typed = session.SendKey(Physical('g'), true, nullptr, true);
  EXPECT_EQ(typed.preedit, "ㅎ");
  EXPECT_FALSE(HasAnnotation(session, "다음 단어"));
}

TEST(KoreanSuggestionsTest, ArrowThenEnterSelectsAndNumberRequiresFocus) {
  KoreanSession session(KoreanLayout::kDubeolsik);
  session.EnableSuggestions({.now = FrozenSuggestionTime});
  constexpr Key arrow{.kind = Kind::kBoundary,
                      .candidate_action = Action::kNext};
  constexpr Key one{.kind = Kind::kPhysical,
                    .scan_code = 0x02,
                    .candidate_action = Action::kSelectNumber};
  for (Key select : {Key{.kind = Kind::kEnter}, one}) {
    Type(session, "dlT");
    ASSERT_TRUE(session.HasSuggestions());
    session.MarkHanjaPresented();
    EXPECT_TRUE(session.SendKey(arrow, true, nullptr, true).suggestion_ui_only);
    EXPECT_TRUE(session.SuggestionArmed());
    session.MarkHanjaPresented();
    EXPECT_EQ(session.SendKey(select, true, nullptr, true).suggestion_original,
              "있");
  }
  ASSERT_TRUE(session.SuggestNumberOrDate("12"));
  session.MarkHanjaPresented();
  const auto ordinary = session.SendKey(one, true, nullptr, true);
  EXPECT_FALSE(ordinary.consumed);
  EXPECT_FALSE(ordinary.suggestion_original);
}

TEST(KoreanSuggestionsTest, NumberDateEmojiAndEnglishRepair) {
  KoreanSession session(KoreanLayout::kDubeolsik);
  session.EnableSuggestions({.now = FrozenSuggestionTime});
  ASSERT_TRUE(session.SuggestNumberOrDate("123"));
  EXPECT_TRUE(HasRow(session, "백이십삼"));
  EXPECT_TRUE(HasRow(session, "123원"));
  ASSERT_TRUE(session.SuggestNumberOrDate("2026-12-03"));
  EXPECT_TRUE(HasAnnotation(session, "날짜·시간"));
  session.Reset();
  Type(session, "dhsmf");
  EXPECT_TRUE(HasAnnotation(session, "날짜·시간"));
  session.Reset();
  const auto apple_prefix = Type(session, "tkrhk");
  ASSERT_EQ(apple_prefix + session.Preedit(), "사과");
  EXPECT_TRUE(HasRow(session, "🍎"));
  session.Reset();
  const auto repair =
      session.SendKey({.kind = Kind::kRepair}, false, nullptr, true, "gksrmf");
  EXPECT_TRUE(repair.consumed);
  EXPECT_TRUE(repair.commit.empty());
  EXPECT_TRUE(HasRow(session, "한글"));
  session.MarkHanjaPresented();
  EXPECT_EQ(
      session
          .SendKey({.kind = Kind::kBoundary, .candidate_action = Action::kTab},
                   false, nullptr, true)
          .commit,
      "한글");
}

TEST(KoreanSuggestionsTest, SelectionRequiresReceiptForTheArmedRow) {
  constexpr Key down{.kind = Kind::kBoundary,
                     .candidate_action = Action::kNext};
  constexpr Key digit{.kind = Kind::kPhysical,
                      .scan_code = 0x02,
                      .candidate_action = Action::kSelectNumber};
  for (const Key& select : {Key{.kind = Kind::kEnter}, digit}) {
    KoreanSession session(KoreanLayout::kDubeolsik);
    session.EnableSuggestions({.now = FrozenSuggestionTime});
    Type(session, "dlT");
    ASSERT_TRUE(session.HasSuggestions());
    session.MarkHanjaPresented();
    ASSERT_TRUE(session.SendKey(down, true, nullptr, true).suggestion_ui_only);
    EXPECT_FALSE(session.SuggestionPresented());
    const auto output = session.SendKey(select, true, nullptr, true);
    EXPECT_FALSE(output.suggestion_original);
    EXPECT_EQ(output.commit, "있");
    EXPECT_EQ(output.consumed, select.kind == Kind::kEnter);
  }
}

TEST(KoreanSuggestionsTest, ShiftTabPassesThroughWithOriginalText) {
  KoreanSession session(KoreanLayout::kDubeolsik);
  session.EnableSuggestions({.now = FrozenSuggestionTime});
  Type(session, "dlT");
  ASSERT_TRUE(session.HasSuggestions());
  session.MarkHanjaPresented();
  const auto output = session.SendKey({.kind = Kind::kBoundary,
                                       .shift = true,
                                       .candidate_action = Action::kTab},
                                      true, nullptr, true);
  EXPECT_FALSE(output.consumed);
  EXPECT_FALSE(output.suggestion_original);
  EXPECT_EQ(output.commit, "있");
}

TEST(KoreanSuggestionsTest, CorrectorHasCapacityAlongsideLearnedCompletion) {
  KoreanSession session(KoreanLayout::kDubeolsik);
  session.EnableSuggestions(
      {.learning = true, .now = FrozenSuggestionTime});
  ASSERT_TRUE(KoreanSuggestionModel::ClearHistory());
  session.suggestion_model()->Learn(
      {.word = "있습니자다", .accepted_completion = true});
  Type(session, "dlTtmqslwk");
  ASSERT_TRUE(HasRow(session, "있습니다"));
  EXPECT_TRUE(HasRow(session, "있습니자다"));
  EXPECT_EQ(session.candidates()->front().text, "있습니자다");
  EXPECT_LE(session.candidates()->size(), 9);
  EXPECT_TRUE(KoreanSuggestionModel::ClearHistory());
}

TEST(KoreanSuggestionsTest, SpacingIsExplicitAndConfiguredJoinsArePreserved) {
  KoreanSession session(KoreanLayout::kDubeolsik);
  KoreanSuggestionOptions options;
  options.now = FrozenSuggestionTime;
  options.joined_terms = {"오늘밥을먹었어요"};
  options.completion = options.emoji = options.typo = false;
  session.EnableSuggestions(options);
  Type(session, "dhsmfqkqdmfajrdjTdjdy");
  EXPECT_FALSE(HasAnnotation(session, "띄어쓰기"));
  EXPECT_FALSE(session.SendKey({.kind = Kind::kEnter}, true, nullptr, true)
                   .suggestion_original);
  options.joined_terms.clear();
  session.EnableSuggestions(options);
  const std::string prefix = Type(session, "dhsmfqkqdmfajrdjTdjdy");
  EXPECT_EQ(prefix + session.Preedit(), "오늘밥을먹었어요");
  EXPECT_TRUE(HasRow(session, "오늘 밥을 먹었어요"));
  session.MarkHanjaPresented();
  const auto accepted = session.SendKey(
      {.kind = Kind::kBoundary, .candidate_action = Action::kTab}, true,
      nullptr, true);
  EXPECT_EQ(accepted.suggestion_original, "오늘밥을먹었어요");
  EXPECT_EQ(accepted.commit, "오늘 밥을 먹었어요");
}

TEST(KoreanSuggestionsTest, ProtectedContextCannotAcceptOrLearn) {
  KoreanSession session(KoreanLayout::kDubeolsik);
  session.EnableSuggestions({.learning = true, .now = FrozenSuggestionTime});
  Type(session, "gkr");
  session.MarkHanjaPresented();
  const auto tab = session.SendKey(
      {.kind = Kind::kBoundary, .candidate_action = Action::kTab}, true);
  EXPECT_EQ(tab.commit, "학");
  EXPECT_FALSE(tab.consumed);
  EXPECT_FALSE(tab.suggestion_learning);
  EXPECT_FALSE(session.HasSuggestions());
  Type(session, "gkrry", false);
  const auto space = session.SendKey({.kind = Kind::kSpace}, true);
  EXPECT_FALSE(space.suggestion_learning);
  EXPECT_FALSE(session.HasSuggestions());
  EXPECT_FALSE(
      session.SendKey({.kind = Kind::kRepair}, false, nullptr, false, "gksrmf")
          .consumed);
}

TEST(KoreanSuggestionsTest, TypoCandidatesRequireAnUnknownOriginal) {
  KoreanSession session(KoreanLayout::kDubeolsik);
  session.EnableSuggestions({.completion = false, .now = FrozenSuggestionTime});
  Type(session, "dlTtmqslek");
  EXPECT_FALSE(HasAnnotation(session, "오타 수정"));
  session.Reset();
  Type(session, "dlTtmqslwk");
  ASSERT_TRUE(HasRow(session, "있습니다"));
  EXPECT_TRUE(HasAnnotation(session, "오타 수정"));
  const auto entered =
      session.SendKey({.kind = Kind::kEnter}, true, nullptr, true);
  EXPECT_EQ(entered.commit, "자");
  EXPECT_FALSE(entered.suggestion_original);
}

TEST(KoreanSuggestionsTest, LearningRequiresCommittedWordsAndCanBeCleared) {
  KoreanSession session(KoreanLayout::kDubeolsik);
  session.EnableSuggestions({.learning = true, .now = FrozenSuggestionTime});
  EXPECT_TRUE(KoreanSuggestionModel::ClearHistory());
  Type(session, "gkrry");
  EXPECT_FALSE(session.SendKey({.kind = Kind::kSpace}, true, nullptr, true)
                   .suggestion_learning);
  Type(session, "rkdy");
  const auto committed =
      session.SendKey({.kind = Kind::kSpace}, true, nullptr, true);
  ASSERT_TRUE(committed.suggestion_learning);
  EXPECT_EQ(committed.suggestion_learning->previous, "학교");
  EXPECT_EQ(committed.suggestion_learning->word, "가요");
  ASSERT_TRUE(committed.suggestion_learning->history_generation);
  const auto* model = session.suggestion_model();
  for (int i = 0; i < 20; ++i) {
    model->Learn({.previous = "학교", .word = "쀍"});
  }
  session.Reset();
  Type(session, "gkrry");
  session.SendKey({.kind = Kind::kSpace}, true, nullptr, true);
  EXPECT_TRUE(HasRow(session, "쀍"));
  EXPECT_TRUE(KoreanSuggestionModel::ClearHistory());
  model->Learn({.previous = "학교",
                .word = "쀍",
                .history_generation =
                    committed.suggestion_learning->history_generation});
  session.Reset();
  Type(session, "gkrry");
  session.SendKey({.kind = Kind::kSpace}, true, nullptr, true);
  EXPECT_FALSE(HasRow(session, "쀍"));
}

TEST(KoreanSuggestionsTest, ExhaustedBudgetKeepsTheOriginalEdit) {
  KoreanSession session(KoreanLayout::kDubeolsik);
  session.EnableSuggestions({.budget = std::chrono::microseconds::zero()});
  EXPECT_EQ(Type(session, "gkrry"), "학");
  EXPECT_EQ(session.Preedit(), "교");
  EXPECT_FALSE(session.HasSuggestions());
  EXPECT_EQ(session.SendKey({.kind = Kind::kSpace}, true, nullptr, true).commit,
            "교 ");
  EXPECT_FALSE(session.HasSuggestions());
  EXPECT_FALSE(session.SuggestNumberOrDate("123"));
}

TEST(KoreanSuggestionsTest, SpacingDoesNotChangeProtectedTokens) {
  KoreanSession session(KoreanLayout::kDubeolsik);
  session.EnableSuggestions({.now = FrozenSuggestionTime});
  using Query = KoreanSuggestionModel::Query;
  const auto rows = session.suggestion_model()->Suggest(
      Query::kWord, "주소는https://예쁜고양이사진.example/학교에갑니다");
  EXPECT_NE(std::ranges::find(
                rows, "주소는 https://예쁜고양이사진.example/학교에갑니다",
                &KoreanSuggestion::text),
            rows.end());
}

TEST(KoreanSuggestionsTest, ReportsAddedSessionKeystrokeLatency) {
  using Clock = std::chrono::steady_clock;
  KoreanSession baseline(KoreanLayout::kDubeolsik);
  KoreanSession enabled(KoreanLayout::kDubeolsik);
  enabled.EnableSuggestions({});
  constexpr std::array words{"gkrry", "dksudgktpdy", "dPQmsrhdiddltkwls",
                             "dhsmf", "rhdiddl",     "akssktj",
                             "gkrgy"};
  std::vector<double> overhead_us;
  for (int i = 0; i < 200; ++i) {
    for (std::string_view word : words) {
      const auto sample = [&](Key key) {
        const auto start = Clock::now();
        const auto plain = baseline.SendKey(key, true);
        const auto midpoint = Clock::now();
        const auto full = enabled.SendKey(key, true, nullptr, true);
        const auto end = Clock::now();
        EXPECT_EQ(full.commit, plain.commit);
        EXPECT_EQ(full.preedit, plain.preedit);
        overhead_us.push_back(std::chrono::duration<double, std::micro>(
                                  (end - midpoint) - (midpoint - start))
                                  .count());
      };
      for (char c : word) sample(Physical(c));
      sample({.kind = Kind::kSpace});
    }
  }
  std::ranges::sort(overhead_us);
  std::cout << "KoreanSession added us, n=" << overhead_us.size()
            << " p95=" << overhead_us[overhead_us.size() * 95 / 100]
            << " p99=" << overhead_us[overhead_us.size() * 99 / 100] << '\n';
}

}  // namespace
}  // namespace mozc
