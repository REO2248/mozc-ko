#include "ko_predict/predictor.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <iostream>
#include <iterator>
#include <memory>
#include <random>
#include <sstream>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "gtest/gtest.h"
#include "hangul/jamo.h"
#include "ko_predict/benchmark_support.h"
#include "rules_cc/cc/runfiles/runfiles.h"

namespace mozc::ko_predict {
namespace {

constexpr auto kStandard = FieldMode::kStandard;
constexpr auto kPersonalized = FieldMode::kPersonalized;
constexpr auto kSensitive = FieldMode::kSensitive;
constexpr int64_t kNow = 1'700'000'000;
constexpr int64_t kWeek = 7 * 24 * 60 * 60;

std::string fixture;
std::string bundled;
std::string expected_notice;
const std::string kEmptyHistory("KOH2\0\0\0\0", 8);

uint32_t Read32(std::string_view bytes, size_t offset) {
  uint32_t value = 0;
  for (size_t i = 0; i < 4; ++i) {
    value |= uint32_t{static_cast<unsigned char>(bytes[offset + i])} << (8 * i);
  }
  return value;
}

size_t CoreModelSize(std::string_view model) {
  const uint32_t nodes = Read32(model, 4);
  const uint32_t words = Read32(model, 8);
  const uint32_t successors = Read32(model, 12);
  const uint32_t surfaces = Read32(model, 16);
  return 20 + 13ULL * nodes - 1 + 12ULL * words + 4ULL * successors +
         surfaces;
}


class PredictorTest : public testing::Test {
 protected:
  void SetUp() override {
    predictor = Predictor::FromModel(fixture);
    ASSERT_NE(predictor, nullptr);
  }

  std::unique_ptr<Predictor> predictor;
};

TEST_F(PredictorTest, RanksSurfaceFormsByFrequency) {
  EXPECT_EQ(
      predictor->Complete("학", kStandard, kNow),
      (std::vector<std::string>{"학교에서", "학교에", "학교", "학급에서"}));
  EXPECT_EQ(predictor->Complete("학교에", kStandard, kNow),
            (std::vector<std::string>{"학교에서"}));
  EXPECT_EQ(predictor->Complete("학", kStandard, kNow, 1),
            (std::vector<std::string>{"학교에서"}));
}

TEST_F(PredictorTest, HandlesIncompleteSyllablesAndConjoiningJamo) {
  EXPECT_EQ(predictor->Complete("하ㄱ", kStandard, kNow),
            (std::vector<std::string>{"학교에서", "학교에", "하계", "학교",
                                      "학급에서"}));
  EXPECT_EQ(predictor->Complete("학", kStandard, kNow),
            predictor->Complete("학", kStandard, kNow));
  EXPECT_EQ(predictor->Complete("ㅎ", kStandard, kNow, 1),
            (std::vector<std::string>{"학교에서"}));
  EXPECT_EQ(predictor->Complete("ᄒㅏ", kStandard, kNow, 1),
            (std::vector<std::string>{"학교에서"}));
}

TEST_F(PredictorTest, MorphBackoffCompletesStemEndings) {
  EXPECT_EQ(predictor->Complete("먹", kStandard, kNow),
            (std::vector<std::string>{"먹었다", "먹고", "먹으면"}));
  EXPECT_EQ(predictor->Complete("먹으", kStandard, kNow),
            (std::vector<std::string>{"먹으면"}));
}

TEST_F(PredictorTest, RecentEndingReranksMorphBackoff) {
  ASSERT_EQ(predictor->Complete("먹", kPersonalized, kNow).front(), "먹었다");
  predictor->LearnCompletion("보고", kPersonalized, kNow);
  EXPECT_EQ(predictor->Complete("먹", kPersonalized, kNow).front(), "먹고");
}

TEST_F(PredictorTest, CompositionStateRecoversSplitCompoundFinal) {
  EXPECT_EQ(predictor->CompleteComposition("달", 0x1100, 0x1175, 0,
                                           kStandard, kNow),
            (std::vector<std::string>{"닭이"}));
}

TEST_F(PredictorTest, RejectsInvalidOrEmptyPrefixes) {
  for (const auto* prefix : {"", "학교 ", "123", "ㄱㄱ", "\xFF"}) {
    EXPECT_TRUE(predictor->Complete(prefix, kStandard, kNow).empty());
  }
  EXPECT_TRUE(predictor->Complete("학", kStandard, kNow, 0).empty());
  EXPECT_TRUE(predictor->NextAfterSpace("학교", kStandard, kNow, 0).empty());
}

TEST_F(PredictorTest, SeededQueriesAndModelBytes) {
  constexpr unsigned kSeed = 0x50524544;
  constexpr std::string_view kParts[] = {
      "학",   "학", "교", "하",   "ㄱ",       "ㅎ",
      "에서", " ",    "🙂", "\x80", "\xf0\x9f", "\xed\xa0\x80",
  };
  constexpr FieldMode kModes[] = {kStandard, kPersonalized, kSensitive};
  constexpr struct {
    std::string_view nfc;
    std::string_view nfd;
  } kFixturePrefixes[] = {
      {"학교", "학교"},
      {"학교에", "학교에"},
      {"학급", "학급"},
  };
  std::mt19937 random(kSeed);
  for (int trial = 0; trial < 512; ++trial) {
    SCOPED_TRACE(kSeed);
    SCOPED_TRACE(trial);
    std::string input;
    const unsigned count = trial % 4 == 0 ? random() % 128 : random() % 5;
    for (unsigned i = 0; i < count; ++i) {
      input += kParts[random() % std::size(kParts)];
    }
    const auto mode = kModes[random() % std::size(kModes)];
    const size_t limit = random() % 10;
    if (trial % 4 == 1) {
      const auto [nfc, nfd] =
          kFixturePrefixes[random() % std::size(kFixturePrefixes)];
      const auto field = trial % 8 == 1 ? kStandard : kPersonalized;
      const auto rows = predictor->Complete(nfc, field, kNow, 1 + limit);
      ASSERT_FALSE(rows.empty()) << nfc;
      EXPECT_EQ(rows, predictor->Complete(nfd, field, kNow, 1 + limit));
      EXPECT_TRUE(std::ranges::all_of(
          rows, [nfc](std::string_view row) { return row.starts_with(nfc); }));
    }
    for (const bool next : {false, true}) {
      const auto rows =
          next ? predictor->NextAfterSpace(input, mode, kNow, limit)
               : predictor->Complete(input, mode, kNow, limit);
      ASSERT_LE(rows.size(), std::min(limit, Predictor::kMaxCandidates));
      if (mode == kSensitive || (!next && !hangul::DecodeUtf8(input))) {
        ASSERT_TRUE(rows.empty());
      }
      for (auto row = rows.begin(); row != rows.end(); ++row) {
        const auto text = hangul::DecodeUtf8(*row);
        ASSERT_TRUE(text && !text->empty());
        EXPECT_TRUE(std::ranges::all_of(*text, [](char32_t c) {
          return c >= hangul::kSBase && c < hangul::kSBase + hangul::kSCount;
        }));
        EXPECT_EQ(std::find(rows.begin(), row, *row), row);
      }
    }
    std::string model = fixture;
    model.resize(random() % model.size());
    // A truncation exactly at the KOP1/KPM1 boundary is a valid older model.
    EXPECT_EQ(Predictor::FromModel(model) != nullptr,
              model.size() == CoreModelSize(fixture));
  }
}

TEST_F(PredictorTest, PrunesBigramAndFillsFromUnigrams) {
  EXPECT_EQ(predictor->NextAfterSpace("학교에서", kStandard, kNow, 3),
            (std::vector<std::string>{"공부해요", "만나요", "학교에서"}));
  EXPECT_EQ(predictor->NextAfterSpace("학교에", kStandard, kNow, 2),
            (std::vector<std::string>{"가요", "학교에서"}));
  const auto backoff = predictor->NextAfterSpace("", kStandard, kNow);
  EXPECT_EQ(backoff.size(), Predictor::kMaxCandidates);
  ASSERT_FALSE(backoff.empty());
  EXPECT_EQ(backoff.front(), "학교에서");
  for (const auto* previous : {"없는말", "하계", "학교"}) {
    EXPECT_EQ(predictor->NextAfterSpace(previous, kStandard, kNow, 999),
              backoff);
  }
}

TEST_F(PredictorTest, LearnsOutOfVocabularyWordsAndDeduplicates) {
  predictor->LearnCompletion("학교에서", kPersonalized, kNow);
  predictor->LearnCompletion("학교친구", kPersonalized, kNow);
  predictor->LearnCompletion("학교친구", kPersonalized, kNow);
  EXPECT_EQ(predictor->Complete("학", kPersonalized, kNow),
            (std::vector<std::string>{"학교친구", "학교에서", "학교에", "학교",
                                      "학급에서"}));
  predictor->LearnPair("새학교", "학교친구", kPersonalized, kNow);
  EXPECT_EQ(predictor->NextAfterSpace("새학교", kPersonalized, kNow, 1),
            (std::vector<std::string>{"학교친구"}));
  EXPECT_EQ(predictor->NextAfterSpace("학교에서", kPersonalized, kNow, 1),
            (std::vector<std::string>{"공부해요"}));
}

TEST_F(PredictorTest, SensitiveAndStandardModesDoNotLearn) {
  predictor->LearnCompletion("학원생", kPersonalized, kNow);
  predictor->LearnPair("학교에서", "학원생", kPersonalized, kNow);
  for (const auto mode : {kSensitive, kStandard}) {
    predictor->LearnCompletion("비밀누설", mode, kNow);
    predictor->LearnPair("학교에서", "비밀누설", mode, kNow);
  }
  EXPECT_TRUE(predictor->Complete("학", kSensitive, kNow).empty());
  EXPECT_TRUE(predictor->NextAfterSpace("학교에서", kSensitive, kNow).empty());
  EXPECT_TRUE(predictor->Complete("학원생", kPersonalized, kNow).empty());
  EXPECT_TRUE(predictor->Complete("학원", kStandard, kNow).empty());
  EXPECT_TRUE(predictor->Complete("비밀", kPersonalized, kNow).empty());
  EXPECT_EQ(predictor->NextAfterSpace("학교에서", kPersonalized, kNow, 2),
            (std::vector<std::string>{"학원생", "공부해요"}));
  std::ostringstream history;
  ASSERT_TRUE(predictor->SaveHistory(history, kNow));
  EXPECT_EQ(history.str().find("비밀누설"), std::string::npos);
}

TEST_F(PredictorTest, DecaysHistoryAndExpiresInactiveWords) {
  for (int i = 0; i < 2; ++i) {
    predictor->LearnCompletion("학원생", kPersonalized, kNow);
  }
  EXPECT_EQ(predictor->Complete("학원", kPersonalized, kNow + kWeek),
            (std::vector<std::string>{"학원생"}));
  EXPECT_TRUE(
      predictor->Complete("학원", kPersonalized, kNow + 2 * kWeek).empty());
  std::ostringstream expired;
  EXPECT_TRUE(predictor->SaveHistory(expired, kNow + 2 * kWeek));
  EXPECT_EQ(expired.str(), kEmptyHistory);
}

TEST_F(PredictorTest, PersistsClearAndForget) {
  predictor->LearnCompletion("학원생", kPersonalized, kNow);
  predictor->LearnPair("새학교", "학원생", kPersonalized, kNow);
  predictor->LearnPair("학원생", "발표해요", kPersonalized, kNow);
  std::ostringstream saved;
  ASSERT_TRUE(predictor->SaveHistory(saved, kNow));
  predictor->ClearHistory();
  EXPECT_TRUE(predictor->Complete("학원", kPersonalized, kNow).empty());
  std::istringstream input(saved.str());
  ASSERT_TRUE(predictor->LoadHistory(input, kNow));
  EXPECT_EQ(predictor->Complete("학원", kPersonalized, kNow),
            (std::vector<std::string>{"학원생"}));
  EXPECT_EQ(predictor->NextAfterSpace("새학교", kPersonalized, kNow, 1),
            (std::vector<std::string>{"학원생"}));
  predictor->Forget("학원생");
  std::ostringstream forgotten;
  ASSERT_TRUE(predictor->SaveHistory(forgotten, kNow));
  EXPECT_EQ(forgotten.str(), kEmptyHistory);
  std::istringstream reload(forgotten.str());
  ASSERT_TRUE(predictor->LoadHistory(reload, kNow));
  EXPECT_TRUE(predictor->Complete("학원", kPersonalized, kNow).empty());
}

TEST_F(PredictorTest, HistorySnapshotIsIndependentOfLaterLearning) {
  constexpr uint64_t key = 0x123456789abcdef0ULL;
  predictor->LearnBoundary(key, true, kPersonalized, kNow);
  predictor->LearnBoundary(key, true, kPersonalized, kNow);
  predictor->LearnCompletion("학원생", kPersonalized, kNow);
  const auto snapshot = predictor->SnapshotHistory();
  predictor->LearnBoundary(key, false, kPersonalized, kNow);
  predictor->LearnBoundary(key, false, kPersonalized, kNow);
  predictor->LearnCompletion("다른말", kPersonalized, kNow);

  std::ostringstream saved;
  ASSERT_TRUE(Predictor::SaveHistorySnapshot(snapshot, saved, kNow));
  predictor->ClearHistory();
  std::istringstream reload(saved.str());
  ASSERT_TRUE(predictor->LoadHistory(reload, kNow));
  EXPECT_EQ(predictor->BoundaryPreference(key, kPersonalized, kNow), true);
  EXPECT_EQ(predictor->Complete("학원", kPersonalized, kNow),
            (std::vector<std::string>{"학원생"}));
  EXPECT_TRUE(predictor->Complete("다른", kPersonalized, kNow).empty());
}

TEST_F(PredictorTest, EvictsLeastRecentlyUsedAndBoundsSerializedHistory) {
  constexpr size_t kEntries = Predictor::kMaxHistoryEntries;
  std::string context;
  for (int i = 0; i < 32; ++i) {
    context += "가";
  }
  std::string long_stem;
  for (int i = 0; i < 30; ++i) {
    long_stem += "나";
  }
  for (size_t i = 0; i < kEntries; ++i) {
    predictor->LearnPair(context, HistoryWord(i, long_stem), kPersonalized,
                         kNow);
  }
  // Refresh the first pair, then insert one more to evict the second pair.
  predictor->LearnPair(context, HistoryWord(0, long_stem), kPersonalized, kNow);
  predictor->LearnPair(context, HistoryWord(kEntries, long_stem), kPersonalized,
                       kNow);
  std::ostringstream saved;
  ASSERT_TRUE(predictor->SaveHistory(saved, kNow));
  EXPECT_EQ(saved.str().size(), kEmptyHistory.size() + kEntries * 204);
  EXPECT_LE(saved.str().size(), Predictor::kMaxHistoryBytes);
  EXPECT_EQ(saved.str().find(HistoryWord(1, long_stem)), std::string::npos);
  std::istringstream reload(saved.str());
  ASSERT_TRUE(predictor->LoadHistory(reload, kNow));
  EXPECT_EQ(predictor->NextAfterSpace(context, kPersonalized, kNow, 1),
            (std::vector<std::string>{HistoryWord(0, long_stem)}));
}

TEST_F(PredictorTest, RejectsMalformedOrOversizedHistoryTransactionally) {
  predictor->LearnCompletion("학원생", kPersonalized, kNow);
  for (const std::string bad :
       {std::string("KOH2\x01\0\0\0?", 9), std::string("KOH1"),
        std::string(Predictor::kMaxHistoryBytes + 1, '!')}) {
    std::istringstream input(bad);
    EXPECT_FALSE(predictor->LoadHistory(input, kNow));
    EXPECT_EQ(predictor->Complete("학원", kPersonalized, kNow),
              (std::vector<std::string>{"학원생"}));
  }
}

TEST_F(PredictorTest, RejectsTruncationAtHistoryRecordBoundaries) {
  predictor->LearnCompletion("학원생", kPersonalized, kNow);
  std::ostringstream one_record;
  ASSERT_TRUE(predictor->SaveHistory(one_record, kNow));
  predictor->LearnCompletion("학원수업", kPersonalized, kNow);
  std::ostringstream two_records;
  ASSERT_TRUE(predictor->SaveHistory(two_records, kNow));
  const auto original = predictor->Complete("학원", kPersonalized, kNow);
  ASSERT_EQ(original.size(), 2);
  const std::string saved = two_records.str();
  for (const size_t length :
       {kEmptyHistory.size(), one_record.str().size(), saved.size() - 1}) {
    std::istringstream truncated(saved.substr(0, length));
    EXPECT_FALSE(predictor->LoadHistory(truncated, kNow)) << length;
    EXPECT_EQ(predictor->Complete("학원", kPersonalized, kNow), original);
  }
  std::istringstream with_trailing_data(saved + 'x');
  EXPECT_FALSE(predictor->LoadHistory(with_trailing_data, kNow));
  EXPECT_EQ(predictor->Complete("학원", kPersonalized, kNow), original);
}


TEST_F(PredictorTest, PersistsBoundaryPreferencesAndEndings) {
  constexpr uint64_t key = 0x123456789abcdef0ULL;
  predictor->LearnBoundary(key, true, kPersonalized, kNow);
  predictor->LearnBoundary(key, true, kPersonalized, kNow + 1);
  predictor->LearnCompletion("보고", kPersonalized, kNow + 2);
  std::ostringstream saved;
  ASSERT_TRUE(predictor->SaveHistory(saved, kNow + 2));
  EXPECT_TRUE(saved.str().starts_with("KOH3"));

  predictor->ClearHistory();
  EXPECT_EQ(predictor->BoundaryPreference(key, kPersonalized, kNow + 2),
            std::nullopt);
  EXPECT_EQ(predictor->Complete("먹", kPersonalized, kNow + 2).front(),
            "먹었다");
  std::istringstream reload(saved.str());
  ASSERT_TRUE(predictor->LoadHistory(reload, kNow + 2));
  EXPECT_EQ(predictor->BoundaryPreference(key, kPersonalized, kNow + 2), true);
  EXPECT_EQ(predictor->Complete("먹", kPersonalized, kNow + 2).front(),
            "먹고");
}

TEST_F(PredictorTest, ClearingHistoryClearsPersistedPreferencesAndEndings) {
  constexpr uint64_t key = 0x123456789abcdef0ULL;
  predictor->LearnBoundary(key, true, kPersonalized, kNow);
  predictor->LearnBoundary(key, true, kPersonalized, kNow);
  predictor->LearnCompletion("보고", kPersonalized, kNow);
  predictor->ClearHistory();
  std::ostringstream saved;
  ASSERT_TRUE(predictor->SaveHistory(saved, kNow));
  EXPECT_EQ(saved.str(), kEmptyHistory);
}

TEST_F(PredictorTest, BoundaryPreferenceNeedsTwoMatchingCorrections) {
  constexpr uint64_t key = 0x123456789abcdef0ULL;
  predictor->LearnBoundary(key, true, kPersonalized, kNow);
  EXPECT_EQ(predictor->BoundaryPreference(key, kPersonalized, kNow),
            std::nullopt);
  predictor->LearnBoundary(key, true, kPersonalized, kNow + 1);
  EXPECT_EQ(predictor->BoundaryPreference(key, kPersonalized, kNow + 1), true);

  predictor->LearnBoundary(key, false, kPersonalized, kNow + 2);
  EXPECT_EQ(predictor->BoundaryPreference(key, kPersonalized, kNow + 2),
            std::nullopt);
  predictor->LearnBoundary(key, false, kPersonalized, kNow + 3);
  EXPECT_EQ(predictor->BoundaryPreference(key, kPersonalized, kNow + 3), false);
}

TEST_F(PredictorTest, BoundaryPreferenceDecaysAndClearsWithHistory) {
  constexpr uint64_t key = 42;
  constexpr int64_t half_life = 7 * 24 * 60 * 60;
  predictor->LearnBoundary(key, true, kPersonalized, kNow);
  predictor->LearnBoundary(key, true, kPersonalized, kNow);
  EXPECT_EQ(predictor->BoundaryPreference(key, kPersonalized, kNow), true);
  EXPECT_EQ(
      predictor->BoundaryPreference(key, kPersonalized, kNow + half_life + 1),
      std::nullopt);

  predictor->LearnBoundary(key, true, kPersonalized, kNow);
  predictor->LearnBoundary(key, true, kPersonalized, kNow);
  predictor->ClearHistory();
  EXPECT_EQ(predictor->BoundaryPreference(key, kPersonalized, kNow),
            std::nullopt);
}

TEST_F(PredictorTest, BoundaryPreferenceStaysLocalToPersonalizedMode) {
  constexpr uint64_t key = 7;
  predictor->LearnBoundary(key, true, kStandard, kNow);
  predictor->LearnBoundary(key, true, kSensitive, kNow);
  EXPECT_EQ(predictor->BoundaryPreference(key, kStandard, kNow), std::nullopt);
  predictor->LearnBoundary(key, true, kPersonalized, kNow);
  predictor->LearnBoundary(key, true, kPersonalized, kNow);
  EXPECT_EQ(predictor->BoundaryPreference(key, kStandard, kNow), std::nullopt);
  EXPECT_EQ(predictor->BoundaryPreference(key, kSensitive, kNow), std::nullopt);
  EXPECT_EQ(predictor->BoundaryPreference(key, kPersonalized, kNow), true);
}

TEST(PredictorModelTest, RejectsMalformedModels) {
  auto bad = fixture;
  // First child edge offset of the root must be zero.
  bad[20] = 1;
  const std::string_view malformed[] = {
      "KOP1", std::string_view(fixture).substr(0, fixture.size() - 1),
      std::string_view(bundled).substr(0, bundled.size() - 1), bad};
  for (const std::string_view bytes : malformed) {
    EXPECT_EQ(Predictor::FromModel(std::string(bytes)), nullptr) << bytes.size();
    EXPECT_EQ(Predictor::FromModelView(bytes), nullptr) << bytes.size();
  }
}

TEST(PredictorModelTest, BundledModelProducesCandidates) {
  const auto predictor = Predictor::FromModel(bundled);
  const auto view = Predictor::FromModelView(bundled);
  ASSERT_NE(predictor, nullptr);
  ASSERT_NE(view, nullptr);
  EXPECT_EQ(view->Complete("확인", kStandard, kNow, 3),
            predictor->Complete("확인", kStandard, kNow, 3));
  EXPECT_EQ(view->NextAfterSpace("다음", kStandard, kNow, 1),
            predictor->NextAfterSpace("다음", kStandard, kNow, 1));
  EXPECT_EQ(predictor->Complete("확인", kStandard, kNow, 3),
            (std::vector<std::string>{"확인해", "확인하겠습니다", "확인할"}));
  EXPECT_EQ(predictor->NextAfterSpace("다음", kStandard, kNow, 1),
            (std::vector<std::string>{"주에"}));
}

TEST(PredictorModelTest, DistributionOutputContainsTheCompleteNotice) {
  ASSERT_TRUE(bundled.starts_with("KPB1"));
  ASSERT_FALSE(expected_notice.empty());
  ASSERT_GE(bundled.size(), 8 + expected_notice.size());
  EXPECT_EQ(bundled.substr(8, expected_notice.size()), expected_notice);
  ASSERT_NE(Predictor::FromModel(bundled), nullptr);
  const auto model = bundled.substr(8 + expected_notice.size());
  EXPECT_EQ(Predictor::FromModel(std::string("KPB1\0\0\0\0", 8) + model),
            nullptr);
  EXPECT_EQ(Predictor::FromModel(bundled.substr(0, 8 + expected_notice.size())),
            nullptr);
}

}  // namespace

int RunTests(int argc, char** argv) {
  testing::InitGoogleTest(&argc, argv);
  using rules_cc::cc::runfiles::Runfiles;
  const std::unique_ptr<Runfiles> runfiles(Runfiles::CreateForTest());
  if (!runfiles || argc != 4) {
    std::cerr << "Expected fixture, bundled model and notice runfile paths\n";
    return 1;
  }
  fixture = ReadModel(*runfiles, argv[1]);
  bundled = ReadModel(*runfiles, argv[2]);
  expected_notice = ReadModel(*runfiles, argv[3]);
  return RUN_ALL_TESTS();
}

}  // namespace mozc::ko_predict

int main(int argc, char** argv) {
  return mozc::ko_predict::RunTests(argc, argv);
}
