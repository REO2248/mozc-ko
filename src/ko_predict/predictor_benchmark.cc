#include <algorithm>
#include <array>
#include <chrono>
#include <cstddef>
#include <iomanip>
#include <iostream>
#include <memory>
#include <sstream>
#include <string>
#include <utility>
#include <vector>

#include "ko_predict/benchmark_support.h"
#include "ko_predict/predictor.h"
#include "rules_cc/cc/runfiles/runfiles.h"

namespace mozc::ko_predict {
namespace {

constexpr int64_t kNow = 1'700'000'000;
constexpr size_t kWarmup = 1000;
constexpr size_t kSamples = 20000;
using Clock = std::chrono::steady_clock;

template <typename Query>
void Measure(const char* label, Query query) {
  for (size_t i = 0; i < kWarmup; ++i) {
    query(i);
  }
  size_t candidates = 0;
  std::vector<double> times;
  times.reserve(kSamples);
  for (size_t i = 0; i < kSamples; ++i) {
    const auto start = Clock::now();
    candidates += query(i);
    times.push_back(
        std::chrono::duration<double, std::micro>(Clock::now() - start)
            .count());
  }
  std::sort(times.begin(), times.end());
  std::cout << std::fixed << std::setprecision(2) << label
            << " p50=" << times[kSamples * 50 / 100 - 1]
            << " p95=" << times[kSamples * 95 / 100 - 1]
            << " p99=" << times[kSamples * 99 / 100 - 1]
            << " us, candidates=" << candidates << '\n';
}

int RunBenchmark(int argc, char** argv) {
  using rules_cc::cc::runfiles::Runfiles;
  const std::unique_ptr<Runfiles> runfiles(Runfiles::Create(argv[0]));
  if (!runfiles || argc != 2) {
    std::cerr << "Expected bundled model runfile path\n";
    return 1;
  }
  auto model = ReadModel(*runfiles, argv[1]);
  const size_t model_bytes = model.size();
  const auto predictor = Predictor::FromModel(std::move(model));
  if (!predictor) {
    std::cerr << "Could not open the bundled model\n";
    return 1;
  }
  constexpr std::array prefixes{"ㅎ", "하ㄱ", "학",    "대한",
                                "경", "오늘", "먹", "있", "없는말"};
  constexpr std::array contexts{"한국",     "우리",   "오늘",
                                "대한민국", "그리고", "없는말"};
  auto complete = [&](size_t i) {
    return predictor
        ->Complete(prefixes[i % prefixes.size()], FieldMode::kStandard, kNow)
        .size();
  };
  auto next = [&](size_t i) {
    return predictor
        ->NextAfterSpace(contexts[i % contexts.size()], FieldMode::kStandard,
                         kNow)
        .size();
  };
  std::cout << "Bundled model: " << model_bytes << " bytes\n";
  Measure("Model completion", complete);
  Measure("Model next word", next);
  Measure("Model completion + next word",
          [&](size_t i) { return complete(i) + next(i); });
  Measure("Model composition-state completion", [&](size_t) {
    return predictor
        ->CompleteComposition("바", 0x1107, 0x1173, 0, FieldMode::kStandard,
                              kNow)
        .size();
  });

  for (size_t i = 0; i < Predictor::kMaxHistoryEntries; ++i) {
    if (i % 2 == 0) {
      predictor->LearnCompletion(HistoryWord(i), FieldMode::kPersonalized,
                                 kNow);
    } else {
      predictor->LearnPair("우리", HistoryWord(i), FieldMode::kPersonalized,
                           kNow);
    }
  }
  std::ostringstream history;
  if (!predictor->SaveHistory(history, kNow)) {
    return 1;
  }
  std::cout << "Full synthetic history: " << history.str().size() << " bytes\n";
  auto complete_with_history = [&](size_t) {
    return predictor->Complete("ㅎ", FieldMode::kPersonalized, kNow).size();
  };
  auto next_with_history = [&](size_t) {
    return predictor->NextAfterSpace("우리", FieldMode::kPersonalized, kNow)
        .size();
  };
  Measure("Full history completion (2048 matches)", complete_with_history);
  Measure("Full history next word (2048 matches)", next_with_history);
  Measure("Full history completion + next word", [&](size_t i) {
    return complete_with_history(i) + next_with_history(i);
  });
  Measure("Full history pair update + next word", [&](size_t i) {
    predictor->LearnPair("우리", HistoryWord(2 * (i % 2048) + 1),
                         FieldMode::kPersonalized, kNow);
    return next_with_history(i);
  });
  return 0;
}

}  // namespace
}  // namespace mozc::ko_predict

int main(int argc, char** argv) {
  return mozc::ko_predict::RunBenchmark(argc, argv);
}
