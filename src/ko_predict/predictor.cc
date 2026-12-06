#include "ko_predict/predictor.h"

#include <algorithm>
#include <array>
#include <functional>
#include <istream>
#include <limits>
#include <list>
#include <map>
#include <optional>
#include <ostream>
#include <queue>
#include <sstream>
#include <unordered_map>
#include <utility>

#include "hangul/jamo.h"

namespace mozc::ko_predict {
namespace {

constexpr size_t kMaxWordBytes = 32 * 3;
constexpr uint32_t kNoWord = std::numeric_limits<uint32_t>::max();
constexpr int64_t kHalfLife = 7 * 24 * 60 * 60;
constexpr size_t kHistoryHeaderBytes = 8;
constexpr size_t kHistoryRecordBytes = 12;
static_assert(kHistoryHeaderBytes +
                  Predictor::kMaxHistoryEntries *
                      (kHistoryRecordBytes + 2 * kMaxWordBytes) <=
              Predictor::kMaxHistoryBytes);

template <typename UInt>
UInt ReadLittleEndian(std::string_view bytes, size_t offset) {
  UInt value = 0;
  for (size_t i = 0; i < sizeof(UInt); ++i) {
    value |= UInt{static_cast<unsigned char>(bytes[offset + i])} << (8 * i);
  }
  return value;
}

template <typename UInt>
void AppendLittleEndian(UInt value, std::string& bytes) {
  for (size_t i = 0; i < sizeof(UInt); ++i) {
    bytes.push_back(static_cast<char>(value >> (8 * i)));
  }
}

char JamoLabel(char32_t jamo) {
  return static_cast<char>(jamo - hangul::kLBase);
}

void AppendSyllable(hangul::Decomposed syllable, std::string& key) {
  key.push_back(JamoLabel(syllable.l));
  key.push_back(JamoLabel(syllable.v));
  if (syllable.t != 0) {
    key.push_back(JamoLabel(syllable.t));
  }
}

std::optional<std::string> SurfaceKey(std::string_view surface) {
  if (surface.empty() || surface.size() > kMaxWordBytes) {
    return std::nullopt;
  }
  const auto decoded = hangul::DecodeUtf8(surface);
  if (!decoded) {
    return std::nullopt;
  }
  std::string key;
  for (char32_t ch : *decoded) {
    const auto syllable = hangul::DecomposeSyllable(ch);
    if (!syllable) {
      return std::nullopt;
    }
    AppendSyllable(*syllable, key);
  }
  return key;
}

// Keep L/V/T labels distinct in the trie. A final compatibility consonant
// carries no role, so try both roles where modern Hangul permits them.
std::vector<std::string> PrefixKeys(std::string_view prefix) {
  if (prefix.empty() || prefix.size() > 3 * kMaxWordBytes) {
    return {};
  }
  const auto decoded = hangul::DecodeUtf8(prefix);
  if (!decoded) {
    return {};
  }
  std::string key;
  for (size_t i = 0; i < decoded->size(); ++i) {
    const char32_t ch = (*decoded)[i];
    if (const auto syllable = hangul::DecomposeSyllable(ch)) {
      AppendSyllable(*syllable, key);
    } else if (hangul::IsModernL(ch) || hangul::IsModernV(ch) ||
               hangul::IsModernT(ch)) {
      key.push_back(JamoLabel(ch));
    } else if (i + 1 == decoded->size()) {
      std::vector<std::string> alternatives;
      for (const auto role :
           {hangul::Role::kL, hangul::Role::kV, hangul::Role::kT}) {
        const char32_t jamo = hangul::CompatToRole(ch, role);
        if (jamo != 0) {
          alternatives.push_back(key + JamoLabel(jamo));
        }
      }
      return alternatives;
    } else {
      return {};
    }
  }
  return {std::move(key)};
}

char32_t FinalForInitial(char32_t initial) {
  const char32_t compat = hangul::ToCompat(initial);
  return compat == 0 ? 0 : hangul::CompatToRole(compat, hangul::Role::kT);
}

char32_t CombineFinals(char32_t existing, char32_t moved) {
  const char32_t compat = hangul::ToCompat(moved);
  const char32_t existing_compat = hangul::ToCompat(existing);
  if (compat == 0 || existing_compat == 0) return 0;
  struct Rule { char32_t existing; char32_t moved_compat; char32_t result; };
  constexpr Rule kRules[] = {
      {U'ㄹ', U'ㄱ', U'ㄺ'}, {U'ㄹ', U'ㅁ', U'ㄻ'}, {U'ㄹ', U'ㅂ', U'ㄼ'},
      {U'ㄹ', U'ㅅ', U'ㄽ'}, {U'ㄹ', U'ㅌ', U'ㄾ'}, {U'ㄹ', U'ㅍ', U'ㄿ'},
      {U'ㄹ', U'ㅎ', U'ㅀ'}, {U'ㄴ', U'ㅈ', U'ㄵ'}, {U'ㄴ', U'ㅎ', U'ㄶ'},
      {U'ㅂ', U'ㅅ', U'ㅄ'},
  };
  for (const Rule& rule : kRules) {
    if (rule.existing == existing_compat && rule.moved_compat == compat) {
      return hangul::CompatToRole(rule.result, hangul::Role::kT);
    }
  }
  return 0;
}

void AppendCompositionJamo(char32_t initial, char32_t medial, char32_t final,
                           std::string* out) {
  if (initial != 0) hangul::AppendUtf8(initial, out);
  if (medial != 0) hangul::AppendUtf8(medial, out);
  if (final != 0) hangul::AppendUtf8(final, out);
}

std::vector<std::string> CompositionInputs(std::string_view committed,
                                           char32_t initial, char32_t medial,
                                           char32_t final) {
  std::vector<std::string> inputs;
  std::string exact(committed);
  AppendCompositionJamo(initial, medial, final, &exact);
  inputs.push_back(exact);

  const auto decoded = hangul::DecodeUtf8(committed);
  if (medial != 0 && initial == 0 && decoded) {
    std::string implicit(committed);
    hangul::AppendUtf8(0x110b, &implicit);
    hangul::AppendUtf8(medial, &implicit);
    if (final != 0) hangul::AppendUtf8(final, &implicit);
    inputs.push_back(std::move(implicit));
  }
  if (initial != 0 && medial != 0 && decoded && !decoded->empty()) {
    const char32_t moved = FinalForInitial(initial);
    if (moved != 0) {
      const char32_t last = decoded->back();
      if (const auto syllable = hangul::DecomposeSyllable(last)) {
        char32_t replacement = 0;
        if (syllable->t == 0) {
          replacement = moved;
        } else {
          replacement = CombineFinals(syllable->t, moved);
        }
        if (replacement != 0) {
          if (const auto reattached =
                  hangul::ComposeSyllable(syllable->l, syllable->v, replacement)) {
            std::string split;
            for (size_t i = 0; i + 1 < decoded->size(); ++i) {
              hangul::AppendUtf8((*decoded)[i], &split);
            }
            hangul::AppendUtf8(*reattached, &split);
            hangul::AppendUtf8(0x110b, &split);
            hangul::AppendUtf8(medial, &split);
            if (final != 0) hangul::AppendUtf8(final, &split);
            inputs.push_back(std::move(split));
          }
        }
      }
    }
  }
  inputs.erase(std::unique(inputs.begin(), inputs.end()), inputs.end());
  return inputs;
}

class Model {
 public:
  bool Init(std::string_view data) {
    constexpr size_t kBundleHeaderBytes = 8;
    constexpr size_t kHeaderBytes = 20;
    if (data.starts_with("KPB1")) {
      if (data.size() < kBundleHeaderBytes) {
        return false;
      }
      const uint32_t notice_size = ReadLittleEndian<uint32_t>(data, 4);
      data.remove_prefix(kBundleHeaderBytes);
      if (notice_size > data.size() ||
          data.substr(0, notice_size).find_first_not_of(" \t\r\n") ==
              std::string_view::npos) {
        return false;
      }
      data.remove_prefix(notice_size);
    }
    if (data.size() < kHeaderBytes || !data.starts_with("KOP1")) {
      return false;
    }
    node_count_ = ReadLittleEndian<uint32_t>(data, 4);
    word_count_ = ReadLittleEndian<uint32_t>(data, 8);
    const uint32_t successor_count = ReadLittleEndian<uint32_t>(data, 12);
    const uint32_t surface_bytes = ReadLittleEndian<uint32_t>(data, 16);
    const size_t core_size = kHeaderBytes + 13ULL * node_count_ - 1 +
                             12ULL * word_count_ +
                             4ULL * successor_count + surface_bytes;
    if (node_count_ == 0 || word_count_ == 0 || data.size() < core_size) {
      return false;
    }
    nodes_ = data.substr(kHeaderBytes, 12ULL * node_count_);
    edges_ = data.substr(kHeaderBytes + nodes_.size(), node_count_ - 1);
    words_ = data.substr(kHeaderBytes + nodes_.size() + edges_.size(),
                         12ULL * word_count_);
    successors_ = data.substr(
        kHeaderBytes + nodes_.size() + edges_.size() + words_.size(),
        4ULL * successor_count);
    surfaces_ = data.substr(core_size - surface_bytes, surface_bytes);
    if (data.size() != core_size && !InitMorph(data.substr(core_size))) {
      return false;
    }
    return Validate();
  }

  std::string_view Surface(uint32_t id) const {
    const uint32_t begin = WordField(id, 0);
    const size_t end =
        id + 1 == word_count_ ? surfaces_.size() : WordField(id + 1, 0);
    return surfaces_.substr(begin, end - begin);
  }

  std::vector<uint32_t> Complete(const std::vector<std::string>& prefixes,
                                 size_t limit) const {
    // Pop the best-ranked remaining subtree or terminal. The heap merges
    // role alternatives and visits only branches that can supply a result.
    using Work = std::pair<uint32_t, uint32_t>;  // (best ID, node or kNoWord)
    std::priority_queue<Work, std::vector<Work>, std::greater<Work>> queue;
    for (const std::string& key : prefixes) {
      if (const uint32_t node = Find(key); node != kNoWord) {
        for (uint32_t i = EdgeBegin(node); i < EdgeEnd(node); ++i) {
          queue.emplace(NodeField(i + 1, 8), i + 1);
        }
      }
    }

    std::vector<uint32_t> result;
    while (!queue.empty() && result.size() < limit) {
      const auto [best, node] = queue.top();
      queue.pop();
      if (node == kNoWord) {
        result.push_back(best);
        continue;
      }
      if (const uint32_t terminal = NodeField(node, 4); terminal != kNoWord) {
        queue.emplace(terminal, kNoWord);
      }
      for (uint32_t i = EdgeBegin(node); i < EdgeEnd(node); ++i) {
        queue.emplace(NodeField(i + 1, 8), i + 1);
      }
    }
    return result;
  }

  std::vector<uint32_t> Next(std::string_view key) const {
    const uint32_t node = Find(key);
    if (node == kNoWord || NodeField(node, 4) == kNoWord) {
      return {};
    }
    const uint32_t id = NodeField(node, 4);
    std::vector<uint32_t> result;
    for (uint32_t i = WordField(id, 8); i < SuccessorEnd(id); ++i) {
      result.push_back(ReadLittleEndian<uint32_t>(successors_, 4ULL * i));
    }
    return result;
  }

  struct MorphCandidate {
    std::string_view surface;
    uint32_t ending;
    uint32_t frequency;
  };

  template <typename EndingScore>
  std::vector<MorphCandidate> MorphComplete(
      const std::vector<std::string>& prefixes, size_t limit,
      EndingScore ending_score, bool allow_exact = false) const {
    std::vector<MorphCandidate> result;
    std::vector<std::string_view> seen;
    for (const std::string& key : prefixes) {
      const uint32_t stem_index = FindStem(key);
      if (stem_index == kNoWord) continue;
      const MorphStem& stem = morph_stems_[stem_index];
      std::vector<uint32_t> order;
      for (uint32_t i = 0; i < stem.form_count; ++i) {
        order.push_back(stem.forms_begin + i);
      }
      std::stable_sort(order.begin(), order.end(), [&](uint32_t a, uint32_t b) {
        return ending_score(morph_forms_[a].ending) >
               ending_score(morph_forms_[b].ending);
      });
      for (const uint32_t index : order) {
        const MorphForm& form = morph_forms_[index];
        const std::string& form_key = morph_form_keys_[index];
        if (!form_key.starts_with(key) || (!allow_exact && form_key == key) ||
            std::ranges::find(seen, form.surface) != seen.end()) {
          continue;
        }
        seen.push_back(form.surface);
        result.push_back({form.surface, form.ending, form.frequency});
        if (result.size() == limit) return result;
      }
    }
    return result;
  }

  std::optional<uint32_t> MorphEnding(std::string_view key) const {
    const auto it = morph_form_endings_.find(key);
    return it == morph_form_endings_.end() ? std::nullopt
                                           : std::optional<uint32_t>(it->second);
  }

  uint32_t word_count() const { return word_count_; }

 private:
  uint32_t NodeField(uint32_t node, size_t field) const {
    return ReadLittleEndian<uint32_t>(nodes_, 12ULL * node + field);
  }
  uint32_t WordField(uint32_t id, size_t field) const {
    return ReadLittleEndian<uint32_t>(words_, 12ULL * id + field);
  }
  uint32_t EdgeBegin(uint32_t node) const { return NodeField(node, 0); }
  uint32_t EdgeEnd(uint32_t node) const {
    return node + 1 == node_count_ ? edges_.size() : EdgeBegin(node + 1);
  }
  uint32_t SuccessorEnd(uint32_t id) const {
    return id + 1 == word_count_ ? successors_.size() / 4
                                 : WordField(id + 1, 8);
  }
  uint32_t Find(std::string_view key) const {
    uint32_t node = 0;
    for (char label : key) {
      const auto begin = edges_.begin() + EdgeBegin(node);
      const auto end = edges_.begin() + EdgeEnd(node);
      const auto it = std::lower_bound(
          begin, end, label,
          [](unsigned char lhs, unsigned char rhs) { return lhs < rhs; });
      if (it == end || *it != label) {
        return kNoWord;
      }
      node = (it - edges_.begin()) + 1;
    }
    return node;
  }

  struct MorphStem {
    std::string_view surface;
    uint32_t forms_begin;
    uint32_t form_count;
  };
  struct MorphForm {
    std::string_view surface;
    uint32_t ending;
    uint32_t frequency;
  };

  bool InitMorph(std::string_view data) {
    constexpr size_t kHeaderBytes = 20;
    if (data.size() < kHeaderBytes || !data.starts_with("KPM1")) {
      return false;
    }
    const uint32_t stem_count = ReadLittleEndian<uint32_t>(data, 4);
    const uint32_t form_count = ReadLittleEndian<uint32_t>(data, 8);
    const uint32_t ending_count = ReadLittleEndian<uint32_t>(data, 12);
    const uint32_t string_bytes = ReadLittleEndian<uint32_t>(data, 16);
    const size_t stem_bytes = 16ULL * stem_count;
    const size_t form_bytes = 16ULL * form_count;
    const size_t ending_bytes = 8ULL * ending_count;
    if (data.size() != kHeaderBytes + stem_bytes + form_bytes + ending_bytes +
                           string_bytes) {
      return false;
    }
    const std::string_view stem_data = data.substr(kHeaderBytes, stem_bytes);
    const std::string_view form_data =
        data.substr(kHeaderBytes + stem_bytes, form_bytes);
    const std::string_view strings = data.substr(data.size() - string_bytes);
    const auto string_at = [&](uint32_t offset, uint32_t size) {
      return offset <= strings.size() && size <= strings.size() - offset
                 ? strings.substr(offset, size)
                 : std::string_view();
    };
    morph_stems_.reserve(stem_count);
    morph_forms_.reserve(form_count);
    morph_form_keys_.reserve(form_count);
    morph_stem_keys_.reserve(stem_count);
    for (uint32_t i = 0; i < stem_count; ++i) {
      const size_t at = 16ULL * i;
      const uint32_t offset = ReadLittleEndian<uint32_t>(stem_data, at);
      const uint32_t size = ReadLittleEndian<uint32_t>(stem_data, at + 4);
      const uint32_t begin = ReadLittleEndian<uint32_t>(stem_data, at + 8);
      const uint32_t count = ReadLittleEndian<uint32_t>(stem_data, at + 12);
      const std::string_view surface = string_at(offset, size);
      const auto key = SurfaceKey(surface);
      if (surface.empty() || !key || begin > form_count ||
          count > form_count - begin) {
        return false;
      }
      morph_stems_.push_back({surface, begin, count});
      morph_stem_keys_.push_back(*key);
    }
    for (uint32_t i = 0; i < form_count; ++i) {
      const size_t at = 16ULL * i;
      const uint32_t offset = ReadLittleEndian<uint32_t>(form_data, at);
      const uint32_t size = ReadLittleEndian<uint32_t>(form_data, at + 4);
      const uint32_t ending = ReadLittleEndian<uint32_t>(form_data, at + 8);
      const uint32_t frequency = ReadLittleEndian<uint32_t>(form_data, at + 12);
      const std::string_view surface = string_at(offset, size);
      const auto key = SurfaceKey(surface);
      if (surface.empty() || !key || ending >= ending_count || frequency == 0) {
        return false;
      }
      morph_forms_.push_back({surface, ending, frequency});
      morph_form_keys_.push_back(*key);
    }
    for (uint32_t i = 0; i < stem_count; ++i) {
      stem_lookup_.emplace(morph_stem_keys_[i], i);
      max_stem_key_bytes_ =
          std::max(max_stem_key_bytes_, morph_stem_keys_[i].size());
    }
    for (uint32_t i = 0; i < form_count; ++i) {
      morph_form_endings_.emplace(morph_form_keys_[i], morph_forms_[i].ending);
    }
    return true;
  }

  uint32_t FindStem(std::string_view key) const {
    const size_t limit = std::min(key.size(), max_stem_key_bytes_);
    for (size_t size = limit; size != 0; --size) {
      const auto it = stem_lookup_.find(key.substr(0, size));
      if (it != stem_lookup_.end()) return it->second;
    }
    return kNoWord;
  }

  bool Validate() const {
    if (EdgeBegin(0) != 0 || WordField(0, 0) != 0 || WordField(0, 8) != 0 ||
        NodeField(0, 4) != kNoWord) {
      return false;
    }
    uint32_t terminals = 0;
    for (uint32_t node = 0; node < node_count_; ++node) {
      const uint32_t begin = EdgeBegin(node);
      const uint32_t end = EdgeEnd(node);
      if (begin < node || begin > end || end > edges_.size()) {
        return false;
      }
      uint32_t best = NodeField(node, 4);
      if (best != kNoWord) {
        if (best >= word_count_) {
          return false;
        }
        ++terminals;
      }
      for (uint32_t edge = begin; edge < end; ++edge) {
        const auto label = static_cast<unsigned char>(edges_[edge]);
        if (label > hangul::kTBase + hangul::kTCount - 1 - hangul::kLBase ||
            (edge != begin &&
             static_cast<unsigned char>(edges_[edge - 1]) >= label)) {
          return false;
        }
        best = std::min(best, NodeField(edge + 1, 8));
      }
      if (best >= word_count_ || NodeField(node, 8) != best) {
        return false;
      }
    }
    if (terminals != word_count_) {
      return false;
    }
    for (uint32_t id = 0; id < word_count_; ++id) {
      const uint32_t offset = WordField(id, 0);
      const size_t end =
          id + 1 == word_count_ ? surfaces_.size() : WordField(id + 1, 0);
      const uint32_t frequency = WordField(id, 4);
      const uint32_t begin_next = WordField(id, 8);
      const uint32_t end_next = SuccessorEnd(id);
      if (offset >= end || end > surfaces_.size() || frequency == 0 ||
          (id != 0 && WordField(id - 1, 4) < frequency) ||
          begin_next > end_next || end_next > successors_.size() / 4 ||
          end_next - begin_next > Predictor::kMaxCandidates) {
        return false;
      }
      const auto key = SurfaceKey(Surface(id));
      const uint32_t node = key ? Find(*key) : kNoWord;
      if (node == kNoWord || NodeField(node, 4) != id) {
        return false;
      }
      for (uint32_t i = begin_next; i < end_next; ++i) {
        if (ReadLittleEndian<uint32_t>(successors_, 4ULL * i) >= word_count_) {
          return false;
        }
      }
    }
    return true;
  }

  std::string_view nodes_;
  std::string_view edges_;
  std::string_view words_;
  std::string_view successors_;
  std::string_view surfaces_;
  std::vector<MorphStem> morph_stems_;
  std::vector<MorphForm> morph_forms_;
  std::vector<std::string> morph_stem_keys_;
  std::vector<std::string> morph_form_keys_;
  std::unordered_map<std::string_view, uint32_t> stem_lookup_;
  std::unordered_map<std::string_view, uint32_t> morph_form_endings_;
  size_t max_stem_key_bytes_ = 0;
  uint32_t node_count_ = 0;
  uint32_t word_count_ = 0;
};

struct HistoryEntry {
  uint16_t count = 0;
  int64_t last_used = 0;

  uint16_t Score(int64_t now) const {
    const int64_t periods = (std::max(now, last_used) - last_used) / kHalfLife;
    return periods >= 16 ? 0 : count >> periods;
  }
};

class History {
 public:
  void Learn(std::string_view previous, std::string_view surface,
             std::string key, int64_t now) {
    Key lookup{std::string(previous), std::move(key)};
    auto it = entries_.find(lookup);
    uint16_t count = 1;
    if (it != entries_.end()) {
      now = std::max(now, it->second.entry.last_used);
      count = std::min<int>(it->second.entry.Score(now) + 1,
                            std::numeric_limits<uint16_t>::max());
      Erase(it);
    }
    Insert(std::move(lookup), std::string(surface), {count, now});
    if (entries_.size() > Predictor::kMaxHistoryEntries) {
      Erase(entries_.find(*recency_.front()));
    }
  }

  std::vector<std::string> Top(std::string_view context,
                               const std::vector<std::string>& prefixes,
                               bool completion, int64_t now,
                               size_t limit) const {
    using Ranked = std::pair<int, std::string_view>;
    std::array<Ranked, Predictor::kMaxCandidates> best;
    size_t count = 0;
    for (const auto& prefix : prefixes) {
      auto it = entries_.lower_bound(Key{std::string(context), prefix});
      for (; it != entries_.end() && it->first.first == context &&
             it->first.second.starts_with(prefix);
           ++it) {
        if (completion && it->first.second.size() == prefix.size()) {
          continue;
        }
        const int score = it->second.entry.Score(now);
        if (score == 0) {
          continue;
        }
        const Ranked candidate{-score, it->second.surface};
        auto end = best.begin() + count;
        auto pos = std::lower_bound(best.begin(), end, candidate);
        if (count < limit) {
          ++count;
        } else if (pos == end) {
          continue;
        } else {
          --end;
        }
        std::move_backward(pos, end, end + 1);
        *pos = candidate;
      }
    }
    std::vector<std::string> result;
    for (size_t i = 0; i < count; ++i) {
      result.emplace_back(best[i].second);
    }
    return result;
  }

  void AppendSnapshot(
      std::vector<Predictor::HistorySnapshot::Word>* words) const {
    words->reserve(words->size() + entries_.size());
    for (const Key* key : recency_) {
      const auto it = entries_.find(*key);
      if (it == entries_.end()) continue;
      words->push_back({key->first, it->second.surface,
                        it->second.entry.count, it->second.entry.last_used});
    }
  }

  void Forget(std::string_view word, std::string_view key) {
    for (auto it = entries_.begin(); it != entries_.end();) {
      if (it->first.first == word || it->first.second == key) {
        Erase(it++);
      } else {
        ++it;
      }
    }
  }

  bool Load(std::istream& input, int64_t now) {
    std::string bytes(Predictor::kMaxHistoryBytes + 1, '\0');
    input.read(bytes.data(), bytes.size());
    if (input.bad() || !input.eof() ||
        input.gcount() > Predictor::kMaxHistoryBytes) {
      return false;
    }
    bytes.resize(input.gcount());
    if (bytes.size() < kHistoryHeaderBytes || !bytes.starts_with("KOH2") ||
        ReadLittleEndian<uint32_t>(bytes, 4) !=
            bytes.size() - kHistoryHeaderBytes) {
      return false;
    }
    std::string_view remaining(bytes);
    remaining.remove_prefix(kHistoryHeaderBytes);
    for (size_t records = 0; !remaining.empty(); ++records) {
      if (records >= Predictor::kMaxHistoryEntries ||
          remaining.size() < kHistoryRecordBytes) {
        return false;
      }
      const auto last = ReadLittleEndian<uint64_t>(remaining, 0);
      const auto count = ReadLittleEndian<uint16_t>(remaining, 8);
      const auto previous_size = static_cast<unsigned char>(remaining[10]);
      const auto surface_size = static_cast<unsigned char>(remaining[11]);
      remaining.remove_prefix(kHistoryRecordBytes);
      if (last > std::numeric_limits<int64_t>::max() || count == 0 ||
          remaining.size() < previous_size + surface_size) {
        return false;
      }
      const auto previous = remaining.substr(0, previous_size);
      const auto surface = remaining.substr(previous_size, surface_size);
      remaining.remove_prefix(previous_size + surface_size);
      auto key = SurfaceKey(surface);
      if (!key || (!previous.empty() && !SurfaceKey(previous))) {
        return false;
      }
      const HistoryEntry entry{count, std::min<int64_t>(last, now)};
      if (!Insert(Key{std::string(previous), std::move(*key)},
                  std::string(surface), entry)) {
        return false;
      }
    }
    for (auto it = entries_.begin(); it != entries_.end();) {
      if (it->second.entry.Score(now) == 0) {
        Erase(it++);
      } else {
        ++it;
      }
    }
    return true;
  }

  bool Save(std::ostream& output, int64_t now) const {
    std::string bytes;
    for (const Key* key : recency_) {
      const auto& [surface, entry, position] = entries_.find(*key)->second;
      if (entry.Score(now) == 0) {
        continue;
      }
      AppendLittleEndian(static_cast<uint64_t>(entry.last_used), bytes);
      AppendLittleEndian(entry.count, bytes);
      bytes.push_back(static_cast<char>(key->first.size()));
      bytes.push_back(static_cast<char>(surface.size()));
      bytes.append(key->first);
      bytes.append(surface);
    }
    std::string header = "KOH2";
    AppendLittleEndian(static_cast<uint32_t>(bytes.size()), header);
    output.write(header.data(), header.size())
        .write(bytes.data(), bytes.size());
    return static_cast<bool>(output);
  }

 private:
  using Key = std::pair<std::string, std::string>;  // (NFC context, jamo key)
  using Recency = std::list<const Key*>;
  struct Value {
    std::string surface;
    HistoryEntry entry;
    Recency::iterator position;
  };
  using Entries = std::map<Key, Value>;

  bool Insert(Key key, std::string surface, HistoryEntry entry) {
    auto [it, inserted] = entries_.try_emplace(
        std::move(key), Value{std::move(surface), entry, {}});
    if (inserted) {
      it->second.position = recency_.insert(recency_.end(), &it->first);
    }
    return inserted;
  }

  void Erase(Entries::iterator it) {
    recency_.erase(it->second.position);
    entries_.erase(it);
  }

  Entries entries_;
  Recency recency_;
};

void AddCandidate(std::string_view candidate, size_t limit,
                  std::vector<std::string>& result) {
  if (result.size() < limit &&
      std::find(result.begin(), result.end(), candidate) == result.end()) {
    result.emplace_back(candidate);
  }
}

}  // namespace

struct BoundaryEntry {
  bool space;
  uint16_t count;
  int64_t last_used;
  std::list<uint64_t>::iterator position;

  uint16_t Score(int64_t now) const {
    const int64_t periods = (std::max(now, last_used) - last_used) / kHalfLife;
    return periods >= 16 ? 0 : count >> periods;
  }
};

struct Predictor::Impl {
  std::string owned_bytes;
  Model model;
  std::unique_ptr<History> history = std::make_unique<History>();
  std::map<uint32_t, HistoryEntry> endings;
  std::map<uint64_t, BoundaryEntry> boundaries;
  std::list<uint64_t> boundary_recency;
};

namespace {

struct LoadedBoundary {
  uint64_t key;
  bool space;
  uint16_t count;
  int64_t last_used;
};

void AppendSection(char type, const std::string& bytes, std::string* payload) {
  payload->push_back(type);
  AppendLittleEndian(static_cast<uint32_t>(bytes.size()), *payload);
  payload->append(bytes);
}

bool LoadEndingSection(std::string_view section, int64_t now,
                       std::map<uint32_t, HistoryEntry>* endings) {
  constexpr size_t kRecordBytes = 16;
  if (section.size() % kRecordBytes != 0 ||
      section.size() / kRecordBytes > Predictor::kMaxHistoryEntries) {
    return false;
  }
  for (size_t offset = 0; offset < section.size(); offset += kRecordBytes) {
    const uint32_t ending = ReadLittleEndian<uint32_t>(section, offset);
    const uint16_t count = ReadLittleEndian<uint16_t>(section, offset + 4);
    const uint16_t reserved = ReadLittleEndian<uint16_t>(section, offset + 6);
    const uint64_t last = ReadLittleEndian<uint64_t>(section, offset + 8);
    if (count == 0 || reserved != 0 ||
        last > std::numeric_limits<int64_t>::max() ||
        endings->contains(ending)) {
      return false;
    }
    HistoryEntry entry{count, std::min<int64_t>(last, now)};
    if (entry.Score(now) != 0) endings->emplace(ending, entry);
  }
  return true;
}

bool LoadBoundarySection(std::string_view section, int64_t now,
                         std::vector<LoadedBoundary>* boundaries) {
  constexpr size_t kRecordBytes = 20;
  if (section.size() % kRecordBytes != 0 ||
      section.size() / kRecordBytes > Predictor::kMaxHistoryEntries) {
    return false;
  }
  for (size_t offset = 0; offset < section.size(); offset += kRecordBytes) {
    const uint64_t key = ReadLittleEndian<uint64_t>(section, offset);
    const uint64_t last = ReadLittleEndian<uint64_t>(section, offset + 8);
    const uint16_t count = ReadLittleEndian<uint16_t>(section, offset + 16);
    const auto flags = static_cast<unsigned char>(section[offset + 18]);
    const auto reserved = static_cast<unsigned char>(section[offset + 19]);
    if (count == 0 || flags > 1 || reserved != 0 ||
        last > std::numeric_limits<int64_t>::max() ||
        std::ranges::find(*boundaries, key, &LoadedBoundary::key) !=
            boundaries->end()) {
      return false;
    }
    LoadedBoundary entry{key, flags == 1, count, std::min<int64_t>(last, now)};
    const BoundaryEntry scored{entry.space, entry.count, entry.last_used, {}};
    if (scored.Score(now) != 0) boundaries->push_back(entry);
  }
  return true;
}

template <typename ImplT>
bool LoadHistoryBytes(std::string bytes, ImplT& impl, int64_t now) {
  std::string word_bytes;
  std::map<uint32_t, HistoryEntry> endings;
  std::vector<LoadedBoundary> boundaries;
  if (bytes.starts_with("KOH2")) {
    word_bytes = std::move(bytes);
  } else if (bytes.starts_with("KOH3")) {
    if (bytes.size() < kHistoryHeaderBytes ||
        ReadLittleEndian<uint32_t>(bytes, 4) !=
            bytes.size() - kHistoryHeaderBytes) {
      return false;
    }
    std::string_view payload(bytes);
    payload.remove_prefix(kHistoryHeaderBytes);
    bool saw_words = false;
    bool saw_endings = false;
    bool saw_boundaries = false;
    while (!payload.empty()) {
      if (payload.size() < 5) return false;
      const char type = payload[0];
      const uint32_t size = ReadLittleEndian<uint32_t>(payload, 1);
      payload.remove_prefix(5);
      if (size > payload.size()) return false;
      const std::string_view section = payload.substr(0, size);
      payload.remove_prefix(size);
      if (type == 'W') {
        if (saw_words) return false;
        saw_words = true;
        word_bytes = std::string(section);
      } else if (type == 'E') {
        if (saw_endings || !LoadEndingSection(section, now, &endings)) {
          return false;
        }
        saw_endings = true;
      } else if (type == 'B') {
        if (saw_boundaries || !LoadBoundarySection(section, now, &boundaries)) {
          return false;
        }
        saw_boundaries = true;
      }
    }
    if (!saw_words) return false;
  } else {
    return false;
  }

  auto history = std::make_unique<History>();
  std::istringstream word_input(word_bytes, std::ios::binary);
  if (!history->Load(word_input, now)) return false;
  impl.history = std::move(history);
  impl.endings = std::move(endings);
  impl.boundaries.clear();
  impl.boundary_recency.clear();
  for (const LoadedBoundary& loaded : boundaries) {
    impl.boundary_recency.push_back(loaded.key);
    impl.boundaries.emplace(
        loaded.key,
        BoundaryEntry{loaded.space, loaded.count, loaded.last_used,
                      std::prev(impl.boundary_recency.end())});
  }
  return true;
}

template <typename ImplT>
uint16_t EndingScore(const ImplT& impl, uint32_t ending, int64_t now) {
  const auto it = impl.endings.find(ending);
  return it == impl.endings.end() ? 0 : it->second.Score(now);
}

template <typename ImplT>
void LearnEnding(ImplT& impl, std::string_view word, FieldMode mode,
                 int64_t now) {
  if (mode != FieldMode::kPersonalized || now < 0) return;
  const auto key = SurfaceKey(word);
  if (!key) return;
  const auto ending = impl.model.MorphEnding(*key);
  if (!ending) return;
  auto [it, inserted] =
      impl.endings.try_emplace(*ending, HistoryEntry{0, now});
  now = std::max(now, it->second.last_used);
  it->second.count = std::min<int>(it->second.Score(now) + 1,
                                   std::numeric_limits<uint16_t>::max());
  it->second.last_used = now;
}

template <typename ImplT>
std::vector<std::string> CompleteFromKeys(
    const ImplT& impl, const std::vector<std::string>& keys,
    FieldMode mode, int64_t now, size_t limit, bool allow_exact = false) {
  std::vector<std::string> result;
  if (mode == FieldMode::kPersonalized) {
    result = impl.history->Top({}, keys, true, now, limit);
  }
  if (result.size() < limit) {
    for (const uint32_t id : impl.model.Complete(keys, limit)) {
      AddCandidate(impl.model.Surface(id), limit, result);
    }
  }
  if (result.size() < limit) {
    const auto ending_score = [&](uint32_t ending) {
      return mode == FieldMode::kPersonalized ? EndingScore(impl, ending, now)
                                              : 0;
    };
    for (const auto& candidate : impl.model.MorphComplete(
             keys, limit - result.size(), ending_score, allow_exact)) {
      AddCandidate(candidate.surface, limit, result);
    }
  }
  return result;
}

}  // namespace

Predictor::Predictor(std::unique_ptr<Impl> impl) : impl_(std::move(impl)) {}
Predictor::~Predictor() = default;

std::unique_ptr<Predictor> Predictor::FromModel(std::string model) {
  auto impl = std::make_unique<Impl>();
  impl->owned_bytes = std::move(model);
  const std::string_view bytes = impl->owned_bytes;
  return Create(std::move(impl), bytes);
}

std::unique_ptr<Predictor> Predictor::FromModelView(std::string_view model) {
  return Create(std::make_unique<Impl>(), model);
}

std::unique_ptr<Predictor> Predictor::Create(std::unique_ptr<Impl> impl,
                                             std::string_view bytes) {
  if (!impl->model.Init(bytes)) {
    return nullptr;
  }
  return std::unique_ptr<Predictor>(new Predictor(std::move(impl)));
}

std::vector<std::string> Predictor::Complete(std::string_view prefix,
                                             FieldMode mode, int64_t now,
                                             size_t limit) const {
  if (mode == FieldMode::kSensitive || limit == 0) {
    return {};
  }
  limit = std::min(limit, kMaxCandidates);
  return CompleteFromKeys(*impl_, PrefixKeys(prefix), mode, now, limit);
}

std::vector<std::string> Predictor::CompleteComposition(
    std::string_view committed, char32_t initial, char32_t medial,
    char32_t final, FieldMode mode, int64_t now, size_t limit) const {
  if (mode == FieldMode::kSensitive || limit == 0) {
    return {};
  }
  limit = std::min(limit, kMaxCandidates);
  std::vector<std::string> keys;
  for (const std::string& input :
       CompositionInputs(committed, initial, medial, final)) {
    for (std::string key : PrefixKeys(input)) {
      if (std::find(keys.begin(), keys.end(), key) == keys.end()) {
        keys.push_back(std::move(key));
      }
    }
  }
  return CompleteFromKeys(*impl_, keys, mode, now, limit,
                          /*allow_exact=*/true);
}

std::vector<std::string> Predictor::NextAfterSpace(std::string_view previous,
                                                   FieldMode mode, int64_t now,
                                                   size_t limit) const {
  if (mode == FieldMode::kSensitive || limit == 0) {
    return {};
  }
  limit = std::min(limit, kMaxCandidates);
  std::vector<std::string> result;
  const auto key = SurfaceKey(previous);
  if (mode == FieldMode::kPersonalized && key) {
    result = impl_->history->Top(previous, {""}, false, now, limit);
  }
  if (result.size() < limit && key) {
    for (const uint32_t id : impl_->model.Next(*key)) {
      AddCandidate(impl_->model.Surface(id), limit, result);
    }
  }
  for (uint32_t id = 0; result.size() < limit && id < impl_->model.word_count();
       ++id) {
    AddCandidate(impl_->model.Surface(id), limit, result);
  }
  return result;
}

void Predictor::LearnCompletion(std::string_view word, FieldMode mode,
                                int64_t now) {
  if (mode == FieldMode::kPersonalized && now >= 0) {
    if (auto key = SurfaceKey(word)) {
      impl_->history->Learn({}, word, std::move(*key), now);
      LearnEnding(*impl_, word, mode, now);
    }
  }
}

void Predictor::LearnPair(std::string_view previous, std::string_view word,
                          FieldMode mode, int64_t now) {
  if (mode == FieldMode::kPersonalized && now >= 0 && SurfaceKey(previous)) {
    if (auto key = SurfaceKey(word)) {
      impl_->history->Learn(previous, word, std::move(*key), now);
      LearnEnding(*impl_, word, mode, now);
    }
  }
}

void Predictor::LearnBoundary(uint64_t key, bool space, FieldMode mode,
                              int64_t now) {
  if (mode != FieldMode::kPersonalized || now < 0) return;
  auto& boundaries = impl_->boundaries;
  auto it = boundaries.find(key);
  if (it == boundaries.end()) {
    if (boundaries.size() >= kMaxHistoryEntries) {
      boundaries.erase(impl_->boundary_recency.front());
      impl_->boundary_recency.pop_front();
    }
    impl_->boundary_recency.push_back(key);
    boundaries.emplace(
        key, BoundaryEntry{space, 1, now,
                           std::prev(impl_->boundary_recency.end())});
    return;
  }
  now = std::max(now, it->second.last_used);
  const uint16_t score = it->second.Score(now);
  if (it->second.space == space && score != 0) {
    it->second.count = std::min<int>(score + 1,
                                     std::numeric_limits<uint16_t>::max());
  } else {
    it->second.space = space;
    it->second.count = 1;
  }
  it->second.last_used = now;
  impl_->boundary_recency.erase(it->second.position);
  impl_->boundary_recency.push_back(key);
  it->second.position = std::prev(impl_->boundary_recency.end());
}

std::optional<bool> Predictor::BoundaryPreference(uint64_t key, FieldMode mode,
                                                  int64_t now) const {
  if (mode != FieldMode::kPersonalized || now < 0) return std::nullopt;
  const auto it = impl_->boundaries.find(key);
  if (it == impl_->boundaries.end() || it->second.Score(now) < 2) {
    return std::nullopt;
  }
  return it->second.space;
}

void Predictor::Forget(std::string_view word) {
  if (const auto key = SurfaceKey(word)) {
    impl_->history->Forget(word, *key);
  }
}

void Predictor::ClearHistory() {
  impl_->history = std::make_unique<History>();
  impl_->endings.clear();
  impl_->boundaries.clear();
  impl_->boundary_recency.clear();
}

bool Predictor::LoadHistory(std::istream& input, int64_t now) {
  std::string bytes(Predictor::kMaxHistoryBytes + 1, '\0');
  input.read(bytes.data(), bytes.size());
  if (input.bad() || !input.eof() ||
      input.gcount() > Predictor::kMaxHistoryBytes) {
    return false;
  }
  bytes.resize(input.gcount());
  auto next = std::make_unique<Impl>();
  if (!LoadHistoryBytes(std::move(bytes), *next, std::max<int64_t>(now, 0))) {
    return false;
  }
  impl_->history = std::move(next->history);
  impl_->endings = std::move(next->endings);
  impl_->boundaries = std::move(next->boundaries);
  impl_->boundary_recency = std::move(next->boundary_recency);
  return true;
}

bool Predictor::SaveHistory(std::ostream& output, int64_t now) const {
  return SaveHistorySnapshot(SnapshotHistory(), output, now);
}

Predictor::HistorySnapshot Predictor::SnapshotHistory() const {
  HistorySnapshot snapshot;
  impl_->history->AppendSnapshot(&snapshot.words);
  snapshot.endings.reserve(impl_->endings.size());
  for (const auto& [ending, entry] : impl_->endings) {
    snapshot.endings.push_back({ending, entry.count, entry.last_used});
  }
  snapshot.boundaries.reserve(impl_->boundaries.size());
  for (const uint64_t key : impl_->boundary_recency) {
    const auto it = impl_->boundaries.find(key);
    if (it == impl_->boundaries.end()) continue;
    snapshot.boundaries.push_back(
        {key, it->second.space, it->second.count, it->second.last_used});
  }
  return snapshot;
}

bool Predictor::SaveHistorySnapshot(const HistorySnapshot& snapshot,
                                    std::ostream& output, int64_t now) {
  std::string word_bytes;
  for (const auto& word : snapshot.words) {
    const HistoryEntry entry{word.count, word.last_used};
    if (entry.Score(now) == 0) continue;
    AppendLittleEndian(static_cast<uint64_t>(word.last_used), word_bytes);
    AppendLittleEndian(word.count, word_bytes);
    word_bytes.push_back(static_cast<char>(word.context.size()));
    word_bytes.push_back(static_cast<char>(word.surface.size()));
    word_bytes.append(word.context);
    word_bytes.append(word.surface);
  }
  std::string words = "KOH2";
  AppendLittleEndian(static_cast<uint32_t>(word_bytes.size()), words);
  words.append(word_bytes);
  if (snapshot.endings.empty() && snapshot.boundaries.empty()) {
    output.write(words.data(), words.size());
    return static_cast<bool>(output);
  }

  std::string endings;
  for (const auto& ending : snapshot.endings) {
    const HistoryEntry entry{ending.count, ending.last_used};
    if (entry.Score(now) == 0) continue;
    AppendLittleEndian(ending.ending, endings);
    AppendLittleEndian(ending.count, endings);
    AppendLittleEndian(uint16_t{0}, endings);
    AppendLittleEndian(static_cast<uint64_t>(ending.last_used), endings);
  }
  std::string boundaries;
  for (const auto& boundary : snapshot.boundaries) {
    const BoundaryEntry entry{boundary.space, boundary.count,
                              boundary.last_used, {}};
    if (entry.Score(now) == 0) continue;
    AppendLittleEndian(boundary.key, boundaries);
    AppendLittleEndian(static_cast<uint64_t>(boundary.last_used), boundaries);
    AppendLittleEndian(boundary.count, boundaries);
    boundaries.push_back(boundary.space ? '\1' : '\0');
    boundaries.push_back('\0');
  }
  std::string payload;
  AppendSection('W', words, &payload);
  if (!endings.empty()) AppendSection('E', endings, &payload);
  if (!boundaries.empty()) AppendSection('B', boundaries, &payload);
  if (payload.size() > Predictor::kMaxHistoryBytes - kHistoryHeaderBytes) {
    return false;
  }
  std::string header = "KOH3";
  AppendLittleEndian(static_cast<uint32_t>(payload.size()), header);
  output.write(header.data(), header.size())
      .write(payload.data(), payload.size());
  return static_cast<bool>(output);
}

}  // namespace mozc::ko_predict
