// Copyright 2026, mozc-ko contributors.
// SPDX-License-Identifier: BSD-3-Clause

#include "session/korean_suggestions.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <sstream>
#include <thread>

#ifdef _WIN32
#include <windows.h>
#endif
#include <utility>

#include "base/embedded_file.h"
#include "base/system_util.h"
#include "hangul/jamo.h"
#include "ko_predict/predictor.h"
#include "ko_rewriter/date_time.h"
#include "ko_rewriter/emoji.h"
#include "ko_rewriter/mode_repair.h"
#include "ko_rewriter/number.h"
#include "ko_spacing/spacing.h"
#include "ko_typo/corrector.h"
#include "session/korean_user_dictionary.h"

namespace mozc {
namespace {

#include "session/korean_prediction_model.inc"
#include "session/korean_typo_vocabulary.inc"

using ko_predict::FieldMode;
using Query = KoreanSuggestionModel::Query;

constexpr size_t kMaxRows = 9;
constexpr size_t kMaxWordBytes = 3 * ko_spacing::kMaxSyllables;

struct PredictionState {
  std::mutex mutex;
  std::atomic<uint64_t> history_generation{0};
  std::atomic<uint64_t> dirty_version{0};
  std::atomic<bool> save_scheduled{false};
  bool history_loaded = false;
  std::unique_ptr<ko_predict::Predictor> predictor =
      ko_predict::Predictor::FromModelView(LoadEmbeddedFile(kPredictionModel));
};

PredictionState& Prediction() {
  static auto* state = new PredictionState;
  return *state;
}

std::filesystem::path PredictionHistoryPath() {
  return std::filesystem::path(SystemUtil::GetUserProfileDirectory()) /
         "korean-prediction-history.bin";
}

void EnsurePredictionHistoryLoaded(PredictionState& state) {
  if (state.history_loaded || !state.predictor) return;
  state.history_loaded = true;
  std::ifstream input(PredictionHistoryPath(), std::ios::binary);
  if (input) {
    state.predictor->LoadHistory(input, std::time(nullptr));
  }
}

void WritePredictionHistory(const std::filesystem::path& path,
                            const std::string& bytes) {
  std::error_code error;
  std::filesystem::create_directories(path.parent_path(), error);
  const std::filesystem::path temporary = path.string() + ".tmp";
  {
    std::ofstream output(temporary, std::ios::binary | std::ios::trunc);
    output.write(bytes.data(), bytes.size());
    if (!output) return;
  }
  std::filesystem::rename(temporary, path, error);
  if (error) {
    error.clear();
    std::filesystem::remove(path, error);
    error.clear();
    std::filesystem::rename(temporary, path, error);
  }
}

void SchedulePredictionHistorySave();

void RunPredictionHistorySave(PredictionState& state) {
  std::string bytes;
  const uint64_t version = state.dirty_version.load();
  ko_predict::Predictor::HistorySnapshot snapshot;
  bool have_snapshot = false;
  {
    std::lock_guard lock(state.mutex);
    if (state.predictor) {
      snapshot = state.predictor->SnapshotHistory();
      have_snapshot = true;
    }
  }
  if (have_snapshot) {
    std::ostringstream saved(std::ios::binary);
    if (ko_predict::Predictor::SaveHistorySnapshot(
            snapshot, saved, std::time(nullptr))) {
      bytes = saved.str();
    }
  }
  if (!bytes.empty()) WritePredictionHistory(PredictionHistoryPath(), bytes);
  state.save_scheduled = false;
  if (state.dirty_version.load() != version) {
    SchedulePredictionHistorySave();
  }
}

#ifdef _WIN32
struct PredictionHistoryWork {
  PredictionState* state;
  HMODULE module;
};

void CALLBACK RunPredictionHistorySaveCallback(PTP_CALLBACK_INSTANCE instance,
                                               void* work) {
  std::unique_ptr<PredictionHistoryWork> args(
      static_cast<PredictionHistoryWork*>(work));
  ::FreeLibraryWhenCallbackReturns(instance, args->module);
  RunPredictionHistorySave(*args->state);
}
#endif

void SchedulePredictionHistorySave() {
  auto& state = Prediction();
  bool expected = false;
  if (!state.save_scheduled.compare_exchange_strong(expected, true)) return;
#ifdef _WIN32
  HMODULE module = nullptr;
  if (::GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS,
                           reinterpret_cast<LPCWSTR>(
                               &RunPredictionHistorySaveCallback),
                           &module)) {
    auto args = std::make_unique<PredictionHistoryWork>(
        PredictionHistoryWork{&state, module});
    if (::TrySubmitThreadpoolCallback(&RunPredictionHistorySaveCallback,
                                      args.get(), nullptr)) {
      args.release();
      return;
    }
    ::FreeLibrary(module);
  }
  state.save_scheduled = false;
#else
  try {
    std::thread([&state] { RunPredictionHistorySave(state); }).detach();
  } catch (...) {
    state.save_scheduled = false;
  }
#endif
}

void MarkPredictionHistoryDirty() {
  ++Prediction().dirty_version;
  SchedulePredictionHistorySave();
}

size_t HangulSyllableCount(std::string_view word) {
  const auto decoded = hangul::DecodeUtf8(word);
  return decoded ? std::ranges::count_if(
                       *decoded,
                       [](char32_t c) {
                         return hangul::DecomposeSyllable(c).has_value();
                       })
                 : 0;
}

void AddSpacing(std::string_view text,
                std::span<const std::string> joined_terms,
                std::vector<KoreanSuggestion>& rows) {
  // Wait for six syllables to accumulate before trying the spacing model.
  // The model also protects mixed-script tokens.
  if (text.size() < 18 || HangulSyllableCount(text) < 6) {
    return;
  }
  std::vector<size_t> joins;
  for (const std::string& term : joined_terms) {
    if (term.size() < 6 || HangulSyllableCount(term) * 3 != term.size()) {
      continue;
    }
    for (size_t pos = text.find(term); pos != text.npos;
         pos = text.find(term, pos + 3)) {
      for (size_t i = 3; i < term.size(); i += 3) {
        joins.push_back(pos + i);
      }
    }
  }
  std::ranges::sort(joins);
  joins.erase(std::unique(joins.begin(), joins.end()), joins.end());
  const auto boundaries =
      ko_spacing::SuggestBoundaries(text, {.fixed_joins = joins});
  if (!boundaries || boundaries->empty()) {
    return;
  }
  std::string spaced(text);
  for (auto it = boundaries->rbegin(); it != boundaries->rend(); ++it) {
    spaced.insert(it->byte_offset, 1, ' ');
  }
  rows.push_back({std::move(spaced), "띄어쓰기"});
}

std::vector<std::string> RelativeDateCandidates(std::string_view text) {
  if (text != "어제" && text != "오늘" && text != "내일" && text != "지금") {
    return {};
  }
  const std::time_t now = std::time(nullptr);
  std::tm local{};
#ifdef _WIN32
  if (localtime_s(&local, &now) != 0) {
#else
  if (localtime_r(&now, &local) == nullptr) {
#endif
    return {};
  }
  return ko_rewriter::RelativeDateTimeCandidates(
      text, {local.tm_year + 1900, local.tm_mon + 1, local.tm_mday},
      {local.tm_hour, local.tm_min});
}

bool IsEmojiVariant(std::string_view emoji) {
  const auto codepoints = hangul::DecodeUtf8(emoji);
  return codepoints && std::ranges::any_of(*codepoints, [](char32_t c) {
           return c == 0x200d || (c >= 0x1f3fb && c <= 0x1f3ff);
         });
}

struct CorrectorCacheEntry {
  std::shared_ptr<const hangul::CompiledLayout> layout;
  ko_typo::KeyboardGeometry keyboard;
  std::shared_ptr<const ko_typo::Corrector> corrector;
};

std::shared_ptr<const ko_typo::Corrector> CachedCorrector(
    std::shared_ptr<const hangul::CompiledLayout> layout,
    ko_typo::KeyboardGeometry keyboard) {
  static const auto vocabulary =
      ko_typo::Vocabulary::FromTsv(LoadEmbeddedFile(kTypoVocabulary));
  if (!vocabulary || !layout) {
    return nullptr;
  }
  static std::mutex cache_mutex;
  static std::vector<CorrectorCacheEntry> cache;
  // Retain warm built-in correctors across sessions, with bounded retention
  // if callers supply dynamically compiled layouts.
  constexpr size_t kMaxCachedCorrectors = 32;
  {
    std::lock_guard lock(cache_mutex);
    for (const auto& entry : cache) {
      if (entry.keyboard == keyboard && entry.layout == layout) {
        return entry.corrector;
      }
    }
  }
  auto built = std::make_shared<ko_typo::Corrector>(
      layout, vocabulary, hangul::Options(),
      ko_typo::CorrectorOptions{.keyboard = keyboard,
                                .original_margin_bits = 3.0});
  std::lock_guard lock(cache_mutex);
  for (const auto& entry : cache) {
    if (entry.keyboard == keyboard && entry.layout == layout) {
      return entry.corrector;
    }
  }
  if (cache.size() == kMaxCachedCorrectors) {
    cache.erase(cache.begin());
  }
  cache.push_back({layout, keyboard, built});
  return built;
}

}  // namespace

struct KoreanSuggestionModel::Impl {
  Impl(std::shared_ptr<const hangul::CompiledLayout> layout,
       const KoreanSuggestionOptions& options) {
    if (options.completion || options.next_word || options.learning) {
      auto& state = Prediction();
      std::lock_guard lock(state.mutex);
      EnsurePredictionHistoryLoaded(state);
    }
    if (options.typo) {
      corrector = CachedCorrector(std::move(layout), options.keyboard);
    }
    if (options.repair) {
      static const bool prepared = [] {
        ko_rewriter::PrepareModeRepair();
        return true;
      }();
      (void)prepared;
    }
    if (options.spacing) {
      static const bool warmed = [] {
        ko_spacing::SuggestBoundaries("한국어띄어쓰기");
        return true;
      }();
      (void)warmed;
    }
  }
  std::shared_ptr<const ko_typo::Corrector> corrector;
};

KoreanSuggestionModel::KoreanSuggestionModel(
    std::shared_ptr<const hangul::CompiledLayout> layout,
    KoreanSuggestionOptions options)
    : options_(std::move(options)),
      impl_(std::make_unique<Impl>(std::move(layout), options_)) {}

KoreanSuggestionModel::~KoreanSuggestionModel() = default;

std::vector<KoreanSuggestion> KoreanSuggestionModel::Suggest(
    Query query, std::string_view text,
    std::span<const hangul::KeyStroke> strokes,
    const KoreanCompositionState* composition) const {
  const auto start = options_.now();
  const auto deadline = start + options_.budget;
  const auto expired = [&] { return options_.now() >= deadline; };
  if (text.size() > kMaxWordBytes || expired()) {
    return {};
  }
  std::vector<KoreanSuggestion> rows;
  // Reserve time and up to two rows for corrections before consulting the
  // other sources. Display completions first and deduplicate replacements.
  std::vector<ko_typo::Candidate> corrections;
  if (query == Query::kWord && impl_->corrector && !strokes.empty()) {
    const auto typo_deadline = start + options_.budget * 3 / 4;
    corrections =
        impl_->corrector->SearchUnknown(strokes, text, typo_deadline, 2,
                                        options_.now)
            .candidates;
  }
  const size_t limit = kMaxRows - corrections.size();
  const auto add = [&](std::string word, std::string_view annotation,
                       bool completion = false) {
    if (rows.size() < limit && !expired() && word != text &&
        std::ranges::find(rows, word, &KoreanSuggestion::text) == rows.end()) {
      rows.push_back({std::move(word), std::string(annotation), completion});
    }
  };
  const auto add_words = [&](std::vector<std::string> words,
                             std::string_view annotation) {
    for (auto& word : words) {
      add(std::move(word), annotation);
    }
  };
  if ((query == Query::kWord && options_.completion) ||
      (query == Query::kAfterSpace && options_.next_word)) {
    if (options_.user_dictionary && !expired()) {
      using Match = KoreanUserDictionary::Match;
      const bool completion = query == Query::kWord;
      const auto match = completion ? Match::kPrefix : Match::kNextWord;
      for (auto& item : options_.user_dictionary->Lookup(match, text, limit)) {
        rows.push_back(
            {std::move(item.text),
             item.comment.empty() ? "사용자 사전" : std::move(item.comment),
             completion, true});
      }
    }
    auto& state = Prediction();
    std::unique_lock lock(state.mutex, std::try_to_lock);
    if (lock && state.predictor) {
      const auto mode =
          options_.learning ? FieldMode::kPersonalized : FieldMode::kStandard;
      const auto now = std::time(nullptr);
      if (query == Query::kAfterSpace) {
        for (auto& word : state.predictor->NextAfterSpace(text, mode, now)) {
          if (rows.size() >= limit || expired()) break;
          if (std::ranges::find(rows, word, &KoreanSuggestion::text) ==
              rows.end()) {
            rows.push_back({std::move(word), "다음 단어"});
          }
        }
      } else {
        const auto words =
            composition
                ? state.predictor->CompleteComposition(
                      composition->committed, composition->initial,
                      composition->medial, composition->final, mode, now)
                : state.predictor->Complete(text, mode, now);
        for (auto& word : words) {
          add(std::move(word), "완성", /*completion=*/true);
        }
      }
    }
  }
  switch (query) {
    case Query::kAfterSpace:
      break;
    case Query::kRepair:
      if (options_.repair && !text.empty() &&
          std::ranges::all_of(text, [](char c) {
            return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z');
          })) {
        add(ko_rewriter::QwertyToHangul(text), "영문 입력 복구");
      }
      break;
    case Query::kNumberOrDate:
      if (options_.date && !expired()) {
        add_words(ko_rewriter::DateTimeCandidates(text), "날짜·시간");
      }
      if (options_.number && !expired()) {
        if (auto number = ko_rewriter::ReadSinoNumber(text)) {
          add(std::move(*number), "한자어 수");
        }
        if (auto number = ko_rewriter::ReadNativeNumber(text)) {
          add(std::move(*number), "고유어 수");
        }
        if (auto won = ko_rewriter::FormatWon(text)) {
          add(std::move(won->with_suffix), "원");
          add(std::move(won->reading), "원");
        }
      }
      break;
    case Query::kWord:
      if (options_.date && !expired()) {
        add_words(RelativeDateCandidates(text), "날짜·시간");
      }
      if (options_.spacing && !expired() && rows.size() < limit) {
        const size_t before_spacing = rows.size();
        AddSpacing(text, options_.joined_terms, rows);
        if (expired()) {
          rows.resize(before_spacing);
        }
      }
      if (options_.emoji && !expired() && rows.size() < limit) {
        const auto emoji = ko_rewriter::LookupEmoji(text);
        const size_t emoji_limit = std::min(limit, rows.size() + 3);
        // Give different meanings room before filling rows with variants of
        // the same emoji.
        for (const bool include_variants : {false, true}) {
          for (const auto& candidate : emoji) {
            if (rows.size() == emoji_limit || expired()) {
              break;
            }
            if (IsEmojiVariant(candidate.value) == include_variants) {
              add(std::string(candidate.value), candidate.name);
            }
          }
        }
      }
      break;
  }
  for (auto& row : corrections) {
    if (std::ranges::find(rows, row.word, &KoreanSuggestion::text) ==
        rows.end()) {
      rows.push_back({std::move(row.word), "오타 수정"});
    }
  }
  return rows;
}

void KoreanSuggestionModel::Learn(const Learning& learning) const {
  if (!options_.learning) {
    return;
  }
  auto& state = Prediction();
  std::lock_guard lock(state.mutex);
  if (!state.predictor) {
    return;
  }
  if (learning.history_generation &&
      *learning.history_generation != state.history_generation.load()) {
    return;
  }
  const auto now = std::time(nullptr);
  bool learned = false;
  if (learning.accepted_completion) {
    state.predictor->LearnCompletion(learning.word, FieldMode::kPersonalized,
                                     now);
    learned = true;
  }
  if (!learning.previous.empty()) {
    state.predictor->LearnPair(learning.previous, learning.word,
                               FieldMode::kPersonalized, now);
    learned = true;
  }
  if (learned) MarkPredictionHistoryDirty();
}

void KoreanSuggestionModel::LearnBoundary(uint64_t key, bool space) const {
  if (!options_.learning) return;
  auto& state = Prediction();
  std::lock_guard lock(state.mutex);
  if (!state.predictor) return;
  state.predictor->LearnBoundary(key, space, FieldMode::kPersonalized,
                                 std::time(nullptr));
  MarkPredictionHistoryDirty();
}

std::optional<bool> KoreanSuggestionModel::BoundaryPreference(
    uint64_t key) const {
  if (!options_.learning) return std::nullopt;
  auto& state = Prediction();
  std::lock_guard lock(state.mutex);
  if (!state.predictor) return std::nullopt;
  return state.predictor->BoundaryPreference(key, FieldMode::kPersonalized,
                                             std::time(nullptr));
}

bool KoreanSuggestionModel::ClearHistory() {
  auto& state = Prediction();
  std::unique_lock lock(state.mutex, std::try_to_lock);
  if (!lock) {
    return false;
  }
  if (state.predictor) {
    state.predictor->ClearHistory();
  }
  ++state.history_generation;
  MarkPredictionHistoryDirty();
  return true;
}

uint64_t KoreanSuggestionModel::HistoryGeneration() {
  return Prediction().history_generation.load();
}

bool KoreanSuggestionModel::WaitForHistorySaveForTest() {
  auto& state = Prediction();
  const auto deadline =
      std::chrono::steady_clock::now() + std::chrono::seconds(2);
  while (state.save_scheduled.load()) {
    if (std::chrono::steady_clock::now() >= deadline) return false;
    std::this_thread::sleep_for(std::chrono::milliseconds(1));
  }
  return true;
}

}  // namespace mozc
