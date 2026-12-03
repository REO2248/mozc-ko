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
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

#include "absl/container/flat_hash_map.h"
#include "absl/functional/function_ref.h"
#include "absl/strings/str_split.h"
#include "hangul/engine.h"
#include "hangul/keycode.h"
#include "hangul/layout.h"
#include "hangul/layout.pb.h"
#include "ko_typo/edits.h"
#include "ko_typo/keyboard_geometry.h"
#include "ko_typo/replay.h"

namespace mozc::ko_typo {
namespace {

constexpr auto kSearchBudget = std::chrono::milliseconds(2);
constexpr auto kCleanupAllowance = std::chrono::microseconds(50);

bool Better(const Candidate& a, const Candidate& b) {
  if (a.score != b.score) return a.score > b.score;
  if (a.edit_cost != b.edit_cost) return a.edit_cost < b.edit_cost;
  return a.word < b.word;
}

}  // namespace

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
    if (word.size() > internal::kMaxReplayBytes ||
        !internal::IsModernWord(word)) {
      return nullptr;
    }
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
  std::optional<internal::KeyboardEdits> edits;
  double original_margin_bits;
  bool use_touch_typing_costs;
};

Corrector::Corrector(std::shared_ptr<const hangul::CompiledLayout> layout,
                     std::shared_ptr<const Vocabulary> vocabulary,
                     const hangul::Options& options,
                     CorrectorOptions correction) {
  auto impl = std::make_unique<Impl>();
  // Engine::ProcessKey copies text bindings to its result. Reject oversized
  // bindings up front, including those reachable only by edited strokes.
  if (internal::HasBoundedTextOutputs(*layout)) {
    impl->edits.emplace(*layout, correction.keyboard);
  }
  impl->layout = std::move(layout);
  impl->vocabulary = std::move(vocabulary);
  impl->options = options;
  const double margin = correction.original_margin_bits;
  impl->original_margin_bits =
      std::isfinite(margin) && margin >= 0
          ? margin
          : CorrectorOptions::kDefaultOriginalMarginBits;
  impl->use_touch_typing_costs = correction.use_touch_typing_costs &&
                               correction.keyboard == KeyboardGeometry::kAnsi &&
                               impl->layout->id == "dubeolsik";
  impl_ = std::move(impl);
}

Corrector::~Corrector() = default;

std::vector<Candidate> Corrector::Suggest(
    std::span<const hangul::KeyStroke> keys, size_t limit) const {
  return Search(keys, limit).candidates;
}

SearchResult Corrector::Search(std::span<const hangul::KeyStroke> keys,
                               size_t limit) const {
  return SearchWithClock(keys, limit, std::chrono::steady_clock::now);
}

SearchResult Corrector::SearchUnknown(
    std::span<const hangul::KeyStroke> keys, std::string_view original,
    std::chrono::steady_clock::time_point deadline, size_t limit,
    absl::FunctionRef<std::chrono::steady_clock::time_point()> now) const {
  if (original.empty() || impl_->vocabulary->Frequency(original) != 0) {
    return {};
  }
  return SearchWithClock(keys, limit, now, original, deadline);
}

SearchResult Corrector::SearchWithClock(
    std::span<const hangul::KeyStroke> keys, size_t limit,
    absl::FunctionRef<std::chrono::steady_clock::time_point()> now,
    std::string_view expected,
    std::chrono::steady_clock::time_point outer_deadline) const {
  const auto deadline =
      std::min(now() + kSearchBudget, outer_deadline) - kCleanupAllowance;
  SearchResult result;
  const auto keep_going = [&] {
    if (now() >= deadline) result.timed_out = true;
    return !result.timed_out;
  };
  limit = std::min(limit, kMaxCandidates);
  if (!impl_->edits || limit == 0 || keys.empty() ||
      keys.size() > kMaxStrokes) {
    return result;
  }
  for (const auto key : keys) {
    if (!keep_going() || !impl_->edits->IsWritingKey(key)) return result;
  }
  hangul::Engine engine(impl_->layout, impl_->options);
  const auto original = internal::Replay(engine, keys, keep_going);
  if (!keep_going() || !original || original->empty()) return result;
  if (!expected.empty() && *original != expected) return result;
  const bool modern = internal::IsModernWord(*original);
  const bool correctable = modern || internal::IsCorrectableOriginal(*original);
  if (!keep_going() || !correctable) return result;
  const uint32_t original_count =
      modern ? impl_->vocabulary->Frequency(*original) : 0;
  if (!keep_going() || original_count >= kFrequentCount) return result;
  const double required_score =
      std::log2(std::max(original_count, uint32_t{1})) +
      impl_->original_margin_bits;

  hangul::Engine prefix_engine(impl_->layout, impl_->options);
  std::string prefix_text;
  size_t prefix_size = 0;
  auto& candidates = result.candidates;
  candidates.reserve(limit);
  impl_->edits->Visit(
      keys, [&](const auto edited, internal::Edit edit, size_t changed_index) {
        if (!keep_going()) return false;
        while (prefix_size < changed_index) {
          if (!keep_going() ||
              !internal::AppendKey(prefix_engine, keys[prefix_size++],
                                   /*modern_only=*/true, prefix_text)) {
            // A rejected commit in the unchanged prefix rules out later edits.
            return false;
          }
        }
        engine = prefix_engine;
        auto word = internal::ReplaySuffix(
            engine, edited.subspan(changed_index),
            /*modern_only=*/true, prefix_text, keep_going);
        if (result.timed_out) return false;
        if (!word || *word == *original) return true;
        const uint32_t count = impl_->vocabulary->Frequency(*word);
        if (count == 0) return true;
        const double log_frequency = std::log2(count);
        int cost = internal::Cost(edit);
        // Keep the margin calibrated to the flat costs. The typing prior
        // can change the order of eligible candidates, not their eligibility.
        if (modern && log_frequency - cost / 4.0 < required_score) return true;
        if (impl_->use_touch_typing_costs &&
            (edit == internal::Edit::kSubstitute ||
             edit == internal::Edit::kTranspose ||
             edit == internal::Edit::kShift)) {
          cost = internal::TouchTypingCost(edit, keys[changed_index],
                                           edited[changed_index]);
        }
        const double score = log_frequency - cost / 4.0;
        Candidate candidate{std::move(*word), score, count, cost};
        const auto same =
            std::ranges::find(candidates, candidate.word, &Candidate::word);
        if (same != candidates.end()) {
          if (Better(candidate, *same)) *same = std::move(candidate);
        } else if (candidates.size() < limit) {
          candidates.push_back(std::move(candidate));
        } else {
          const auto worst = std::ranges::max_element(candidates, Better);
          if (Better(candidate, *worst)) *worst = std::move(candidate);
        }
        return true;
      });
  if (keep_going()) {
    std::ranges::sort(candidates, Better);
  }
  if (!keep_going()) candidates.clear();
  return result;
}

}  // namespace mozc::ko_typo
