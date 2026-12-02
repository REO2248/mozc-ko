// Copyright 2026, the mozc-ko Authors.
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#ifndef MOZC_KO_MORPH_SEGMENTER_H_
#define MOZC_KO_MORPH_SEGMENTER_H_

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace mozc::ko_morph {

enum class Pos : uint8_t {
#define KO_POS(tag, coarse) tag,
#include "ko_morph/pos.def"
#undef KO_POS
  kCount,
};

std::string_view PosName(Pos pos);

struct Morpheme {
  std::string lemma;
  Pos pos;
  // Half-open UTF-8 byte range in the original eojeol. Morphemes expanded
  // from one fused group share a range. Hanja nouns always own their range.
  size_t begin;
  size_t end;
  bool hanja_noun;
};

class Segmenter {
 public:
  // Loads KMO1 and owns all data. Returns no model for malformed data.
  static std::optional<Segmenter> Load(std::string_view model);

  // The caller supplies one NFC eojeol, up to 255 bytes. Invalid UTF-8,
  // whitespace, controls and empty input produce no analysis. Unrecognized
  // prefixes or whole words retain their original bytes as UNK.
  std::vector<Morpheme> Analyze(std::string_view eojeol) const;

 private:
  static constexpr size_t kPosCount = static_cast<size_t>(Pos::kCount);

  struct Part {
    std::string lemma;
    Pos pos;
    bool hanja_noun;
  };

  struct Entry {
    std::string key;
    uint16_t cost;
    std::vector<Part> parts;

    Pos lid() const { return parts.front().pos; }
    Pos rid() const { return parts.back().pos; }
  };

  Segmenter() = default;

  uint16_t Connection(Pos rid, Pos lid) const;

  std::array<uint16_t, kPosCount * kPosCount> connections_;
  // Sorted by byte length, then key. An index avoids probing the dictionary
  // for lengths the model does not contain.
  std::vector<Entry> entries_;
  std::array<size_t, 257> length_index_{};
};

}  // namespace mozc::ko_morph

#endif  // MOZC_KO_MORPH_SEGMENTER_H_
