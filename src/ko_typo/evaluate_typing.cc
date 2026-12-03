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
#include <map>
#include <memory>
#include <set>
#include <sstream>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "hangul/engine.h"
#include "hangul/keycode.h"
#include "hangul/layout.h"
#include "ko_typo/corrector.h"
#include "ko_typo/replay.h"
#include "rules_cc/cc/runfiles/runfiles.h"

namespace mozc::ko_typo {
namespace {

using Clock = std::chrono::steady_clock;
using Keys = std::vector<hangul::KeyStroke>;
using rules_cc::cc::runfiles::Runfiles;
constexpr size_t kCasesPerFamily = 250;
constexpr std::array<std::string_view, 5> kFamilies{
    "missed-shift", "boundary-omission", "boundary-transpose",
    "cross-hand-transpose", "adjacent"};
using GroupSize = std::pair<std::string_view, size_t>;
constexpr std::array<GroupSize, 9> kCleanGroupSizes{{
    {"clean:held-out", 3477},
    {"clean:names", 26},
    {"clean:places", 21},
    {"clean:honorifics", 23},
    {"clean:dialect", 26},
    {"clean:chat", 26},
    {"clean:jamo", 25},
    {"clean:mixed", 31},
    {"clean:punctuation", 20},
}};

using PoolRow = std::array<std::string, 4>;

PoolRow MakePoolRow(std::string_view family, std::string_view intended,
                    std::string_view clean, std::string_view noisy) {
  return {std::string(family), std::string(intended), std::string(clean),
          std::string(noisy)};
}

template <size_t N>
bool Split(std::string_view line, std::array<std::string_view, N>& fields) {
  for (size_t i = 0; i < N; ++i) {
    const size_t tab = line.find('\t');
    if ((tab == line.npos) != (i + 1 == N)) return false;
    fields[i] = line.substr(0, tab);
    if (fields[i].empty()) return false;
    if (tab != line.npos) line.remove_prefix(tab + 1);
  }
  return true;
}

Keys DecodeKeys(std::string_view ascii) {
  Keys keys;
  if (ascii.size() > Corrector::kMaxStrokes) return keys;
  for (unsigned char c : ascii) {
    const auto key = hangul::FromUsChar(c);
    if (!key) return {};
    keys.push_back(*key);
  }
  return keys;
}

struct Case {
  std::string group;
  std::string intended;
  std::string typed;
  Keys keys;
};

bool Materialize(std::istream& pool, const char* path, hangul::Engine& engine) {
  std::set<std::string> intended_words;
  std::map<std::string_view, size_t> counts;
  // Write only after all family quotas are satisfied.
  std::ostringstream rows;
  for (std::string line; std::getline(pool, line);) {
    std::array<std::string_view, 4> fields;
    if (!Split(line, fields)) return false;
    const auto [family, intended, clean, noisy] = fields;
    if (family.starts_with("clean:")) continue;
    const auto name = std::ranges::find(kFamilies, family);
    if (name == kFamilies.end()) return false;
    if (counts[*name] == kCasesPerFamily ||
        intended_words.contains(std::string(intended))) {
      continue;
    }
    if (internal::Replay(engine, DecodeKeys(clean)) != intended) return false;
    const auto typed = internal::Replay(engine, DecodeKeys(noisy));
    if (!typed || typed->empty() || *typed == intended) continue;
    ++counts[*name];
    intended_words.emplace(intended);
    rows << family << '\t' << intended << '\t' << *typed << '\t' << clean
         << '\t' << noisy << '\n';
  }
  for (auto family : kFamilies) {
    if (counts[family] != kCasesPerFamily) {
      std::cerr << family << " produced only " << counts[family] << " cases\n";
      return false;
    }
  }
  std::ofstream out(path, std::ios::binary);
  out << "# CC0-1.0. See NOTICE.\n"
         "# family\tintended\ttyped\tintended_keys\ttyped_keys\n"
      << rows.str();
  return out.good();
}

bool ReadCases(std::istream& pool, std::istream& typos, hangul::Engine& engine,
               std::vector<Case>& cases) {
  std::set<PoolRow> allowed_typos;
  std::set<std::string> clean_words;
  std::map<std::string_view, size_t> clean_counts;
  for (std::string line; std::getline(pool, line);) {
    std::array<std::string_view, 4> fields;
    if (!Split(line, fields)) return false;
    const auto [group, word, clean, noisy] = fields;
    if (!group.starts_with("clean:")) {
      if (std::ranges::find(kFamilies, group) == kFamilies.end()) return false;
      allowed_typos.emplace(MakePoolRow(group, word, clean, noisy));
      continue;
    }
    const auto expected =
        std::ranges::find(kCleanGroupSizes, group, &GroupSize::first);
    Keys keys = DecodeKeys(clean);
    if (expected == kCleanGroupSizes.end() || noisy != clean ||
        internal::Replay(engine, keys) != word ||
        !clean_words.emplace(word).second) {
      std::cerr << "Invalid or duplicate clean control: " << line << '\n';
      return false;
    }
    ++clean_counts[expected->first];
    cases.push_back({std::string(group), std::string(word), std::string(word),
                     std::move(keys)});
  }
  for (const auto& [group, expected] : kCleanGroupSizes) {
    if (clean_counts[group] != expected) {
      std::cerr << group << " has " << clean_counts[group]
                << " cases, expected " << expected << '\n';
      return false;
    }
  }
  std::map<std::string_view, size_t> counts;
  std::set<std::string> intended_words;
  for (std::string line; std::getline(typos, line);) {
    if (line.starts_with('#')) continue;
    std::array<std::string_view, 5> fields;
    if (!Split(line, fields)) return false;
    const auto [family, intended, typed, clean, noisy] = fields;
    const auto name = std::ranges::find(kFamilies, family);
    Keys keys = DecodeKeys(noisy);
    if (name == kFamilies.end() || intended == typed || clean == noisy ||
        !allowed_typos.contains(MakePoolRow(family, intended, clean, noisy)) ||
        internal::Replay(engine, DecodeKeys(clean)) != intended ||
        internal::Replay(engine, keys) != typed ||
        !intended_words.emplace(intended).second) {
      std::cerr << "Invalid or duplicate typo: " << line << '\n';
      return false;
    }
    ++counts[*name];
    cases.push_back({std::string(family), std::string(intended),
                     std::string(typed), std::move(keys)});
  }
  return std::ranges::all_of(kFamilies, [&](auto family) {
    return counts[family] == kCasesPerFamily;
  });
}

struct Stats {
  size_t expected_in_vocab = 0;
  size_t typed_in_vocab = 0;
  size_t proposed = 0;
  size_t top1 = 0;
  size_t topk = 0;
  size_t timeouts = 0;
  std::vector<double> times;
};

void Record(Stats& stats, const Case& sample, const Vocabulary& vocabulary,
            const SearchResult& result, double us) {
  stats.expected_in_vocab += vocabulary.Frequency(sample.intended) > 0;
  stats.typed_in_vocab += vocabulary.Frequency(sample.typed) > 0;
  stats.proposed += !result.candidates.empty();
  stats.top1 += !result.candidates.empty() &&
                result.candidates.front().word == sample.intended;
  stats.topk += std::ranges::any_of(result.candidates, [&](const Candidate& c) {
    return c.word == sample.intended;
  });
  stats.timeouts += result.timed_out;
  stats.times.push_back(us);
}

double Percent(size_t n, size_t d) { return d ? 100.0 * n / d : 0; }

void Evaluate(const std::shared_ptr<const hangul::CompiledLayout>& layout,
              const std::shared_ptr<const Vocabulary>& vocabulary,
              const std::vector<Case>& cases, double margin, bool touch_costs,
              bool live) {
  constexpr size_t kStandaloneLimit = 3;
  constexpr size_t kLiveLimit = 2;
  const Corrector corrector(
      layout, vocabulary, hangul::Options(),
      {.original_margin_bits = margin, .use_touch_typing_costs = touch_costs});
  const auto warm = DecodeKeys("gksrm");
  for (int i = 0; i < 100; ++i) corrector.Search(warm);

  std::map<std::string_view, Stats> stats;
  for (const Case& sample : cases) {
    const auto start = Clock::now();
    auto result =
        live ? corrector.SearchUnknown(sample.keys, sample.typed,
                                       start + std::chrono::microseconds(1125),
                                       kLiveLimit)
             : corrector.Search(sample.keys, kStandaloneLimit);
    const double us =
        std::chrono::duration<double, std::micro>(Clock::now() - start).count();
    Record(stats[sample.group], sample, *vocabulary, result, us);
    Record(stats[sample.group.starts_with("clean:") ? "clean:all" : "typo:all"],
           sample, *vocabulary, result, us);
  }
  for (auto& [group, s] : stats) {
    const bool clean = group.starts_with("clean:");
    const size_t n = s.times.size();
    std::ranges::sort(s.times);
    std::cout << (touch_costs ? "touch" : "flat") << ','
              << (live ? "live" : "standalone") << ',' << margin << ',' << group
              << ',' << n << ',' << s.expected_in_vocab << ','
              << s.typed_in_vocab << ',' << s.proposed << ',' << s.top1 << ','
              << s.topk << ',' << s.timeouts << ',';
    if (clean) {
      std::cout << ",,," << Percent(s.proposed, n);
    } else {
      std::cout << Percent(s.top1, s.proposed) << ',' << Percent(s.top1, n)
                << ',' << Percent(s.topk, n) << ',';
    }
    std::cout << ',' << s.times[static_cast<size_t>(std::ceil(n * .95)) - 1]
              << ',' << s.times[static_cast<size_t>(std::ceil(n * .99)) - 1]
              << '\n';
  }
}

int Run(int argc, char** argv) {
  std::string error;
  std::unique_ptr<Runfiles> runfiles(Runfiles::Create(argv[0], &error));
  const bool generate = argc == 6 && std::string_view(argv[4]) == "--generate";
  const bool validate = argc == 5 && std::string_view(argv[4]) == "--validate";
  if ((argc != 4 && !generate && !validate) || !runfiles) {
    std::cerr << "Run with Bazel-provided data paths [--generate OUTPUT | "
                 "--validate]. "
              << error << '\n';
    return 1;
  }
  const auto layout = hangul::LoadBuiltinLayout("dubeolsik");
  if (!layout.ok()) {
    std::cerr << layout.status() << '\n';
    return 1;
  }
  hangul::Engine engine(*layout);
  std::ifstream pool(runfiles->Rlocation(argv[2]), std::ios::binary);
  if (generate) return Materialize(pool, argv[5], engine) ? 0 : 1;

  std::ifstream model(runfiles->Rlocation(argv[1]), std::ios::binary);
  std::ostringstream contents;
  contents << model.rdbuf();
  const auto vocabulary = Vocabulary::FromTsv(contents.str());
  std::ifstream typos(runfiles->Rlocation(argv[3]), std::ios::binary);
  std::vector<Case> cases;
  if (!vocabulary || !ReadCases(pool, typos, engine, cases)) {
    std::cerr << "Could not validate evaluation data.\n";
    return 1;
  }
  if (validate) return 0;
  std::cout
      << std::fixed << std::setprecision(3)
      << "costs,policy,margin_bits,group,n,intended_in_vocab,"
         "typed_in_vocab,proposed,top1,topk,timeouts,top1_precision_pct,"
         "top1_recall_pct,topk_recall_pct,false_proposal_pct,p95_us,p99_us\n";
  for (const bool live : {false, true}) {
    for (double margin : {0.0, 1.0, 2.25, 3.0, 4.0, 5.0}) {
      for (const bool touch : {false, true}) {
        Evaluate(*layout, vocabulary, cases, margin, touch, live);
      }
    }
  }
  return 0;
}

}  // namespace
}  // namespace mozc::ko_typo

int main(int argc, char** argv) { return mozc::ko_typo::Run(argc, argv); }
