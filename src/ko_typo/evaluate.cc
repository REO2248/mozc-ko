// Copyright 2026, mozc-ko contributors.
// SPDX-License-Identifier: BSD-3-Clause

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <iterator>
#include <map>
#include <memory>
#include <optional>
#include <random>
#include <span>
#include <sstream>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "hangul/engine.h"
#include "hangul/jamo.h"
#include "hangul/keycode.h"
#include "hangul/layout.h"
#include "ko_typo/corrector.h"
#include "ko_typo/edits.h"
#include "ko_typo/replay.h"
#include "rules_cc/cc/runfiles/runfiles.h"

namespace mozc::ko_typo {
namespace {

using hangul::KeyStroke;
using internal::Edit;
using Keys = std::vector<KeyStroke>;
using Clock = std::chrono::steady_clock;
using rules_cc::cc::runfiles::Runfiles;

constexpr std::array<std::string_view, 5> kEditNames = {
    "substitute", "insert", "delete", "transpose", "shift",
};

bool SameKey(KeyStroke a, KeyStroke b) {
  return a.code == b.code && a.modifiers == b.modifiers;
}

// The two built-ins use ASCII writing keys and one- or two-stroke jamo.
// Build a canonical encoding from their active key and combination rules.
// The entire encoded word is round-tripped before using it as a gold case.
class Encoder {
 public:
  explicit Encoder(const hangul::CompiledLayout& layout) {
    std::map<char32_t, Keys> single;
    // Start with ordinary letter and number keys (e.g. 390's v before /).
    for (const unsigned char c :
         std::string_view("abcdefghijklmnopqrstuvwxyz0123456789"
                          "`;[]',./\\-=ABCDEFGHIJKLMNOPQRSTUVWXYZ"
                          "~!@#$%^&*()_+{}|:\"<>?")) {
      const auto key = hangul::FromUsChar(c);
      if (!key) continue;
      const auto it = layout.keys.find(
          hangul::PackKey(hangul::CodeIndex(key->code), key->modifiers));
      if (it == layout.keys.end()) continue;
      for (const auto& out : it->second) {
        if (out.is_text) continue;
        if (out.jamo.either) {
          if (out.jamo.initial)
            single.try_emplace(out.jamo.initial, Keys{*key});
          if (out.jamo.final) single.try_emplace(out.jamo.final, Keys{*key});
        } else {
          single.try_emplace(out.jamo.jamo, Keys{*key});
        }
      }
    }
    encodings_ = single;

    // Prefer 390's right-hand vowels for compound medials.
    if (layout.id == "sebeolsik-390" || layout.id == "sebeolsik-final") {
      single.at(U'ᅩ') = {*hangul::FromUsChar('/')};
      single.at(U'ᅮ') = {*hangul::FromUsChar('9')};
    }
    for (const auto& [pair, rules] : layout.combine) {
      const auto first = single.find(pair.first);
      const auto second = single.find(pair.second);
      if (first == single.end() || second == single.end()) continue;
      for (const auto& rule : rules) {
        if (hangul::RuleActive(rule, layout.options)) {
          encodings_.try_emplace(
              rule.result, Keys{first->second.front(), second->second.front()});
        }
      }
    }
  }

  Keys Encode(std::string_view word) const {
    const auto text = hangul::DecodeUtf8(word);
    if (!text) return {};
    Keys keys;
    for (const char32_t c : *text) {
      const auto syllable = hangul::DecomposeSyllable(c);
      if (!syllable) return {};
      for (const char32_t jamo : {syllable->l, syllable->v, syllable->t}) {
        if (jamo == 0) continue;
        const auto it = encodings_.find(jamo);
        if (it == encodings_.end()) return {};
        keys.insert(keys.end(), it->second.begin(), it->second.end());
      }
    }
    return keys;
  }

 private:
  std::map<char32_t, Keys> encodings_;
};

struct Typo {
  Keys keys;
  Edit edit;
};

size_t Sample(std::mt19937& random, size_t n) { return random() % n; }

std::optional<Typo> MakeTypo(const Keys& clean, std::string_view word,
                             hangul::Engine& engine, std::mt19937& random) {
  // Initial draw weights 35/20/20/15/10, shared across layouts. Retry
  // impossible errors and edits that leave the composed word unchanged.
  constexpr std::array<size_t, 5> kCumulative{35, 55, 75, 90, 100};
  for (int trial = 0; trial < 32; ++trial) {
    const size_t draw = Sample(random, 100);
    const auto edit = static_cast<Edit>(
        std::upper_bound(kCumulative.begin(), kCumulative.end(), draw) -
        kCumulative.begin());
    const size_t i = Sample(random, clean.size());
    Keys noisy = clean;
    switch (edit) {
      case Edit::kSubstitute: {
        const Keys neighbors = internal::Neighbors(clean[i]);
        if (neighbors.empty()) continue;
        noisy[i] = neighbors[Sample(random, neighbors.size())];
        break;
      }
      case Edit::kInsert: {
        const Keys neighbors = internal::Neighbors(clean[i]);
        const KeyStroke extra =
            neighbors.empty() || Sample(random, 2) == 0
                ? clean[i]
                : neighbors[Sample(random, neighbors.size())];
        noisy.insert(noisy.begin() + i + Sample(random, 2), extra);
        break;
      }
      case Edit::kDelete:
        if (clean.size() < 2) continue;
        noisy.erase(noisy.begin() + i);
        break;
      case Edit::kTranspose: {
        if (clean.size() < 2) continue;
        const size_t j = Sample(random, clean.size() - 1);
        if (SameKey(clean[j], clean[j + 1])) continue;
        std::swap(noisy[j], noisy[j + 1]);
        break;
      }
      case Edit::kShift:
        noisy[i].modifiers ^= hangul::kShift;
        break;
    }
    const auto typed = internal::Replay(engine, noisy);
    if (typed && !typed->empty() && *typed != word) {
      return Typo{std::move(noisy), edit};
    }
  }
  return std::nullopt;
}

struct Stats {
  size_t held_out = 0, known = 0, replay_failed = 0;
  size_t clean = 0, false_proposals = 0;
  size_t typos = 0, proposed = 0, candidates = 0, top1 = 0, top3 = 0;
  size_t clean_timeouts = 0, typo_timeouts = 0;
  std::vector<double> clean_us, typo_us;
};

struct Observation {
  SearchResult result;
  double us;
};

Observation Observe(const Corrector& corrector,
                    std::span<const KeyStroke> keys) {
  const auto start = Clock::now();
  auto result = corrector.Search(keys, 3);
  const double us =
      std::chrono::duration<double, std::micro>(Clock::now() - start).count();
  return {std::move(result), us};
}

void AddClean(Stats& stats, const Observation& correct) {
  ++stats.clean;
  stats.false_proposals += !correct.result.candidates.empty();
  stats.clean_timeouts += correct.result.timed_out;
  stats.clean_us.push_back(correct.us);
}

void AddTypo(Stats& stats, const Observation& typo, std::string_view word) {
  ++stats.typos;
  const auto& candidates = typo.result.candidates;
  stats.typo_timeouts += typo.result.timed_out;
  stats.proposed += !candidates.empty();
  stats.candidates += candidates.size();
  stats.top1 += !candidates.empty() && candidates.front().word == word;
  stats.top3 += std::ranges::any_of(candidates, [word](const auto& candidate) {
    return candidate.word == word;
  });
  stats.typo_us.push_back(typo.us);
}

double Percent(size_t n, size_t total) { return total ? 100.0 * n / total : 0; }

double Percentile(std::vector<double>& times, double percentile) {
  if (times.empty()) return 0;
  const size_t rank = static_cast<size_t>(std::ceil(times.size() * percentile));
  auto nth = times.begin() + rank - 1;
  std::nth_element(times.begin(), nth, times.end());
  return *nth;
}

void Print(std::string_view layout, double margin, std::string_view group,
           Stats& stats) {
  std::vector<double> all = stats.clean_us;
  all.insert(all.end(), stats.typo_us.begin(), stats.typo_us.end());
  std::cout << layout << ',' << margin << ',' << group << ',' << stats.held_out
            << ',' << stats.known << ',' << stats.replay_failed << ','
            << stats.clean << ',' << stats.typos << ',' << stats.proposed << ','
            << Percent(stats.top1, stats.proposed) << ','
            << Percent(stats.top3, stats.candidates) << ','
            << Percent(stats.top1, stats.typos) << ','
            << Percent(stats.top3, stats.typos) << ','
            << Percent(stats.false_proposals, stats.clean) << ','
            << Percentile(stats.clean_us, 0.95) << ','
            << Percentile(stats.typo_us, 0.95) << ',' << Percentile(all, 0.95)
            << ',' << Percentile(all, 0.99) << ',' << stats.clean_timeouts
            << ',' << stats.typo_timeouts << '\n';
}

void MeasureLongInput(const Corrector& corrector, const Encoder& encoder,
                      std::string_view layout) {
  const Keys syllable = encoder.Encode("가");
  if (syllable.empty()) return;
  Keys keys;
  for (size_t i = 0; i < Corrector::kMaxStrokes; ++i) {
    keys.push_back(syllable[i % syllable.size()]);
  }
  size_t timeouts = 0;
  std::vector<double> times;
  for (int i = 0; i < 100; ++i) {
    const auto observed = Observe(corrector, keys);
    timeouts += observed.result.timed_out;
    times.push_back(observed.us);
  }
  std::cerr << layout << " 32 strokes, p95 " << Percentile(times, 0.95)
            << " us, timeouts " << timeouts << '/' << times.size() << '\n';
}

bool Evaluate(const std::shared_ptr<const Vocabulary>& vocabulary,
              const std::string& held_out, std::string_view id, double margin) {
  const auto layout = hangul::LoadBuiltinLayout(id);
  if (!layout.ok()) {
    std::cerr << layout.status() << '\n';
    return false;
  }
  const Encoder encoder(**layout);
  hangul::Engine engine(*layout);
  const Corrector corrector(
      *layout, vocabulary, hangul::Options(),
      {.original_margin_bits = margin, .use_touch_typing_costs = false});
  const bool by_group = margin == CorrectorOptions::kDefaultOriginalMarginBits;
  std::istringstream input(held_out);
  std::mt19937 random(20261203);
  Stats total;
  std::map<std::string, Stats> domains;
  std::array<Stats, kEditNames.size()> by_edit;
  // Warm engine/vocabulary paths before collecting wall-clock samples.
  Keys warm = encoder.Encode("한글");
  if (warm.empty()) return false;
  warm.pop_back();
  for (int i = 0; i < 100; ++i) corrector.Suggest(warm);

  for (std::string line; std::getline(input, line);) {
    const size_t tab = line.find('\t');
    if (tab == std::string::npos) return false;
    Stats& domain = domains[line.substr(0, tab)];
    const std::string_view word(line.data() + tab + 1, line.size() - tab - 1);
    ++total.held_out;
    ++domain.held_out;
    const bool known = vocabulary->Frequency(word) > 0;
    total.known += known;
    domain.known += known;
    const Keys clean_keys = encoder.Encode(word);
    if (internal::Replay(engine, clean_keys) != word) {
      ++total.replay_failed;
      ++domain.replay_failed;
      continue;
    }
    const Observation clean = Observe(corrector, clean_keys);
    AddClean(total, clean);
    AddClean(domain, clean);
    if (const auto typo = MakeTypo(clean_keys, word, engine, random)) {
      const Observation observation = Observe(corrector, typo->keys);
      AddTypo(total, observation, word);
      AddTypo(domain, observation, word);
      AddTypo(by_edit[static_cast<size_t>(typo->edit)], observation, word);
    }
  }
  Print(id, margin, "all", total);
  if (by_group) {
    for (auto& [name, stats] : domains) Print(id, margin, name, stats);
    for (size_t i = 0; i < kEditNames.size(); ++i) {
      Print(id, margin, kEditNames[i], by_edit[i]);
    }
    MeasureLongInput(corrector, encoder, id);
  }
  return total.typos > 0;
}

std::string ReadFile(const Runfiles& runfiles, const char* location) {
  std::ifstream file(runfiles.Rlocation(location), std::ios::binary);
  return {std::istreambuf_iterator<char>(file),
          std::istreambuf_iterator<char>()};
}

}  // namespace

int RunEvaluation(int argc, char** argv) {
  std::string error;
  std::unique_ptr<Runfiles> runfiles(Runfiles::Create(argv[0], &error));
  if (argc != 3 || !runfiles) {
    std::cerr << "Run with Bazel-provided vocabulary and held-out paths. "
              << error << '\n';
    return 1;
  }
  const std::string model = ReadFile(*runfiles, argv[1]);
  const auto vocabulary = Vocabulary::FromTsv(model);
  const std::string held_out = ReadFile(*runfiles, argv[2]);
  if (!vocabulary || held_out.empty()) {
    std::cerr << "Could not read evaluation data.\n";
    return 1;
  }

  std::cerr << "Vocabulary bytes: " << model.size() << '\n';
  std::cout << std::fixed << std::setprecision(2)
            << "layout,margin_bits,group,held_out,known,replay_failed,clean,"
               "typos,proposed,"
               "top1_precision_pct,candidate_precision_pct,top1_recall_pct,"
               "top3_recall_pct,false_proposal_pct,clean_p95_us,typo_p95_us,"
               "overall_p95_us,overall_p99_us,clean_timeouts,typo_timeouts\n";
  bool success = true;
  for (std::string_view id :
       {"dubeolsik", "sebeolsik-390", "sebeolsik-final"}) {
    for (double margin :
         {0.0, 1.0, CorrectorOptions::kDefaultOriginalMarginBits, 3.0}) {
      if (!Evaluate(vocabulary, held_out, id, margin)) success = false;
    }
  }
  return success ? 0 : 1;
}

}  // namespace mozc::ko_typo

int main(int argc, char** argv) {
  return mozc::ko_typo::RunEvaluation(argc, argv);
}
