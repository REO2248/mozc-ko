#ifndef MOZC_HANJA_DATA_FILE_H_
#define MOZC_HANJA_DATA_FILE_H_

#include <fstream>
#include <iterator>
#include <string>

#include "rules_cc/cc/runfiles/runfiles.h"

namespace mozc::hanja {

// Reads a generated table from the test or benchmark runfiles.
inline std::string ReadDataFile(
    const rules_cc::cc::runfiles::Runfiles& runfiles, const char* path) {
  std::ifstream file(runfiles.Rlocation(path), std::ios::binary);
  return std::string(std::istreambuf_iterator<char>(file),
                     std::istreambuf_iterator<char>());
}

}  // namespace mozc::hanja

#endif  // MOZC_HANJA_DATA_FILE_H_
