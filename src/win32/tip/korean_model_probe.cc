// Copyright 2026, mozc-ko contributors.
// SPDX-License-Identifier: BSD-3-Clause

#include <windows.h>

#include <psapi.h>

#include <chrono>
#include <cstddef>
#include <iostream>
#include <string>
#include <string_view>

#include "base/mmap.h"
#include "hanja/dictionary.h"
#include "ko_morph/segmenter.h"
#include "ko_predict/predictor.h"
#include "ko_spacing/spacing.h"

namespace {

using Clock = std::chrono::steady_clock;

double MillisSince(Clock::time_point start) {
  return std::chrono::duration<double, std::milli>(Clock::now() - start)
      .count();
}

bool GetMemory(PROCESS_MEMORY_COUNTERS_EX& memory) {
  return ::K32GetProcessMemoryInfo(
      ::GetCurrentProcess(),
      reinterpret_cast<PROCESS_MEMORY_COUNTERS*>(&memory), sizeof(memory));
}

template <typename Table>
bool MeasureTable(std::string_view name, std::string_view path) {
  const auto map_start = Clock::now();
  const auto data = mozc::Mmap::Map(path);
  const double map_ms = MillisSince(map_start);
  if (!data.ok()) {
    std::cerr << name << ": " << data.status() << '\n';
    return false;
  }
  const auto load_start = Clock::now();
  const auto table = Table::Open(data->string_view());
  const double validate_ms = MillisSince(load_start);
  std::cout << name << " bytes=" << data->string_view().size()
            << " map_ms=" << map_ms << " validate_ms=" << validate_ms << '\n';
  return table.has_value();
}

}  // namespace

int main(int argc, char** argv) {
  if (argc != 6 || (std::string_view(argv[1]) != "owned" &&
                    std::string_view(argv[1]) != "view")) {
    std::cerr << "usage: korean_model_probe owned|view hanja.bin symbols.bin "
                 "predictor.bin morph.bin\n";
    return 2;
  }
  const bool owned = std::string_view(argv[1]) == "owned";
  const auto prediction_model = mozc::Mmap::Map(argv[4]);
  const auto morphology_model = mozc::Mmap::Map(argv[5]);
  if (!prediction_model.ok() || !morphology_model.ok()) {
    std::cerr << prediction_model.status() << ' ' << morphology_model.status()
              << '\n';
    return 1;
  }
  PROCESS_MEMORY_COUNTERS_EX before{}, after{};
  if (!GetMemory(before)) return 1;
  const auto prediction_start = Clock::now();
  const auto predictor =
      owned ? mozc::ko_predict::Predictor::FromModel(
                  std::string(prediction_model->string_view()))
            : mozc::ko_predict::Predictor::FromModelView(
                  prediction_model->string_view());
  const double prediction_ms = MillisSince(prediction_start);
  if (!predictor || !GetMemory(after)) return 1;
  const auto delta = [](SIZE_T after, SIZE_T before) {
    return static_cast<double>(after) - static_cast<double>(before);
  };
  std::cout << "predictor bytes=" << prediction_model->string_view().size()
            << " owned=" << owned << " first_load_ms=" << prediction_ms
            << " working_delta_bytes="
            << delta(after.WorkingSetSize, before.WorkingSetSize)
            << " private_delta_bytes="
            << delta(after.PrivateUsage, before.PrivateUsage) << '\n';
  const auto spacing_start = Clock::now();
  const auto spaced = mozc::ko_spacing::SuggestBoundaries("한국어띄어쓰기");
  std::cout << "spacing first_use_ms=" << MillisSince(spacing_start) << '\n';
  const auto morphology_start = Clock::now();
  const auto segmenter =
      mozc::ko_morph::Segmenter::Load(morphology_model->string_view());
  std::cout << "morph bytes=" << morphology_model->string_view().size()
            << " first_load_ms=" << MillisSince(morphology_start) << '\n';
  if (!spaced || !segmenter ||
      !MeasureTable<mozc::hanja::Dictionary>("hanja", argv[2]) ||
      !MeasureTable<mozc::hanja::SymbolTable>("symbols", argv[3])) {
    return 1;
  }
  return 0;
}
