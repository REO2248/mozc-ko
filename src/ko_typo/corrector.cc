// Copyright 2026, mozc-ko contributors.
// SPDX-License-Identifier: BSD-3-Clause

#include "ko_typo/corrector.h"

#include <algorithm>
#include <charconv>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

#include "absl/container/flat_hash_map.h"
#include "absl/strings/str_split.h"
#include "hangul/engine.h"
#include "hangul/keycode.h"
#include "hangul/layout.h"
#include "hangul/layout.pb.h"
#include "ko_typo/edits.h"
#include "ko_typo/replay.h"

namespace mozc::ko_typo {

struct Vocabulary::Impl {
  absl::flat_hash_map<std::string, uint32_t> counts;
};

Vocabulary::Vocabulary(std::unique_ptr<Impl> impl) : impl_(std::move(impl)) {}
Vocabulary::~Vocabulary() = default;

std::shared_ptr<const Vocabulary> Vocabulary::FromTsv(std::string_view tsv) {
  auto impl = std::make_unique<Impl>();
  for (std::string_view line : absl::StrSplit(tsv, '\n')) {
    if (line.ends_with('\r')) line.remove_suffix(1);
    if (line.empty() || line.starts_with('#')) continue;
    const size_t tab = line.find('\t');
    if (tab == std::string_view::npos) return nullptr;
    const auto word = line.substr(0, tab);
    if (word.size() > 32 * 3 || !internal::IsModernWord(word)) return nullptr;
    const auto digits = line.substr(tab + 1);
    uint32_t count;
    const auto end = digits.data() + digits.size();
    const auto [ptr, err] = std::from_chars(digits.data(), end, count);
    if (err != std::errc() || ptr != end || count == 0) return nullptr;
    if (!impl->counts.try_emplace(word, count).second) return nullptr;
  }
  if (impl->counts.empty()) return nullptr;
  return std::shared_ptr<const Vocabulary>(new Vocabulary(std::move(impl)));
}

uint32_t Vocabulary::Frequency(std::string_view word) const {
  const auto it = impl_->counts.find(word);
  return it == impl_->counts.end() ? 0 : it->second;
}

struct Corrector::Impl {
  std::shared_ptr<const hangul::CompiledLayout> layout;
  std::shared_ptr<const Vocabulary> vocabulary;
  hangul::Options options;
  internal::KeyboardEdits edits;
};

Corrector::Corrector(std::shared_ptr<const hangul::CompiledLayout> layout,
                     std::shared_ptr<const Vocabulary> vocabulary,
                     const hangul::Options& options)
    : impl_(new Impl{layout, std::move(vocabulary), options,
                     internal::KeyboardEdits(*layout)}) {}

Corrector::~Corrector() = default;

std::vector<Candidate> Corrector::Suggest(
    std::span<const hangul::KeyStroke> keys, size_t limit) const {
  using Clock = std::chrono::steady_clock;
  const auto deadline = Clock::now() + std::chrono::milliseconds(2);
  if (limit == 0 || keys.empty() || keys.size() > kMaxStrokes) return {};

  hangul::Engine engine(impl_->layout, impl_->options);
  const auto original = internal::Replay(engine, keys);
  if (!original || original->empty() ||
      original->find_first_of(" \t\r\n") != std::string::npos) {
    return {};
  }
  const uint32_t original_count = impl_->vocabulary->Frequency(*original);
  if (original_count >= kFrequentCount) return {};
  const double original_score = original_count ? std::log2(original_count) : 0;

  hangul::Engine prefix_engine(impl_->layout, impl_->options);
  std::string prefix_text;
  size_t prefix_size = 0;
  bool prefix_valid = true;
  absl::flat_hash_map<std::string, Candidate> found;
  const bool completed = impl_->edits.Visit(
      keys, [&](const auto edited, internal::Edit edit, size_t changed_index) {
        if (Clock::now() >= deadline) return false;
        while (prefix_valid && prefix_size < changed_index) {
          prefix_valid = internal::AppendKey(prefix_engine, keys[prefix_size++],
                                             /*modern_only=*/true, prefix_text);
        }
        if (!prefix_valid) return false;
        engine = prefix_engine;
        auto word =
            internal::ReplaySuffix(engine, edited.subspan(changed_index),
                                   /*modern_only=*/true, prefix_text);
        if (!word || *word == *original) return true;
        const uint32_t count = impl_->vocabulary->Frequency(*word);
        if (count == 0) return true;
        const int cost = internal::Cost(edit);
        const double score = std::log2(count) - cost / 4.0;
        if (original_count && score <= original_score) return true;
        const auto [it, inserted] = found.try_emplace(*word);
        if (inserted || cost < it->second.edit_cost) {
          it->second = {std::move(*word), score, count, cost};
        }
        return true;
      });
  // A non-Hangul commit from the prefix also rules out all subsequent edits,
  // whose unchanged prefix is at least as long.
  if ((!completed && prefix_valid) || Clock::now() >= deadline) return {};

  std::vector<Candidate> result;
  result.reserve(found.size());
  for (auto& [word, candidate] : found) result.push_back(std::move(candidate));
  limit = std::min(limit, result.size());
  std::partial_sort(result.begin(), result.begin() + limit, result.end(),
                    [](const Candidate& a, const Candidate& b) {
                      if (a.score != b.score) return a.score > b.score;
                      if (a.edit_cost != b.edit_cost)
                        return a.edit_cost < b.edit_cost;
                      return a.word < b.word;
                    });
  result.resize(limit);
  if (Clock::now() >= deadline) return {};
  return result;
}

}  // namespace mozc::ko_typo
