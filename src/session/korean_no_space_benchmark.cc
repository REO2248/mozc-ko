// Copyright 2026, mozc-ko contributors.
// SPDX-License-Identifier: BSD-3-Clause

#include <algorithm>
#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <iostream>
#include <ratio>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "session/korean_session.h"

namespace {

using mozc::KoreanSession;
using Key = KoreanSession::Key;
using Edit = Key::SpacingEdit;
using Clock = std::chrono::steady_clock;

constexpr std::array<uint8_t, 26> kLetterScans = {
    0x1e, 0x30, 0x2e, 0x20, 0x12, 0x21, 0x22, 0x23, 0x17,
    0x24, 0x25, 0x26, 0x32, 0x31, 0x18, 0x19, 0x10, 0x13,
    0x1f, 0x14, 0x16, 0x2f, 0x11, 0x2d, 0x15, 0x2c,
};

// Include a slot after the last character to represent a committed separator.
std::string Gaps(std::string_view text) {
  std::string gaps;
  for (unsigned char c : text) {
    if (c == ' ' && !gaps.empty()) {
      gaps.back() = '1';
    } else if ((c & 0xc0) != 0x80) {
      gaps.push_back('0');
    }
  }
  return gaps;
}

Key Arrow(bool left, bool resize = false) {
  return {.kind = Key::Kind::kBoundary,
          .shift = resize,
          .horizontal_arrow = true,
          .candidate_action = left ? Key::CandidateAction::kPrevious
                                   : Key::CandidateAction::kNext};
}

struct EditCounts {
  size_t navigation = 0;
  size_t edits = 0;
};

// Work from the leftmost error in the current editable tail. Every operation
// goes through the same session keys used by TSF, including caret navigation.
bool CorrectTail(KoreanSession& session, KoreanSession::Output& output,
                 std::string_view gold, EditCounts& counts) {
  for (size_t attempt = 0; attempt <= gold.size() * 2; ++attempt) {
    const auto actual = Gaps(output.preedit);
    if (actual.empty() || actual.size() - 1 != gold.size() ||
        !output.segmented_preedit)
      return false;
    const size_t mismatch =
        std::mismatch(gold.begin(), gold.end(), actual.begin()).first -
        gold.begin();
    if (mismatch == gold.size()) return true;
    const size_t gap = mismatch + 1;
    int focused = 0;
    int target = 0;
    size_t end = 0;
    const auto& display = *output.segmented_preedit;
    for (int i = 0, size = display.segment_size(); i < size; ++i) {
      const auto& segment = display.segment(i);
      if (segment.annotation() == mozc::commands::Preedit::Segment::HIGHLIGHT) {
        focused = i;
      }
      if (end < gap) {
        end += segment.value_length() - segment.value().ends_with(' ');
        target = i;
      }
    }
    while (focused != target) {
      const bool left = focused > target;
      output = session.SendKey(Arrow(left), true);
      focused += left ? -1 : 1;
      ++counts.navigation;
    }
    const bool adjacent_mismatch = mismatch + 1 < gold.size() &&
                                   gold[mismatch + 1] != actual[mismatch + 1];
    if (gold[mismatch] == '0') {
      output = session.SendKey(
          adjacent_mismatch && gold[mismatch + 1] == '1'
              ? Arrow(false, true)
              : Key{.kind = Key::Kind::kBoundary, .spacing_edit = Edit::kJoin},
          true);
    } else if (adjacent_mismatch && gold[mismatch + 1] == '0' &&
               end == gap + 1) {
      output = session.SendKey(Arrow(true, true), true);
    } else {
      for (size_t step = gap; step < end; ++step) {
        output = session.SendKey(
            {.kind = Key::Kind::kBoundary, .spacing_edit = Edit::kCaretLeft},
            true);
        ++counts.navigation;
      }
      output = session.SendKey(
          {.kind = Key::Kind::kBoundary, .spacing_edit = Edit::kSplit}, true);
    }
    ++counts.edits;
  }
  return false;
}

struct Replay {
  std::string committed;
  std::string preedit;
  std::string finalized;
  size_t rollovers = 0;
  size_t preview_changes = 0;
  EditCounts corrections;
};

bool Type(std::string_view keys, std::string_view gold,
          std::vector<double>* elapsed, Replay& replay) {
  KoreanSession session(mozc::KoreanLayout::kDubeolsik);
  session.SetNoSpaceMode(true);
  KoreanSession::Output output;
  std::string previous;
  size_t committed_chars = 0;
  for (size_t i = 0; i < keys.size(); ++i) {
    const char letter = keys[i];
    const bool shift = letter >= 'A' && letter <= 'Z';
    const int index = letter - (shift ? 'A' : 'a');
    if (index < 0 || index >= static_cast<int>(kLetterScans.size()))
      return false;
    const Key key{.kind = Key::Kind::kPhysical,
                  .scan_code = kLetterScans[index],
                  .shift = shift};
    const auto start = Clock::now();
    if (!session.NeedsKey(key, true)) return false;
    KoreanSession next = session;
    output = next.SendKey(key, true);
    if (!output.consumed) return false;
    session = std::move(next);
    if (elapsed) {
      elapsed->push_back(
          std::chrono::duration<double, std::micro>(Clock::now() - start)
              .count());
    }
    const bool rollover = !output.commit.empty();
    if (rollover) {
      ++replay.rollovers;
      committed_chars += Gaps(output.commit).size();
      replay.committed += output.commit;
    }
    if (elapsed) {
      const std::string current = Gaps(replay.committed + output.preedit);
      const size_t common = std::min(current.size(), previous.size());
      for (size_t gap = 0; gap + 1 < common; ++gap) {
        replay.preview_changes += current[gap] != previous[gap];
      }
      previous = current;
    } else if (rollover || i + 1 == keys.size()) {
      const auto tail = Gaps(output.preedit);
      if (tail.empty() || committed_chars + tail.size() - 1 > gold.size() ||
          !CorrectTail(session, output,
                       gold.substr(committed_chars, tail.size() - 1),
                       replay.corrections)) {
        return false;
      }
    }
  }
  replay.preedit = output.preedit;
  replay.finalized = replay.committed +
                     session.SendKey({.kind = Key::Kind::kEnter}, true).commit;
  return true;
}

}  // namespace

int main(int argc, char** argv) {
  const bool respace = argc == 2 && std::string_view(argv[1]) == "--respace";
  if (argc != 1 && !respace) return 1;
  std::vector<double> elapsed;
  std::string line;
  while (std::getline(std::cin, line)) {
    const auto tab = line.find('\t');
    if (tab == line.npos) return 1;
    const auto keys = std::string_view(line).substr(0, tab);
    const auto gold = std::string_view(line).substr(tab + 1);
    Replay baseline, edited;
    if (!Type(keys, gold, &elapsed, baseline) ||
        (!respace && !Type(keys, gold, nullptr, edited))) {
      std::cerr << "Could not replay case " << keys << '\n';
      return 1;
    }
    if (respace) {
      KoreanSession session(mozc::KoreanLayout::kDubeolsik);
      std::cout << baseline.finalized;
      if (session.StartSpacingReconversion(baseline.finalized)) {
        for (const auto& candidate : *session.candidates()) {
          std::cout << '\t' << candidate.text;
        }
      }
      std::cout << '\n';
      continue;
    }
    std::cout << baseline.committed << '\t' << baseline.preedit << '\t'
              << baseline.rollovers << '\t' << baseline.preview_changes << '\t'
              << edited.committed << '\t' << edited.preedit << '\t'
              << edited.corrections.edits << '\t'
              << edited.corrections.navigation << '\n';
  }
  if (elapsed.empty()) return 1;
  std::ranges::sort(elapsed);
  std::cerr << elapsed.size() << " key events, session p95 "
            << elapsed[(95 * elapsed.size() - 1) / 100] << " us\n";
}
