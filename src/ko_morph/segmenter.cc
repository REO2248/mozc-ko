// Copyright 2026, the mozc-ko Authors.
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#include "ko_morph/segmenter.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <iterator>
#include <limits>
#include <optional>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>
#include <vector>

#include "base/strings/unicode.h"

namespace mozc::ko_morph {
namespace {

constexpr uint16_t kInvalidCost = 30000;
constexpr int kUnknownCost = 1150;
// An unknown prefix can still take a known suffix. Penalize only the path
// that consumes the entire word as unknown, including any recognizable tail.
constexpr int kWholeUnknownPenalty = 600;
constexpr int kUnreachable = std::numeric_limits<int>::max();

size_t Index(Pos pos) { return static_cast<size_t>(pos); }

bool IsSpaceOrControl(char32_t c) {
  return c <= 0x20 || (0x7f <= c && c <= 0x9f) || c == 0xa0 || c == 0x1680 ||
         (0x2000 <= c && c <= 0x200a) || c == 0x2028 || c == 0x2029 ||
         c == 0x202f || c == 0x205f || c == 0x3000;
}

bool IsWord(std::string_view text) {
  const Utf8AsChars32 chars(text);
  return !text.empty() && strings::IsValidUtf8(text) &&
         std::none_of(chars.begin(), chars.end(), IsSpaceOrControl);
}

class Reader {
 public:
  explicit Reader(std::string_view data) : data_(data) {}

  bool Read(size_t size, std::string_view& result) {
    if (size > data_.size()) {
      return false;
    }
    result = data_.substr(0, size);
    data_.remove_prefix(size);
    return true;
  }
  bool ReadInt(size_t size, uint32_t& value) {
    std::string_view bytes;
    if (!Read(size, bytes)) {
      return false;
    }
    value = 0;
    for (size_t i = 0; i < size; ++i) {
      value |= static_cast<uint32_t>(static_cast<uint8_t>(bytes[i])) << (8 * i);
    }
    return true;
  }
  size_t remaining() const { return data_.size(); }

 private:
  std::string_view data_;
};

bool IsHangulSyllable(char32_t c) { return 0xac00 <= c && c <= 0xd7a3; }

// Only check the unambiguous allomorph pairs. For non-Hangul keys the final
// sound cannot be inferred from the last codepoint.
bool AllowsParticle(Pos pos, std::string_view key, char32_t previous) {
  constexpr char32_t kFirstSyllable = 0xac00;
  if (!IsHangulSyllable(previous)) {
    return true;
  }
  const int coda = (previous - kFirstSyllable) % 28;
  if ((pos == Pos::JKS && key == "이") || (pos == Pos::JKO && key == "을") ||
      (pos == Pos::JX && key == "은")) {
    return coda != 0;
  }
  if ((pos == Pos::JKS && key == "가") || (pos == Pos::JKO && key == "를") ||
      (pos == Pos::JX && key == "는")) {
    return coda == 0;
  }
  if (pos == Pos::JKB && (key == "으로" || key == "로")) {
    constexpr int kRieul = 8;
    return (key == "로") == (coda == 0 || coda == kRieul);
  }
  return true;
}

bool IsParticle(Pos pos) { return Pos::JKS <= pos && pos <= Pos::JC; }
bool IsEnding(Pos pos) { return Pos::EP <= pos && pos <= Pos::ETM; }

bool AllowsNominalSuffix(Pos previous, Pos pos, std::string_view lemma) {
  if (previous == Pos::VCP || IsEnding(previous)) return IsEnding(pos);
  if (IsParticle(previous)) return IsParticle(pos);
  return IsParticle(pos) || pos == Pos::VCP ||
         (previous != Pos::XSN && pos == Pos::XSN && lemma == "들");
}

}  // namespace

std::string_view PosName(Pos pos) {
  constexpr std::string_view kNames[] = {
#define KO_POS(tag, coarse) #tag,
#include "ko_morph/pos.def"
#undef KO_POS
  };
  return Index(pos) < std::size(kNames) ? kNames[Index(pos)] : "";
}

std::optional<Segmenter> Segmenter::Load(std::string_view model) {
  Reader reader(model);
  std::string_view magic;
  uint32_t pos_count, count;
  if (!reader.Read(4, magic) || magic != "KMO1" ||
      !reader.ReadInt(2, pos_count) || pos_count != kPosCount ||
      !reader.ReadInt(4, count) || count == 0) {
    return std::nullopt;
  }
  Segmenter result;
  for (uint16_t& cost : result.connections_) {
    uint32_t value;
    if (!reader.ReadInt(2, value) || value >= kInvalidCost) {
      return std::nullopt;
    }
    cost = value;
  }
  // Five bytes of entry header plus at least six bytes of payload per entry.
  if (count > reader.remaining() / 11) {
    return std::nullopt;
  }
  result.entries_.reserve(count);
  for (uint32_t i = 0; i < count; ++i) {
    uint32_t key_size, lid, rid, word_cost, part_count;
    std::string_view key;
    if (!reader.ReadInt(1, key_size) || !reader.ReadInt(1, lid) ||
        !reader.ReadInt(1, rid) || !reader.ReadInt(2, word_cost) ||
        word_cost >= kInvalidCost || !reader.Read(key_size, key) ||
        !IsWord(key) || !reader.ReadInt(1, part_count) || part_count == 0) {
      return std::nullopt;
    }
    Entry entry{std::string(key), static_cast<uint16_t>(word_cost), {}};
    entry.parts.reserve(part_count);
    for (uint32_t part = 0; part < part_count; ++part) {
      uint32_t lemma_size, pos_id, flags;
      std::string_view lemma;
      if (!reader.ReadInt(1, lemma_size) || !reader.ReadInt(1, pos_id) ||
          pos_id == 0 || pos_id >= Index(Pos::UNK) ||
          !reader.ReadInt(1, flags) || flags > 1 ||
          !reader.Read(lemma_size, lemma) || !IsWord(lemma)) {
        return std::nullopt;
      }
      const Pos pos = static_cast<Pos>(pos_id);
      if (flags != 0 &&
          (part_count != 1 || lemma != key ||
           (pos != Pos::NNG && pos != Pos::NNP && pos != Pos::NNB))) {
        return std::nullopt;
      }
      entry.parts.push_back({std::string(lemma), pos, flags != 0});
    }
    if (lid != Index(entry.lid()) || rid != Index(entry.rid())) {
      return std::nullopt;
    }
    result.entries_.push_back(std::move(entry));
  }
  if (reader.remaining() != 0) {
    return std::nullopt;
  }

  std::stable_sort(result.entries_.begin(), result.entries_.end(),
                   [](const Entry& a, const Entry& b) {
                     return std::tuple(a.key.size(), std::string_view(a.key)) <
                            std::tuple(b.key.size(), std::string_view(b.key));
                   });
  size_t index = 0;
  for (size_t length = 0; length < result.length_index_.size(); ++length) {
    while (index < result.entries_.size() &&
           result.entries_[index].key.size() < length) {
      ++index;
    }
    result.length_index_[length] = index;
  }
  return result;
}

uint16_t Segmenter::Connection(Pos rid, Pos lid) const {
  return connections_[Index(rid) * kPosCount + Index(lid)];
}

Analysis Segmenter::Analyze(std::string_view word) const {
  if (word.size() > 255 || !IsWord(word)) {
    return {};
  }
  Analysis result = AnalyzeWord(word, 0);
  if (result.morphemes.front().pos != Pos::UNK) {
    return result;
  }
  const auto unknown = word.substr(0, result.morphemes.front().end);
  std::vector<size_t> starts{0};
  const bool first_is_hangul = IsHangulSyllable(Utf8AsChars32(unknown).front());
  bool in_hangul = first_is_hangul;
  size_t offset = 0;
  for (std::string_view character : Utf8AsChars(unknown)) {
    const bool hangul = IsHangulSyllable(Utf8AsChars32(character).front());
    if (hangul != in_hangul) {
      starts.push_back(offset);
      in_hangul = hangul;
    }
    offset += character.size();
  }
  if (starts.size() == 1) {
    return result;
  }
  starts.push_back(unknown.size());
  Analysis split;
  in_hangul = first_is_hangul;
  for (size_t i = 1; i < starts.size(); ++i, in_hangul = !in_hangul) {
    const size_t begin = starts[i - 1];
    const size_t end = starts[i];
    const auto run = word.substr(begin, end - begin);
    if (in_hangul) {
      Analysis part = AnalyzeWord(run, begin);
      std::move(part.morphemes.begin(), part.morphemes.end(),
                std::back_inserter(split.morphemes));
      std::move(part.ambiguous_hanja.begin(), part.ambiguous_hanja.end(),
                std::back_inserter(split.ambiguous_hanja));
    } else {
      split.morphemes.push_back({std::string(run), Pos::UNK, begin, end, false});
    }
  }
  std::move(result.morphemes.begin() + 1, result.morphemes.end(),
            std::back_inserter(split.morphemes));
  std::move(result.ambiguous_hanja.begin(), result.ambiguous_hanja.end(),
            std::back_inserter(split.ambiguous_hanja));
  return split;
}

Analysis Segmenter::AnalyzeKnownWord(std::string_view word) const {
  if (word.size() > 255 || !IsWord(word)) return {};
  return AnalyzeWord(word, 0, WordMode::kKnownWord);
}

std::vector<Morpheme> Segmenter::AnalyzeHanjaCompound(
    std::string_view unknown) const {
  constexpr size_t kSyllableBytes = 3;
  const Utf8AsChars32 characters(unknown);
  if (unknown.size() > 255 || unknown.size() < 4 * kSyllableBytes ||
      !IsWord(unknown) ||
      !std::all_of(characters.begin(), characters.end(), IsHangulSyllable)) {
    return {};
  }
  struct Split {
    size_t count = 0;
    size_t next = 0;
    Pos pos = Pos::UNK;
  };
  std::vector<Split> splits(unknown.size() + 1);
  splits.back().count = 1;
  for (size_t begin = unknown.size(); begin != 0;) {
    begin -= kSyllableBytes;
    for (size_t end = begin + 2 * kSyllableBytes; end <= unknown.size();
         end += kSyllableBytes) {
      if (splits[end].count == 0 || end - begin == unknown.size()) continue;
      const auto key = unknown.substr(begin, end - begin);
      const auto first = entries_.begin() + length_index_[key.size()];
      const auto last = entries_.begin() + length_index_[key.size() + 1];
      auto entry = std::lower_bound(
          first, last, key, [](const Entry& entry, std::string_view key) {
            return entry.key < key;
          });
      if (entry == last || entry->key != key) continue;
      const Pos pos = entry->lid();
      bool all_hanja = true;
      for (; entry != last && entry->key == key; ++entry) {
        all_hanja &= entry->parts.front().hanja_noun && entry->lid() == pos;
      }
      if (!all_hanja) continue;
      splits[begin].count += splits[end].count;
      splits[begin].next = end;
      splits[begin].pos = pos;
      if (splits[begin].count > 1) break;
    }
  }
  if (splits.front().count != 1) return {};
  std::vector<Morpheme> parts;
  for (size_t begin = 0; begin < unknown.size();) {
    const size_t end = splits[begin].next;
    parts.push_back({std::string(unknown.substr(begin, end - begin)),
                     splits[begin].pos, begin, end, true});
    begin = end;
  }
  return parts;
}

std::optional<Morpheme> Segmenter::AnalyzeHanjaNounPrefix(
    std::string_view eojeol) const {
  if (eojeol.size() > 255 || !IsWord(eojeol)) return std::nullopt;
  Analysis analysis = AnalyzeWord(eojeol, 0, WordMode::kHanjaNounPrefix);
  if (analysis.morphemes.empty() || !analysis.morphemes.front().hanja_noun) {
    return std::nullopt;
  }
  return std::move(analysis.morphemes.front());
}

Analysis Segmenter::AnalyzeWord(std::string_view word, size_t byte_offset,
                                WordMode mode) const {
  const bool allow_unknown = mode == WordMode::kOpenVocabulary;
  const bool require_hanja_noun = mode == WordMode::kHanjaNounPrefix;
  // Each position in the lattice is a UTF-8 codepoint boundary.
  std::vector<size_t> offsets{0};
  std::vector<char32_t> preceding{0};
  for (std::string_view character : Utf8AsChars(word)) {
    offsets.push_back(offsets.back() + character.size());
    preceding.push_back(Utf8AsChars32(character).front());
  }
  const size_t last = offsets.size() - 1;
  struct State {
    int cost = kUnreachable;
    size_t previous = 0;
    Pos previous_pos = Pos::Boundary;
    const Entry* entry = nullptr;
  };
  std::vector<std::array<State, kPosCount>> lattice(offsets.size());
  lattice[0][Index(Pos::Boundary)].cost = 0;

  if (allow_unknown) {
    // One unknown prefix keeps the word reachable and lets a known suffix
    // attach. It can't introduce a guessed Hanja range.
    for (size_t end = 1; end <= last; ++end) {
      lattice[end][Index(Pos::UNK)].cost = kUnknownCost;
    }
  }
  for (size_t begin = 0; begin < last; ++begin) {
    if (!allow_unknown &&
        std::ranges::all_of(lattice[begin], [](const State& state) {
          return state.cost == kUnreachable;
        })) {
      continue;
    }
    for (size_t end = begin + 1; end <= last; ++end) {
      const auto key =
          word.substr(offsets[begin], offsets[end] - offsets[begin]);
      const auto first = entries_.begin() + length_index_[key.size()];
      const auto limit = entries_.begin() + length_index_[key.size() + 1];
      auto match = std::lower_bound(
          first, limit, key, [](const Entry& entry, std::string_view key) {
            return entry.key < key;
          });
      for (; match != limit && match->key == key; ++match) {
        if (require_hanja_noun && begin == 0 &&
            (end < 2 || end == last || !match->parts.front().hanja_noun)) {
          continue;
        }
        if (!AllowsParticle(match->lid(), key, preceding[begin])) {
          continue;
        }
        State& next = lattice[end][Index(match->rid())];
        for (size_t i = 0; i < kPosCount; ++i) {
          const State& state = lattice[begin][i];
          if (state.cost == kUnreachable) {
            continue;
          }
          const Pos rid = static_cast<Pos>(i);
          if (require_hanja_noun && begin != 0) {
            Pos previous = rid;
            if (!std::ranges::all_of(match->parts, [&](const Part& part) {
                  const bool allowed =
                      AllowsNominalSuffix(previous, part.pos, part.lemma);
                  previous = part.pos;
                  return allowed;
                })) {
              continue;
            }
          }
          const int cost =
              state.cost + Connection(rid, match->lid()) + match->cost;
          if (cost < next.cost) {
            next = {cost, begin, rid, &*match};
          }
        }
      }
    }
  }

  Pos pos = Pos::UNK;
  int best = allow_unknown ? lattice[last][Index(pos)].cost +
                                 Connection(pos, Pos::Boundary) +
                                 kWholeUnknownPenalty
                           : kUnreachable;
  for (size_t i = 1; i < kPosCount; ++i) {
    if (i == Index(Pos::UNK) || lattice[last][i].cost == kUnreachable ||
        (require_hanja_noun && (i == Index(Pos::VCP) || i == Index(Pos::EP)))) {
      continue;
    }
    const Pos rid = static_cast<Pos>(i);
    const int cost = lattice[last][i].cost + Connection(rid, Pos::Boundary);
    if (cost < best) {
      pos = rid;
      best = cost;
    }
  }
  if (best == kUnreachable) return {};
  Analysis result;
  const auto* dictionary_begin = entries_.data();
  const auto* dictionary_end = dictionary_begin + entries_.size();
  for (size_t end = last; end > 0;) {
    const State& state = lattice[end][Index(pos)];
    const size_t begin = byte_offset + offsets[state.previous];
    const size_t limit = byte_offset + offsets[end];
    if (state.entry != nullptr) {
      const Entry& entry = *state.entry;
      const Entry* first = &entry;
      while (first != dictionary_begin && (first - 1)->key == entry.key) {
        --first;
      }
      const Entry* next = first;
      bool has_hanja = false;
      bool has_other = false;
      for (; next != dictionary_end && next->key == entry.key; ++next) {
        const bool hanja = next->parts.front().hanja_noun;
        has_hanja |= hanja;
        has_other |= !hanja;
      }
      const bool ambiguous = has_hanja && has_other;
      if (ambiguous) {
        AmbiguousHanjaSpan alternatives;
        for (; first != next; ++first) {
          auto& reading = alternatives.readings.emplace_back();
          for (const Part& part : first->parts) {
            reading.push_back({part.lemma, part.pos, begin, limit, part.hanja_noun});
          }
        }
        result.ambiguous_hanja.push_back(std::move(alternatives));
      }
      for (auto part = entry.parts.rbegin(); part != entry.parts.rend();
           ++part) {
        result.morphemes.push_back(
            {part->lemma, part->pos, begin, limit, part->hanja_noun && !ambiguous});
      }
    } else {
      result.morphemes.push_back(
          {std::string(word.substr(begin - byte_offset, limit - begin)), Pos::UNK,
           begin, limit, false});
    }
    end = state.previous;
    pos = state.previous_pos;
  }
  std::reverse(result.morphemes.begin(), result.morphemes.end());
  std::reverse(result.ambiguous_hanja.begin(), result.ambiguous_hanja.end());
  return result;
}

}  // namespace mozc::ko_morph
