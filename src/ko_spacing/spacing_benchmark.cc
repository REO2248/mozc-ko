#include <algorithm>
#include <array>
#include <chrono>
#include <cstddef>
#include <iomanip>
#include <iostream>
#include <string>
#include <string_view>
#include <vector>

#include "ko_spacing/spacing.h"

namespace mozc::ko_spacing {
namespace {

// Used by evaluate.py to measure the C++ implementation on the pinned corpus.
int Batch() {
  std::string line;
  while (std::getline(std::cin, line)) {
    const auto boundaries = SuggestBoundaries(line);
    if (!boundaries) {
      std::cerr << "Invalid spacing input\n";
      return 1;
    }
    for (const auto& boundary : *boundaries) {
      std::cout << boundary.byte_offset << ' ';
    }
    std::cout << '\n';
  }
  return 0;
}


// Used by evaluate.py to inspect every preview decision without applying the
// calibrated hold-back policy in Python. Fields are
// byte_offset:space:decided:absolute_margin:calibrated_error.
int AnalyzeBatch() {
  std::string line;
  while (std::getline(std::cin, line)) {
    const auto decisions = AnalyzePreview(
        line, {.max_syllables = kMaxCompositionSyllables});
    if (!decisions) {
      std::cerr << "Invalid spacing analysis input\n";
      return 1;
    }
    for (const auto& decision : *decisions) {
      std::cout << decision.byte_offset << ':' << decision.space << ':'
                << decision.decided << ':' << decision.confidence << ':'
                << decision.calibrated_error << ' ';
    }
    std::cout << '\n';
  }
  return 0;
}

int Benchmark(SpacingMode mode) {
  constexpr std::array phrases{
      "문을닫기전에고양이가방안으로들어왔는지확인했어요",
      "회의자료에지난주에받은의견을덧붙이고표의숫자를다시맞춰봤다",
      "내일아침일찍일어나서도서관에갈때빌렸던책도함께가져갈게",
      "비가그치면정류장옆에있는빵집에서간식을사려고기다렸어",
  };
  std::array<std::string, phrases.size()> sentences;
  for (size_t i = 0; i < phrases.size(); ++i) {
    // Each precomposed Hangul syllable takes exactly three UTF-8 bytes.
    while (sentences[i].size() < 3 * kMaxSyllables) {
      sentences[i] += phrases[i];
    }
    sentences[i].resize(3 * kMaxSyllables);
  }

  using Clock = std::chrono::steady_clock;
  constexpr size_t kWarmup = 1000;
  constexpr size_t kSamples = 20000;
  const SpacingOptions options{.mode = mode};
  for (size_t i = 0; i < kWarmup; ++i) {
    if (!SuggestBoundaries(sentences[i % sentences.size()], options)) {
      return 1;
    }
  }
  size_t insertions = 0;
  std::vector<double> micros;
  micros.reserve(kSamples);
  for (size_t i = 0; i < kSamples; ++i) {
    const auto start = Clock::now();
    const auto boundaries =
        SuggestBoundaries(sentences[i % sentences.size()], options);
    const auto elapsed = Clock::now() - start;
    if (!boundaries) {
      return 1;
    }
    insertions += boundaries->size();
    micros.push_back(
        std::chrono::duration<double, std::micro>(elapsed).count());
  }
  std::sort(micros.begin(), micros.end());
  std::cout << std::fixed << std::setprecision(2) << kMaxSyllables
            << " syllables, " << kSamples << " samples: "
            << "p50=" << micros[kSamples * 50 / 100 - 1] << " us, "
            << "p95=" << micros[kSamples * 95 / 100 - 1] << " us, "
            << "p99=" << micros[kSamples * 99 / 100 - 1] << " us, "
            << insertions << " insertions\n";
  return 0;
}

}  // namespace
}  // namespace mozc::ko_spacing

int main(int argc, char** argv) {
  if (argc == 2 && std::string_view(argv[1]) == "--batch") {
    return mozc::ko_spacing::Batch();
  }
  if (argc == 2 && std::string_view(argv[1]) == "--analyze-batch") {
    return mozc::ko_spacing::AnalyzeBatch();
  }
  if (argc == 2 && std::string_view(argv[1]) == "--preview") {
    return mozc::ko_spacing::Benchmark(mozc::ko_spacing::SpacingMode::kPreview);
  }
  if (argc == 1) {
    return mozc::ko_spacing::Benchmark(
        mozc::ko_spacing::SpacingMode::kComplete);
  }
  return 1;
}
