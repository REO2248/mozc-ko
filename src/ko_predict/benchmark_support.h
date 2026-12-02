#ifndef MOZC_KO_PREDICT_BENCHMARK_SUPPORT_H_
#define MOZC_KO_PREDICT_BENCHMARK_SUPPORT_H_

#include <cstddef>
#include <fstream>
#include <iterator>
#include <string>
#include <string_view>

#include "hangul/jamo.h"
#include "rules_cc/cc/runfiles/runfiles.h"

namespace mozc::ko_predict {

inline std::string ReadModel(const rules_cc::cc::runfiles::Runfiles& runfiles,
                             const char* path) {
  std::ifstream file(runfiles.Rlocation(path), std::ios::binary);
  return std::string(std::istreambuf_iterator<char>(file), {});
}

// Creates distinct modern Hangul words with the same initial syllable.
inline std::string HistoryWord(size_t index, std::string_view stem = "하") {
  std::string word(stem);
  hangul::AppendUtf8(hangul::kSBase + index / hangul::kSCount, &word);
  hangul::AppendUtf8(hangul::kSBase + index % hangul::kSCount, &word);
  return word;
}

}  // namespace mozc::ko_predict

#endif  // MOZC_KO_PREDICT_BENCHMARK_SUPPORT_H_
