#include <iostream>
#include <memory>
#include <string>

#include "benchmark/benchmark.h"
#include "hanja/data_file.h"
#include "hanja/dictionary.h"
#include "rules_cc/cc/runfiles/runfiles.h"

namespace mozc::hanja {

int RunBenchmark(int argc, char** argv) {
  using rules_cc::cc::runfiles::Runfiles;
  const std::unique_ptr<Runfiles> runfiles(Runfiles::Create(argv[0]));
  if (!runfiles || argc < 3) {
    std::cerr << "Expected two table runfile paths\n";
    return 1;
  }
  const std::string hanja_data = ReadDataFile(*runfiles, argv[1]);
  const std::string symbol_data = ReadDataFile(*runfiles, argv[2]);
  argv[2] = argv[0];
  argv += 2;
  argc -= 2;
  benchmark::Initialize(&argc, argv);
  if (benchmark::ReportUnrecognizedArguments(argc, argv)) {
    return 1;
  }
  const auto dictionary = Dictionary::Open(hanja_data);
  const auto symbols = SymbolTable::Open(symbol_data);
  if (!dictionary || !symbols) {
    std::cerr << "Could not open generated table data\n";
    return 1;
  }
  benchmark::AddCustomContext("hanja_bytes", std::to_string(hanja_data.size()));
  benchmark::AddCustomContext("symbol_bytes",
                              std::to_string(symbol_data.size()));

  benchmark::RegisterBenchmark("Hanja/Open", [&](benchmark::State& state) {
    for (auto _ : state) {
      benchmark::DoNotOptimize(Dictionary::Open(hanja_data));
    }
  })->Unit(benchmark::kMillisecond);
  benchmark::RegisterBenchmark("Hanja/Exact", [&](benchmark::State& state) {
    for (auto _ : state) {
      const auto matches = dictionary->LookupExact("학교");
      benchmark::DoNotOptimize(matches.data());
    }
  });
  benchmark::RegisterBenchmark("Hanja/Prefix32", [&](benchmark::State& state) {
    for (auto _ : state) {
      const auto matches = dictionary->LookupPrefix("한국", 32);
      benchmark::DoNotOptimize(matches.data());
    }
  });
  benchmark::RegisterBenchmark(
      "Hanja/WordInitial", [&](benchmark::State& state) {
        for (auto _ : state) {
          const auto matches =
              dictionary->LookupExact("여", ReadingContext::kWordInitial);
          benchmark::DoNotOptimize(matches.data());
        }
      });
  benchmark::RegisterBenchmark(
      "Hanja/Annotation", [&](benchmark::State& state) {
        for (auto _ : state) {
          const auto matches = dictionary->LookupAnnotations("學");
          benchmark::DoNotOptimize(matches.data());
        }
      });
  benchmark::RegisterBenchmark("Symbols/Consonant",
                               [&](benchmark::State& state) {
                                 for (auto _ : state) {
                                   const auto matches = symbols->Lookup("ㅁ");
                                   benchmark::DoNotOptimize(matches.data());
                                 }
                               });

  benchmark::RunSpecifiedBenchmarks();
  benchmark::Shutdown();
  return 0;
}

}  // namespace mozc::hanja

int main(int argc, char** argv) {
  return mozc::hanja::RunBenchmark(argc, argv);
}
