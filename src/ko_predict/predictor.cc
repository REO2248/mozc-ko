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
    if (node_count_ == 0 || word_count_ == 0 ||
        data.size() != kHeaderBytes + 13ULL * node_count_ - 1 +
                           12ULL * word_count_ + 4ULL * successor_count +
                           surface_bytes) {
      return false;
    }
    nodes_ = data.substr(kHeaderBytes, 12ULL * node_count_);
    edges_ = data.substr(kHeaderBytes + nodes_.size(), node_count_ - 1);
    words_ = data.substr(kHeaderBytes + nodes_.size() + edges_.size(),
                         12ULL * word_count_);
    successors_ = data.substr(
        kHeaderBytes + nodes_.size() + edges_.size() + words_.size(),
        4ULL * successor_count);
    surfaces_ = data.substr(data.size() - surface_bytes);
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
  uint32_t node_count_ = 0;
  uint32_t word_count_ = 0;
};

struct HistoryEntry {
  uint16_t count;
  int64_t last_used;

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
  std::map<uint64_t, BoundaryEntry> boundaries;
  std::list<uint64_t> boundary_recency;
};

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
  const auto keys = PrefixKeys(prefix);
  std::vector<std::string> result;
  if (mode == FieldMode::kPersonalized) {
    result = impl_->history->Top({}, keys, true, now, limit);
  }
  if (result.size() < limit) {
    for (const uint32_t id : impl_->model.Complete(keys, limit)) {
      AddCandidate(impl_->model.Surface(id), limit, result);
    }
  }
  return result;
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
    }
  }
}

void Predictor::LearnPair(std::string_view previous, std::string_view word,
                          FieldMode mode, int64_t now) {
  if (mode == FieldMode::kPersonalized && now >= 0 && SurfaceKey(previous)) {
    if (auto key = SurfaceKey(word)) {
      impl_->history->Learn(previous, word, std::move(*key), now);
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
  impl_->boundaries.clear();
  impl_->boundary_recency.clear();
}

bool Predictor::LoadHistory(std::istream& input, int64_t now) {
  auto history = std::make_unique<History>();
  if (!history->Load(input, std::max<int64_t>(now, 0))) {
    return false;
  }
  impl_->history = std::move(history);
  return true;
}

bool Predictor::SaveHistory(std::ostream& output, int64_t now) const {
  return impl_->history->Save(output, now);
}

}  // namespace mozc::ko_predict
