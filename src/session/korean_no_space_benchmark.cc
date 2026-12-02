// Copyright 2026, mozc-ko contributors.
// SPDX-License-Identifier: BSD-3-Clause

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdint>
#include <iostream>
#include <ratio>
#include <string>
#include <utility>
#include <vector>

#include "session/korean_session.h"

int main() {
  using mozc::KoreanSession;
  using Key = KoreanSession::Key;
  using Clock = std::chrono::steady_clock;
  constexpr std::array<uint8_t, 26> kLetterScans = {
      0x1e, 0x30, 0x2e, 0x20, 0x12, 0x21, 0x22, 0x23, 0x17,
      0x24, 0x25, 0x26, 0x32, 0x31, 0x18, 0x19, 0x10, 0x13,
      0x1f, 0x14, 0x16, 0x2f, 0x11, 0x2d, 0x15, 0x2c,
  };
  std::vector<double> elapsed;
  std::string keys;
  while (std::getline(std::cin, keys)) {
    KoreanSession session(mozc::KoreanLayout::kDubeolsik);
    session.SetNoSpaceMode(true);
    std::string committed;
    for (char letter : keys) {
      const bool shift = letter >= 'A' && letter <= 'Z';
      const int index = letter - (shift ? 'A' : 'a');
      if (index < 0 || index >= static_cast<int>(kLetterScans.size())) return 1;
      const Key key{.kind = Key::Kind::kPhysical,
                    .scan_code = kLetterScans[index],
                    .shift = shift};
      const auto start = Clock::now();
      if (!session.NeedsKey(key, true)) return 1;
      // Match the TSF edit transaction: compute the next state on a snapshot.
      KoreanSession next = session;
      auto output = next.SendKey(key, true);
      if (!output.consumed) return 1;
      session = std::move(next);
      elapsed.push_back(
          std::chrono::duration<double, std::micro>(Clock::now() - start)
              .count());
      committed += output.commit;
    }
    std::cout << committed << '\t' << session.Preedit() << '\n';
  }
  if (elapsed.empty()) return 1;
  std::ranges::sort(elapsed);
  std::cerr << elapsed.size() << " key events, session p95 "
            << elapsed[(95 * elapsed.size() - 1) / 100] << " us\n";
}
