// Copyright 2026, the mozc-ko Authors.
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#include <chrono>
#include <fstream>
#include <iostream>
#include <iterator>
#include <string>

#include "ko_morph/segmenter.h"

int main(int argc, char** argv) {
  if (argc != 2) {
    std::cerr << "Usage: segmenter_eval MODEL < EOJEOLS\n";
    return 2;
  }
  std::ifstream file(argv[1], std::ios::binary);
  const std::string data((std::istreambuf_iterator<char>(file)),
                         std::istreambuf_iterator<char>());
  const auto model = mozc::ko_morph::Segmenter::Load(data);
  if (!model) {
    std::cerr << "Invalid model\n";
    return 2;
  }
  using Clock = std::chrono::steady_clock;
  for (std::string word; std::getline(std::cin, word);) {
    const auto start = Clock::now();
    const auto analysis = model->Analyze(word);
    const auto elapsed = std::chrono::duration_cast<std::chrono::nanoseconds>(
        Clock::now() - start);
    std::cout << elapsed.count();
    for (const auto& part : analysis.morphemes) {
      std::cout << '\t' << part.begin << '\t' << part.end << '\t'
                << mozc::ko_morph::PosName(part.pos) << '\t' << part.hanja_noun
                << '\t' << part.lemma;
    }
    std::cout << '\n';
  }
}
