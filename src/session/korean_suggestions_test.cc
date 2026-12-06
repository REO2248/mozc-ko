// Copyright 2026, mozc-ko contributors.
// SPDX-License-Identifier: BSD-3-Clause

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdint>
#include <iostream>
#include <memory>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

#include "base/file_util.h"
#include "client/user_dictionary/user_dictionary_storage.h"
#include "hangul/layout.h"
#include "session/korean_session.h"
#include "session/korean_suggestions.h"
#include "session/korean_user_dictionary.h"
#include "testing/gmock.h"
#include "testing/gunit.h"
#include "testing/mozctest.h"

namespace mozc {
namespace {

using Key = KoreanSession::Key;
using Kind = Key::Kind;
using Action = Key::CandidateAction;

TEST(KoreanSuggestionsTest, CorrectorCacheReleasesReplacedLayouts) {
  KoreanSuggestionOptions options;
  options.typo = true;
  const auto builtin = hangul::LoadBuiltinLayout("dubeolsik");
  ASSERT_TRUE(builtin.ok());
  auto layout = std::make_shared<hangul::CompiledLayout>(**builtin);
  const std::weak_ptr<const hangul::CompiledLayout> old_layout = layout;
  auto active = std::make_unique<KoreanSuggestionModel>(std::move(layout),
                                                        options);
  for (int i = 0; i < 32; ++i) {
    KoreanSuggestionModel replacement(
        std::make_shared<hangul::CompiledLayout>(**builtin), options);
  }
  EXPECT_FALSE(old_layout.expired());
  active.reset();
  EXPECT_TRUE(old_layout.expired());
}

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

std::string StressWord(int value, int syllables = 4) {
  static constexpr std::array<const char*, 14> chars{
      "가", "나", "다", "라", "마", "바", "사",
      "아", "자", "차", "카", "타", "파", "하"};
  std::string word;
  for (int i = 0; i < syllables; ++i) {
    word += chars[value % chars.size()];
    value /= chars.size();
  }
  return word;
}

// Functional tests exercise candidate contents independently of build speed.
auto FrozenSuggestionTime() { return std::chrono::steady_clock::time_point{}; }

class KoreanUserSuggestionTest : public testing::TestWithTempUserProfile {};

bool WaitForUserCandidate(const KoreanUserDictionary& dictionary,
                          std::string_view reading, std::string_view value) {
  const auto deadline =
      std::chrono::steady_clock::now() + std::chrono::seconds(10);
  do {
    const auto rows =
        dictionary.Lookup(KoreanUserDictionary::Match::kExact, reading, 1);
    if (!rows.empty() && rows.front().text == value) return true;
    std::this_thread::sleep_for(std::chrono::milliseconds(5));
  } while (std::chrono::steady_clock::now() < deadline);
  return false;
}

TEST_F(KoreanUserSuggestionTest, UserEntriesDriveCompletionAndNextWord) {
  UserDictionaryStorage storage;
  ASSERT_TRUE(storage.Lock());
  ASSERT_OK_AND_ASSIGN(const uint64_t id, storage.CreateDictionary("개인"));
  auto* dictionary = storage.GetUserDictionary(id);
  auto* entry = dictionary->add_entries();
  entry->set_key("학교");
  entry->set_value("學校");
  entry->set_korean_pos("NNG");
  entry->set_comment("사전 항목");
  entry = dictionary->add_entries();
  entry->set_key("학교 축제");
  entry->set_value("학교 祝祭");
  entry->set_korean_pos("NNG");
  ASSERT_OK(storage.Save());

  auto lookup =
      std::make_shared<KoreanUserDictionary>(std::string(storage.filename()));
  ASSERT_TRUE(WaitForUserCandidate(*lookup, "학교", "學校"));
  KoreanSession session(KoreanLayout::kDubeolsik);
  session.EnableSuggestions({
      .typo = false,
      .learning = true,
      .now = FrozenSuggestionTime,
      .user_dictionary = lookup,
  });
  Type(session, "gkr");
  ASSERT_NE(session.candidates(), nullptr);
  EXPECT_EQ(session.candidates()->front().text, "學校");
  EXPECT_EQ(session.candidates()->front().annotation, "사전 항목");
  session.MarkHanjaPresented();
  const auto armed = session.SendKey(
      {.kind = Kind::kBoundary, .candidate_action = Action::kTab}, true,
      nullptr, true);
  EXPECT_TRUE(armed.suggestion_ui_only);
  EXPECT_TRUE(session.SuggestionArmed());
  session.MarkHanjaPresented();
  const auto accepted = session.SendKey({.kind = Kind::kEnter}, true, nullptr,
                                      true);
  EXPECT_EQ(accepted.commit, "學校");
  EXPECT_FALSE(accepted.suggestion_learning);

  Type(session, "gkrry");
  session.SendKey({Kind::kSpace}, true, nullptr, true);
  ASSERT_NE(session.candidates(), nullptr);
  EXPECT_EQ(session.candidates()->front().text, "祝祭");
  EXPECT_EQ(session.candidate_reading(), "");
  session.MarkHanjaPresented();
  const auto next_armed = session.SendKey(
      {.kind = Kind::kBoundary, .candidate_action = Action::kTab}, true,
      nullptr, true);
  EXPECT_TRUE(next_armed.suggestion_ui_only);
  session.MarkHanjaPresented();
  const auto next = session.SendKey({.kind = Kind::kEnter}, true, nullptr,
                                    true);
  EXPECT_EQ(next.commit, "祝祭");
  EXPECT_FALSE(next.suggestion_learning);
}

TEST_F(KoreanUserSuggestionTest, UserHanjaCanCommitWithoutLearning) {
  UserDictionaryStorage storage;
  ASSERT_TRUE(storage.Lock());
  ASSERT_OK_AND_ASSIGN(const uint64_t id, storage.CreateDictionary("개인"));
  auto* dictionary = storage.GetUserDictionary(id);
  for (const char* spelling : {"士氣", "詐欺"}) {
    auto* entry = dictionary->add_entries();
    entry->set_key("사기");
    entry->set_value(spelling);
    entry->set_korean_pos("NNP");
  }
  ASSERT_OK(storage.Save());

  auto lookup =
      std::make_shared<KoreanUserDictionary>(std::string(storage.filename()));
  ASSERT_TRUE(WaitForUserCandidate(*lookup, "사기", "士氣"));
  KoreanSession session(KoreanLayout::kDubeolsik);
  session.EnableSuggestions({
      .completion = false,
      .next_word = false,
      .typo = false,
      .number = false,
      .date = false,
      .emoji = false,
      .repair = false,
      .spacing = false,
      .user_dictionary = lookup,
  });
  KoreanSession::HanjaRequest request{.reading = "사기",
                                     .learn = true,
                                     .right_context = " 혐의를 조사했다"};
  ASSERT_TRUE(session.SendKey({Kind::kHanja}, true, &request).hanja_ui_only);
  ASSERT_NE(session.candidates(), nullptr);
  EXPECT_EQ(session.candidates()->front().text, "士氣");
  const auto selected = session.SendKey({Kind::kEnter}, true);
  EXPECT_EQ(selected.commit, "士氣");
  ASSERT_TRUE(selected.hanja_commit);
  EXPECT_TRUE(selected.hanja_commit->choices.empty());
}

TEST_F(KoreanUserSuggestionTest, CanPagePast256ExactUserCandidates) {
  UserDictionaryStorage storage;
  ASSERT_TRUE(storage.Lock());
  ASSERT_OK_AND_ASSIGN(const auto id, storage.CreateDictionary("개인"));
  auto* dictionary = storage.GetUserDictionary(id);
  constexpr size_t kRows = 300;
  for (size_t i = 0; i < kRows; ++i) {
    auto* entry = dictionary->add_entries();
    entry->set_key("학교");
    entry->set_value("후보" + std::to_string(i));
    entry->set_korean_pos("NNG");
  }
  ASSERT_OK(storage.Save());
  auto lookup =
      std::make_shared<KoreanUserDictionary>(std::string(storage.filename()));
  ASSERT_TRUE(WaitForUserCandidate(*lookup, "학교", "후보0"));
  KoreanSession session(KoreanLayout::kDubeolsik);
  session.EnableSuggestions({.user_dictionary = lookup});
  KoreanSession::HanjaRequest request{.reading = "학교"};
  ASSERT_TRUE(session.SendKey({Kind::kHanja}, true, &request).hanja_ui_only);
  ASSERT_NE(session.candidates(), nullptr);
  ASSERT_EQ(session.candidates()->size(), kRows);

  session.SendKey(
      {.kind = Kind::kBoundary, .candidate_action = Action::kPreviousPage},
      true);
  ASSERT_GE(session.candidate_index(), 256);
  const auto number =
      static_cast<uint8_t>(kRows - 1 - session.candidate_index());
  const auto selected =
      session.SendKey({.kind = Kind::kBoundary,
                       .candidate_action = Action::kSelectNumber,
                       .candidate_number = number},
                      true);
  EXPECT_EQ(selected.commit, "후보299");
}

TEST_F(KoreanUserSuggestionTest, ReloadsSavedEditsAndMeasuresLookup) {
  using Clock = std::chrono::steady_clock;
  using Micros = std::chrono::duration<double, std::micro>;
  using Match = KoreanUserDictionary::Match;
  UserDictionaryStorage storage;
  ASSERT_TRUE(storage.Lock());
  ASSERT_OK_AND_ASSIGN(const uint64_t id, storage.CreateDictionary("개인"));
  auto* dictionary = storage.GetUserDictionary(id);
  for (int i = 0; i < 1000; ++i) {
    auto* entry = dictionary->add_entries();
    entry->set_key(i % 2 == 0 ? "학교" : "학원");
    entry->set_value("후보" + std::to_string(i));
    entry->set_korean_pos("NNG");
  }
  ASSERT_OK(storage.Save());
  KoreanUserDictionary lookup(std::string(storage.filename()));
  const auto start = Clock::now();
  EXPECT_TRUE(lookup.Lookup(Match::kPrefix, "학", 9).empty());
  const auto initial = Clock::now() - start;
  ASSERT_TRUE(WaitForUserCandidate(lookup, "학교", "후보0"));
  const auto cold_ready = Clock::now() - start;

  std::vector<double> durations;
  durations.reserve(2000);
  for (int sample = 0; sample < 2000; ++sample) {
    const auto before = Clock::now();
    const auto rows = lookup.Lookup(Match::kPrefix, "학", 9);
    durations.push_back(Micros(Clock::now() - before).count());
    ASSERT_EQ(rows.size(), 9);
  }
  std::ranges::sort(durations);
  std::cout << "Korean user dictionary lookup us, entries=1000 n=2000 schedule="
            << Micros(initial).count()
            << " ready=" << Micros(cold_ready).count()
            << " p95=" << durations[1900] << '\n';

  dictionary->mutable_entries(0)->set_value("새 후보");
  ASSERT_OK(storage.Save());
  ASSERT_TRUE(WaitForUserCandidate(lookup, "학교", "새 후보"));
}

TEST_F(KoreanUserSuggestionTest, DuplicateRunDoesNotHideNextCandidate) {
  UserDictionaryStorage storage;
  ASSERT_TRUE(storage.Lock());
  ASSERT_OK_AND_ASSIGN(const uint64_t id, storage.CreateDictionary("개인"));
  auto* dictionary = storage.GetUserDictionary(id);
  for (int i = 0; i < 10000; ++i) {
    auto* entry = dictionary->add_entries();
    entry->set_key("학교");
    entry->set_value("學校");
    entry->set_korean_pos("NNG");
  }
  auto* entry = dictionary->add_entries();
  entry->set_key("학교");
  entry->set_value("배움터");
  entry->set_korean_pos("NNG");
  // Older databases could exceed today's per-reading registration limit.
  ASSERT_OK(FileUtil::SetContents(storage.filename(),
                                  storage.GetProto().SerializeAsString()));
  KoreanUserDictionary lookup(std::string(storage.filename()));
  ASSERT_TRUE(WaitForUserCandidate(lookup, "학교", "學校"));
  const auto start = std::chrono::steady_clock::now();
  const auto rows =
      lookup.Lookup(KoreanUserDictionary::Match::kPrefix, "학", 9);
  const auto elapsed = std::chrono::steady_clock::now() - start;
  ASSERT_EQ(rows.size(), 2);
  EXPECT_EQ(rows[1].text, "배움터");
  std::cout << "Korean dictionary 10,000 duplicates lookup us="
            << std::chrono::duration<double, std::micro>(elapsed).count()
            << '\n';
}

TEST(KoreanSuggestionsTest, DeferredSuggestionOutputCarriesWholeEojeol) {
  KoreanSession session(KoreanLayout::kDubeolsik);
  session.EnableSuggestions({.now = FrozenSuggestionTime});
  Type(session, "dlTtmqs");
  const auto output =
      session.SendKey(Physical('l'), true, nullptr, true, {}, true);
  ASSERT_TRUE(output.suggestion_query);
  EXPECT_EQ(output.suggestion_word, "있습니");
}

TEST(KoreanSuggestionsTest, CompletionUsesMovedFinalCompositionState) {
  KoreanSession session(KoreanLayout::kDubeolsik);
  session.EnableSuggestions({.now = FrozenSuggestionTime});
  Type(session, "qkqm");
  ASSERT_TRUE(session.HasSuggestions());
  EXPECT_TRUE(HasRow(session, "밥을"));
}

TEST(KoreanSuggestionsTest, CompletionReplacesWholeEojeolOnAccept) {
  KoreanSession session(KoreanLayout::kDubeolsik);
  session.EnableSuggestions({.now = FrozenSuggestionTime});
  EXPECT_EQ(Type(session, "dlTtmqsl"), "있습");
  ASSERT_EQ(session.Preedit(), "니");
  ASSERT_TRUE(HasAnnotation(session, "완성"));
  const auto replacement = session.candidates()->front().text;
  session.MarkHanjaPresented();
  const auto armed = session.SendKey(
      {.kind = Kind::kBoundary, .candidate_action = Action::kTab}, true,
      nullptr, true);
  EXPECT_TRUE(armed.suggestion_ui_only);
  EXPECT_TRUE(session.SuggestionArmed());
  session.MarkHanjaPresented();
  const auto selected =
      session.SendKey({.kind = Kind::kEnter}, true, nullptr, true);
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
  const auto repair_armed = session.SendKey(
      {.kind = Kind::kBoundary, .candidate_action = Action::kTab},
      false, nullptr, true);
  EXPECT_TRUE(repair_armed.suggestion_ui_only);
  session.MarkHanjaPresented();
  EXPECT_EQ(session.SendKey({.kind = Kind::kEnter}, false, nullptr, true).commit,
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

TEST(KoreanSuggestionsTest, ShiftTabArmsFromTheLastRow) {
  KoreanSession session(KoreanLayout::kDubeolsik);
  session.EnableSuggestions({.now = FrozenSuggestionTime});
  Type(session, "dlT");
  ASSERT_TRUE(session.HasSuggestions());
  const auto* rows = session.candidates();
  ASSERT_GT(rows->size(), 1);
  const std::string last = rows->back().text;
  session.MarkHanjaPresented();
  const auto armed = session.SendKey(
      {.kind = Kind::kBoundary,
       .shift = true,
       .candidate_action = Action::kTab},
      true, nullptr, true);
  EXPECT_TRUE(armed.suggestion_ui_only);
  EXPECT_TRUE(armed.commit.empty());
  EXPECT_TRUE(session.SuggestionArmed());
  EXPECT_EQ(session.candidate_index(), rows->size() - 1);
  session.MarkHanjaPresented();
  const auto selected = session.SendKey({.kind = Kind::kEnter}, true, nullptr,
                                        true);
  EXPECT_EQ(selected.commit, last);
  EXPECT_EQ(selected.suggestion_original, "있");
}

TEST(KoreanSuggestionsTest, CorrectorHasCapacityAlongsideLearnedCompletion) {
  KoreanSession session(KoreanLayout::kDubeolsik);
  session.EnableSuggestions(
      {.typo = true, .learning = true, .now = FrozenSuggestionTime});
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
  const auto armed = session.SendKey(
      {.kind = Kind::kBoundary, .candidate_action = Action::kTab}, true,
      nullptr, true);
  EXPECT_TRUE(armed.suggestion_ui_only);
  session.MarkHanjaPresented();
  const auto accepted = session.SendKey({.kind = Kind::kEnter}, true, nullptr,
                                        true);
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

TEST(KoreanSuggestionsTest, TypoCandidatesAreOptIn) {
  KoreanSession session(KoreanLayout::kDubeolsik);
  session.EnableSuggestions({.completion = false, .now = FrozenSuggestionTime});
  Type(session, "dlTtmqslwk");
  EXPECT_FALSE(HasRow(session, "있습니다"));
  EXPECT_FALSE(HasAnnotation(session, "오타 수정"));
}

TEST(KoreanSuggestionsTest, TypoCandidatesRequireAnUnknownOriginalAndMargin) {
  KoreanSession session(KoreanLayout::kDubeolsik);
  session.EnableSuggestions(
      {.completion = false, .typo = true, .now = FrozenSuggestionTime});
  Type(session, "ap");
  EXPECT_EQ(session.Preedit(), "메");
  // The embedded frequency of 네 is 11, giving a flat score of about 2.46.
  EXPECT_FALSE(HasRow(session, "네"));
  session.Reset();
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

TEST(KoreanSuggestionsTest, LearningDuringHistorySaveIsNotDropped) {
  KoreanSession session(KoreanLayout::kDubeolsik);
  session.EnableSuggestions({.learning = true, .now = FrozenSuggestionTime});
  ASSERT_TRUE(KoreanSuggestionModel::ClearHistory());
  ASSERT_TRUE(KoreanSuggestionModel::WaitForHistorySaveForTest());
  const auto* model = session.suggestion_model();

  for (int i = 0; i < 256; ++i) {
    model->Learn({.previous = StressWord(i, 24),
                  .word = StressWord(i + 10000, 24)});
  }
  ASSERT_TRUE(KoreanSuggestionModel::WaitForHistorySaveForTest());

  constexpr int kRounds = 24;
  for (int round = 0; round < kRounds; ++round) {
    model->Learn({.word = StressWord(20000 + round),
                  .accepted_completion = true});
    const uint64_t boundary_key = 0x50000000ULL + round;
    const std::string previous = StressWord(30000 + round);
    const std::string word = StressWord(40000 + round);
    std::thread learner([&] {
      model->LearnBoundary(boundary_key, true);
      model->LearnBoundary(boundary_key, true);
      model->Learn({.previous = previous, .word = word});
    });
    for (int i = 0; i < 8; ++i) {
      model->LearnBoundary(0x60000000ULL + round * 8 + i, i % 2 == 0);
    }
    learner.join();
    ASSERT_TRUE(KoreanSuggestionModel::WaitForHistorySaveForTest());
    EXPECT_EQ(model->BoundaryPreference(boundary_key), true);
    const auto rows = model->Suggest(
        KoreanSuggestionModel::Query::kAfterSpace, previous);
    EXPECT_TRUE(std::ranges::find(rows, word, &KoreanSuggestion::text) !=
                rows.end());
  }
  EXPECT_TRUE(KoreanSuggestionModel::ClearHistory());
  EXPECT_TRUE(KoreanSuggestionModel::WaitForHistorySaveForTest());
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
  enabled.EnableSuggestions({.typo = true});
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
