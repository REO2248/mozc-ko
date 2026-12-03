// Copyright 2026, mozc-ko contributors.
// SPDX-License-Identifier: BSD-3-Clause

#include "ko_typo/corrector.h"

#include <array>
#include <chrono>
#include <cstddef>
#include <limits>
#include <map>
#include <memory>
#include <set>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "absl/functional/function_ref.h"
#include "hangul/engine.h"
#include "hangul/keycode.h"
#include "hangul/layout.h"
#include "hangul/layout.pb.h"
#include "ko_typo/edits.h"
#include "ko_typo/keyboard_geometry.h"
#include "ko_typo/replay.h"
#include "testing/gunit.h"

namespace mozc::ko_typo {
namespace internal {

struct CorrectorTestPeer {
  static SearchResult Search(
      const Corrector& corrector, std::span<const hangul::KeyStroke> keys,
      absl::FunctionRef<std::chrono::steady_clock::time_point()> now,
      size_t limit = 3) {
    return corrector.SearchWithClock(keys, limit, now);
  }
};

}  // namespace internal
namespace {

using Clock = std::chrono::steady_clock;
using hangul::KeyStroke;
using internal::CorrectorTestPeer;
using internal::Edit;

constexpr CorrectorOptions kNoMargin{.original_margin_bits = 0};

std::vector<Candidate> SuggestWithFixedClock(const Corrector& corrector,
                                             std::span<const KeyStroke> keys,
                                             size_t limit = 3) {
  return CorrectorTestPeer::Search(
             corrector, keys, [] { return Clock::time_point{}; }, limit)
      .candidates;
}

std::vector<KeyStroke> Keys(std::string_view us) {
  std::vector<KeyStroke> keys;
  for (unsigned char c : us) keys.push_back(hangul::FromUsChar(c).value());
  return keys;
}

std::string Us(std::span<const KeyStroke> keys) {
  std::string us;
  for (auto key : keys) us.push_back(hangul::UsChar(key).value());
  return us;
}

TEST(KeyboardEditsTest, ModelsFiveSingleKeyErrors) {
  const auto layout = hangul::LoadBuiltinLayout("dubeolsik").value();
  const internal::KeyboardEdits edits(*layout);
  std::map<Edit, std::set<std::string>> seen;
  EXPECT_TRUE(
      edits.Visit(Keys("rk"), [&](const auto edited, Edit edit, size_t) {
        EXPECT_TRUE(seen[edit].insert(Us(edited)).second);
        return true;
      }));
  EXPECT_TRUE(seen[Edit::kSubstitute].contains("tk"));  // Same row.
  EXPECT_TRUE(seen[Edit::kSubstitute].contains("dk"));  // Staggered next row.
  EXPECT_FALSE(seen[Edit::kSubstitute].contains("zk"));
  EXPECT_TRUE(seen[Edit::kInsert].contains("rks"));
  EXPECT_TRUE(seen[Edit::kInsert].contains("ark"));
  EXPECT_FALSE(seen[Edit::kInsert].contains("Ark"));  // Equivalent to ark.
  EXPECT_TRUE(seen[Edit::kDelete].contains("k"));
  EXPECT_TRUE(seen[Edit::kDelete].contains("r"));
  EXPECT_TRUE(seen[Edit::kTranspose].contains("kr"));
  EXPECT_TRUE(seen[Edit::kShift].contains("Rk"));
  EXPECT_FALSE(seen[Edit::kShift].contains("rK"));  // Equivalent to rk.

  int visits = 0;
  EXPECT_FALSE(edits.Visit(Keys("rk"), [&](auto, Edit, size_t) {
    ++visits;
    return false;
  }));
  EXPECT_EQ(visits, 1);
}

TEST(KeyboardEditsTest, Uses390NumberAndPunctuationKeys) {
  const auto layout = hangul::LoadBuiltinLayout("sebeolsik-390").value();
  const internal::KeyboardEdits edits(*layout);
  std::map<Edit, std::set<std::string>> seen;
  edits.Visit(Keys("k;4"), [&](const auto edited, Edit edit, size_t) {
    seen[edit].insert(Us(edited));
    return true;
  });
  EXPECT_TRUE(seen[Edit::kSubstitute].contains("kl4"));
  EXPECT_TRUE(seen[Edit::kSubstitute].contains("k;5"));
  EXPECT_FALSE(seen[Edit::kShift].contains("k:4"));  // No Hangul output.
  EXPECT_TRUE(seen[Edit::kInsert].contains("k;41"));
}

TEST(CorrectorTest, KeepsShiftWhenTheNextKeyReadsIt) {
  const auto layout = hangul::LoadLayout(R"pb(
    base: "dubeolsik"
    key {
      key: "KeyQ"
      case { when: "last_key == Shift+KeyK" jamo: "Tㄱ" }
      case { jamo: "Tㅂ" }
    }
  )pb");
  ASSERT_TRUE(layout.ok()) << layout.status();
  hangul::Engine engine(*layout);
  EXPECT_EQ(internal::Replay(engine, Keys("rkq")), "갑");
  EXPECT_EQ(internal::Replay(engine, Keys("rKq")), "각");

  const Corrector corrector(*layout, Vocabulary::FromTsv("각\t8\n"));
  const auto candidates = SuggestWithFixedClock(corrector, Keys("rkq"));
  ASSERT_EQ(candidates.size(), 1);
  EXPECT_EQ(candidates.front().word, "각");
  EXPECT_EQ(candidates.front().edit_cost, internal::Cost(Edit::kShift));
}

TEST(KeyboardEditsTest, PositionsInternationalKeysOnTheirOwnGeometry) {
  const auto has_neighbor = [](std::string_view from, std::string_view to,
                               KeyboardGeometry geometry) {
    for (const auto key : internal::Neighbors({from}, geometry)) {
      if (key.code == to) return true;
    }
    return false;
  };
  EXPECT_TRUE(has_neighbor("IntlRo", "Slash", KeyboardGeometry::kJis));
  EXPECT_TRUE(has_neighbor("IntlYen", "Equal", KeyboardGeometry::kJis));
  EXPECT_TRUE(has_neighbor("IntlBackslash", "KeyZ", KeyboardGeometry::kIso));
  EXPECT_FALSE(has_neighbor("IntlRo", "Slash", KeyboardGeometry::kAnsi));
}

TEST(CorrectorTest, ReplaysFinalMigration390RolesAndOptions) {
  const auto dubeolsik = hangul::LoadBuiltinLayout("dubeolsik").value();
  hangul::Engine two(dubeolsik);
  EXPECT_EQ(internal::Replay(two, Keys("rksk")), "가나");
  hangul::Options options;
  options.set_move_final(false);
  const auto vocab = Vocabulary::FromTsv("가나\t5\n간\t6\n");
  ASSERT_NE(vocab, nullptr);
  const Corrector default_corrector(dubeolsik, vocab);
  const Corrector different_options(dubeolsik, vocab, options);
  EXPECT_TRUE(SuggestWithFixedClock(default_corrector, Keys("rksk")).empty());
  two.SetOptions(options);
  EXPECT_EQ(internal::Replay(two, Keys("rksk")), "간ㅏ");
  const auto with_options =
      SuggestWithFixedClock(different_options, Keys("rksk"));
  ASSERT_EQ(with_options.size(), 1);
  EXPECT_EQ(with_options.front().word, "간");

  const auto sebeolsik = hangul::LoadBuiltinLayout("sebeolsik-390").value();
  hangul::Engine three(sebeolsik);
  EXPECT_EQ(internal::Replay(three, Keys("mfsjea")), "한영");
  const Corrector three_corrector(sebeolsik, Vocabulary::FromTsv("한글\t8\n"));
  const auto candidates =
      SuggestWithFixedClock(three_corrector, Keys("mfskgw7"));
  ASSERT_FALSE(candidates.empty());
  EXPECT_EQ(candidates.front().word, "한글");
}

TEST(CorrectorTest, RanksByFrequencyAndEditCostAndLimitsOutput) {
  const auto layout = hangul::LoadBuiltinLayout("dubeolsik").value();
  const auto vocabulary = Vocabulary::FromTsv("가\t8\n까\t8\n다\t2\n각\t32\n");
  ASSERT_NE(vocabulary, nullptr);
  const Corrector corrector(layout, vocabulary);
  const auto ranked =
      SuggestWithFixedClock(corrector, Keys("zrk"), 10);  // ㅋ가
  ASSERT_FALSE(ranked.empty());
  EXPECT_EQ(ranked.front().word, "가");
  EXPECT_EQ(ranked.front().frequency, 8);
  EXPECT_EQ(ranked.front().edit_cost, internal::Cost(Edit::kDelete));

  const Corrector compare(layout, Vocabulary::FromTsv("까\t8\n차\t8\n"));
  const auto tied = SuggestWithFixedClock(compare, Keys("wk"));
  // Substitution preserves Shift, and never substitutes a distant key.
  EXPECT_TRUE(tied.empty());
  const Corrector by_cost(layout, Vocabulary::FromTsv("까\t8\n다\t8\n각\t32\n"),
                          hangul::Options(), kNoMargin);
  const auto candidates = SuggestWithFixedClock(by_cost, Keys("rk"), 10);
  ASSERT_EQ(candidates.size(), 3);
  EXPECT_EQ(candidates[0].word, "각");
  EXPECT_EQ(candidates[1].word, "까");
  EXPECT_EQ(candidates[2].word, "다");
  EXPECT_GT(candidates[0].score, candidates[1].score);
  EXPECT_GT(candidates[1].score, candidates[2].score);
  EXPECT_EQ(SuggestWithFixedClock(by_cost, Keys("rk"), 1).size(), 1);
  EXPECT_TRUE(SuggestWithFixedClock(by_cost, Keys("rk"), 0).empty());
}

TEST(CorrectorTest, FrequentInputNeverProducesSuggestions) {
  const auto layout = hangul::LoadBuiltinLayout("dubeolsik").value();
  const Corrector frequent(layout, Vocabulary::FromTsv("가\t5\n까\t100\n"));
  EXPECT_TRUE(SuggestWithFixedClock(frequent, Keys("rk")).empty());
  const Corrector uncommon(layout, Vocabulary::FromTsv("가\t1\n까\t100\n"));
  const auto candidates = SuggestWithFixedClock(uncommon, Keys("rk"));
  ASSERT_EQ(candidates.size(), 1);
  EXPECT_EQ(candidates.front().word, "까");
  const Corrector weak_evidence(layout, Vocabulary::FromTsv("가\t3\n까\t4\n"));
  EXPECT_TRUE(SuggestWithFixedClock(weak_evidence, Keys("rk")).empty());
  EXPECT_TRUE(SuggestWithFixedClock(uncommon, Keys("r k")).empty());
  EXPECT_TRUE(SuggestWithFixedClock(uncommon, {}).empty());
  EXPECT_TRUE(
      SuggestWithFixedClock(uncommon, Keys(std::string(33, 'r'))).empty());
}

TEST(CorrectorTest, BreaksScoreTiesByWord) {
  const auto layout = hangul::LoadBuiltinLayout("dubeolsik").value();
  // Both replacements of R (F and T) use the same finger.
  const Corrector corrector(layout, Vocabulary::FromTsv("라\t4\n사\t4\n"),
                            hangul::Options(), kNoMargin);
  const auto candidates = SuggestWithFixedClock(corrector, Keys("rk"));
  ASSERT_EQ(candidates.size(), 2);
  EXPECT_EQ(candidates[0].score, candidates[1].score);
  EXPECT_EQ(candidates[0].word, "라");
  EXPECT_EQ(candidates[1].word, "사");
}

TEST(CorrectorTest, RecoversASymbolShiftSlip) {
  const auto layout = hangul::LoadBuiltinLayout("sebeolsik-390").value();
  const Corrector corrector(layout, Vocabulary::FromTsv("허\t8\n"));
  const auto candidates = SuggestWithFixedClock(corrector, Keys("mT"));
  ASSERT_EQ(candidates.size(), 1);
  EXPECT_EQ(candidates.front().word, "허");
  EXPECT_EQ(candidates.front().edit_cost, internal::Cost(Edit::kShift));
}

TEST(CorrectorTest, RecoversAllFiveEditsThroughComposition) {
  const auto layout = hangul::LoadBuiltinLayout("dubeolsik").value();
  const Corrector corrector(layout, Vocabulary::FromTsv("한글\t8\n"),
                            hangul::Options(), kNoMargin);
  for (const std::string_view typo :
       {"hksrmf", "ksrmf", "ggksrmf", "kgsrmf", "gksRmf"}) {
    SCOPED_TRACE(typo);
    const auto candidates = SuggestWithFixedClock(corrector, Keys(typo));
    ASSERT_EQ(candidates.size(), 1);
    EXPECT_EQ(candidates.front().word, "한글");
  }
}

TEST(CorrectorTest, JisBackslashCanBeAQuoteMistype) {
  const std::array<KeyStroke, 2> keys{{{"Backslash"}, {"KeyF"}}};
  const auto vocabulary = Vocabulary::FromTsv("타\t8\n");
  for (auto id : {"sebeolsik-390", "sebeolsik-final"}) {
    SCOPED_TRACE(id);
    const auto layout = hangul::LoadBuiltinLayout(id).value();
    const Corrector ansi(layout, vocabulary);
    EXPECT_TRUE(SuggestWithFixedClock(ansi, keys).empty());

    const Corrector jis(layout, vocabulary, hangul::Options(),
                        {.keyboard = KeyboardGeometry::kJis});
    const auto candidates = SuggestWithFixedClock(jis, keys);
    ASSERT_EQ(candidates.size(), 1);
    EXPECT_EQ(candidates.front().word, "타");
    EXPECT_EQ(candidates.front().edit_cost, internal::Cost(Edit::kSubstitute));
  }
}

TEST(CorrectorTest, UnmappedInternationalWritingKeysCanBeRemoved) {
  const auto layout = hangul::LoadBuiltinLayout("dubeolsik").value();
  const auto vocabulary = Vocabulary::FromTsv("아\t8\n");
  const Corrector ansi(layout, vocabulary);
  const Corrector jis(layout, vocabulary, hangul::Options(),
                      {.keyboard = KeyboardGeometry::kJis});
  const Corrector iso(layout, vocabulary, hangul::Options(),
                      {.keyboard = KeyboardGeometry::kIso});
  for (std::string_view code : {"IntlRo", "IntlYen", "IntlBackslash", "Lang1",
                                "Convert", "KanaMode", "Backspace"}) {
    SCOPED_TRACE(code);
    const std::array<KeyStroke, 3> keys{{{"KeyD"}, {"KeyK"}, {code}}};
    EXPECT_TRUE(SuggestWithFixedClock(ansi, keys).empty());
    const auto jis_candidates = SuggestWithFixedClock(jis, keys);
    const auto iso_candidates = SuggestWithFixedClock(iso, keys);
    if (code == "IntlRo" || code == "IntlYen") {
      ASSERT_EQ(jis_candidates.size(), 1);
      EXPECT_EQ(jis_candidates.front().word, "아");
      EXPECT_TRUE(iso_candidates.empty());
    } else if (code == "IntlBackslash") {
      ASSERT_EQ(iso_candidates.size(), 1);
      EXPECT_EQ(iso_candidates.front().word, "아");
      EXPECT_TRUE(jis_candidates.empty());
    } else {
      EXPECT_TRUE(jis_candidates.empty());
      EXPECT_TRUE(iso_candidates.empty());
    }
  }
}

TEST(CorrectorTest, AdjustableMarginProtectsWinterByDefault) {
  const auto layout = hangul::LoadBuiltinLayout("dubeolsik").value();
  const auto vocabulary = Vocabulary::FromTsv("겨울\t3\n겨우\t12\n");
  hangul::Engine engine(layout);
  EXPECT_EQ(internal::Replay(engine, Keys("rudnf")), "겨울");
  const Corrector conservative(layout, vocabulary);
  EXPECT_TRUE(SuggestWithFixedClock(conservative, Keys("rudnf")).empty());
  const Corrector permissive(layout, vocabulary, hangul::Options(), kNoMargin);
  const auto candidates = SuggestWithFixedClock(permissive, Keys("rudnf"));
  ASSERT_EQ(candidates.size(), 1);
  EXPECT_EQ(candidates.front().word, "겨우");
}

TEST(CorrectorTest, TouchTypingCostPrefersSameFingerWithoutNewProposals) {
  const auto layout = hangul::LoadBuiltinLayout("dubeolsik").value();
  const auto vocabulary = Vocabulary::FromTsv("나\t10\n바\t10\n");
  const auto keys = Keys("ak");  // 마: A is above Z and below Q; S is beside A.
  const Corrector flat(layout, vocabulary, hangul::Options(),
                       {.use_touch_typing_costs = false});
  const Corrector touch(layout, vocabulary);
  const auto baseline = SuggestWithFixedClock(flat, keys);
  ASSERT_EQ(baseline.size(), 2);
  EXPECT_EQ(baseline.front().word, "나");
  const auto ranked = SuggestWithFixedClock(touch, keys);
  ASSERT_EQ(ranked.size(), 2);
  EXPECT_EQ(ranked.front().word, "바");
  const Corrector strict(layout, vocabulary, hangul::Options(),
                         {.original_margin_bits = 2.5});
  EXPECT_TRUE(SuggestWithFixedClock(strict, keys).empty());
}

TEST(CorrectorTest, MixedTextStaysOutOfCorrection) {
  auto layout = std::make_shared<hangul::CompiledLayout>(
      *hangul::LoadBuiltinLayout("dubeolsik").value());
  const auto text_key = hangul::PackKey(hangul::CodeIndex("Minus"), 0);
  layout->keys[text_key].push_back({.is_text = true, .text = "abc"});
  const Corrector corrector(layout, Vocabulary::FromTsv("가\t8\n"),
                            hangul::Options(), kNoMargin);
  hangul::Engine engine(layout);
  EXPECT_EQ(internal::Replay(engine, Keys("rk1")), "가1");
  EXPECT_EQ(internal::Replay(engine, Keys("rk-")), "가abc");
  EXPECT_TRUE(SuggestWithFixedClock(corrector, Keys("rk1")).empty());
  EXPECT_TRUE(SuggestWithFixedClock(corrector, Keys("rk-")).empty());
}

TEST(CorrectorTest, CapsCandidateStorageAndKeepsBestResults) {
  const auto layout = hangul::LoadBuiltinLayout("dubeolsik").value();
  const auto vocabulary = Vocabulary::FromTsv(
      "가\t1\n나\t2\n다\t3\n라\t4\n마\t5\n바\t6\n사\t7\n"
      "아\t8\n자\t9\n차\t10\n카\t11\n타\t12\n파\t13\n하\t14\n");
  const Corrector corrector(layout, vocabulary);
  const auto result = CorrectorTestPeer::Search(
      corrector, Keys("k"), [] { return Clock::time_point{}; },
      std::numeric_limits<size_t>::max());
  ASSERT_EQ(result.candidates.size(), Corrector::kMaxCandidates);
  EXPECT_FALSE(result.timed_out);
  EXPECT_EQ(result.candidates.front().word, "하");
  EXPECT_EQ(result.candidates.back().word, "사");
}

TEST(CorrectorTest, CapsReplayAndRejectsOversizedTextBindingsBeforeReplay) {
  auto layout = std::make_shared<hangul::CompiledLayout>(
      *hangul::LoadBuiltinLayout("dubeolsik").value());
  const auto key_r = hangul::PackKey(hangul::CodeIndex("KeyR"), 0);
  auto& binding = layout->keys[key_r].front();
  binding.is_text = true;
  const auto keys = Keys(std::string(Corrector::kMaxStrokes, 'r'));
  const auto vocabulary = Vocabulary::FromTsv("가\t8\n");

  for (size_t i = 0; i < internal::kMaxReplayBytes / 3; ++i) {
    binding.text += "가";
  }
  hangul::Engine engine(layout);
  EXPECT_FALSE(internal::Replay(engine, keys).has_value());
  EXPECT_TRUE(internal::Replay(engine, std::span(keys).first(1)).has_value());
  const Corrector bounded(layout, vocabulary);
  EXPECT_TRUE(SuggestWithFixedClock(bounded, keys).empty());

  auto oversized_layout = std::make_shared<hangul::CompiledLayout>(*layout);
  oversized_layout->keys[key_r].front().text.assign(1024 * 1024, 'x');
  const Corrector oversized(oversized_layout, vocabulary);
  int checks = 0;
  const auto result = CorrectorTestPeer::Search(oversized, keys, [&] {
    ++checks;
    return Clock::time_point{};
  });
  EXPECT_TRUE(result.candidates.empty());
  EXPECT_FALSE(result.timed_out);
  EXPECT_EQ(checks, 1);
}

TEST(CorrectorTest, DeadlineStopsOriginalReplay) {
  const auto layout = hangul::LoadBuiltinLayout("dubeolsik").value();
  const Corrector corrector(layout, Vocabulary::FromTsv("가\t8\n"));
  const auto keys = Keys(std::string(Corrector::kMaxStrokes, 'r'));
  size_t checks = 0;
  const auto result = CorrectorTestPeer::Search(corrector, keys, [&] {
    // The 32 preflight checks and the first replay stroke fit.
    return Clock::time_point{} +
           std::chrono::milliseconds(++checks > keys.size() + 2 ? 2 : 0);
  });
  EXPECT_TRUE(result.timed_out);
  EXPECT_TRUE(result.candidates.empty());
  EXPECT_LE(checks, keys.size() + 4);
}

TEST(ReplayTest, DeadlineStopsBeforeTheNextEditedStroke) {
  const auto layout = hangul::LoadBuiltinLayout("dubeolsik").value();
  hangul::Engine engine(layout);
  int checks = 0;
  EXPECT_FALSE(internal::ReplaySuffix(engine, Keys("rksk"), true, {}, [&] {
                 return ++checks == 1;
               }).has_value());
  EXPECT_EQ(engine.Preedit(), "ㄱ");
  EXPECT_EQ(checks, 2);
}

TEST(CorrectorTest, DeadlineDiscardsAlreadyRankedCandidates) {
  const auto layout = hangul::LoadBuiltinLayout("dubeolsik").value();
  const Corrector corrector(layout, Vocabulary::FromTsv("가\t8\n"));
  const auto typo = Keys("zrk");
  size_t full_checks = 0;
  const auto full = CorrectorTestPeer::Search(corrector, typo, [&] {
    ++full_checks;
    return Clock::time_point{};
  });
  ASSERT_EQ(full.candidates.size(), 1);
  size_t checks = 0;
  const auto partial = CorrectorTestPeer::Search(corrector, typo, [&] {
    return Clock::time_point{} +
           std::chrono::milliseconds(++checks >= full_checks - 1 ? 2 : 0);
  });
  EXPECT_TRUE(partial.timed_out);
  EXPECT_TRUE(partial.candidates.empty());
}

TEST(VocabularyTest, RejectsInvalidData) {
  const auto vocabulary = Vocabulary::FromTsv("# CC0\r\n가\t3\r\n");
  ASSERT_NE(vocabulary, nullptr);
  EXPECT_EQ(vocabulary->Frequency("가"), 3);
  EXPECT_EQ(vocabulary->Frequency("나"), 0);
  EXPECT_EQ(Vocabulary::FromTsv("가\t1\n가\t2\n"), nullptr);
  EXPECT_EQ(Vocabulary::FromTsv("가\t4294967296\n"), nullptr);
  EXPECT_EQ(Vocabulary::FromTsv("가\t0\n"), nullptr);
  EXPECT_EQ(Vocabulary::FromTsv("가\t1\n"), nullptr);
}

}  // namespace
}  // namespace mozc::ko_typo
