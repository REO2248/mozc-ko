// Copyright 2026, mozc-ko contributors.
// SPDX-License-Identifier: BSD-3-Clause

#include "session/korean_session.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <fstream>
#include <iostream>
#include <iterator>
#include <memory>
#include <optional>
#include <sstream>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#ifdef _WIN32
#include "base/password_manager.h"
#endif
#include "base/file_util.h"
#include "base/process_mutex.h"
#include "base/system_util.h"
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
  EXPECT_EQ(session.candidate_reading(), "학교");
  Open({});
  EXPECT_EQ(session.candidate_reading(), "생활");
  Open({});
  EXPECT_EQ(session.candidate_reading(), "학교생활");
  EXPECT_EQ(session.SendKey(Number(0), true).commit, "學校生活");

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
      std::vector<KoreanSuggestion> rows;
      for (const auto& row : candidates)
        rows.push_back({std::string(row.text), {}});
      EXPECT_FALSE(RankHanjaByContext(
          example.span, HanjaContextWords(example.left, example.right), rows))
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
  EXPECT_EQ(top1[1], top1[0]);
  EXPECT_EQ(top3[1], top3[0]);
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

}  // namespace
}  // namespace mozc
