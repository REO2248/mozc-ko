// SPDX-License-Identifier: BSD-3-Clause
#include "ko_rewriter/mode_repair.h"

#include <span>
#include <string>
#include <string_view>

#include "base/strings/unicode.h"

namespace mozc::ko_rewriter {
namespace {

// TODO: Share the two-set key table and composition with src/hangul once
// the Hangul engine is available to this library.
constexpr std::u32string_view kLetters =
    U"ㅁㅠㅊㅇㄷㄹㅎㅗㅑㅓㅏㅣㅡㅜㅐㅔㅂㄱㄴㅅㅕㅍㅈㅌㅛㅋ";
constexpr std::string_view kShiftKeys = "REQTWOP";
constexpr std::u32string_view kShiftLetters = U"ㄲㄸㅃㅆㅉㅒㅖ";

// Compatibility jamo in Unicode syllable composition order.
constexpr std::u32string_view kInitial =
    U"ㄱㄲㄴㄷㄸㄹㅁㅂㅃㅅㅆㅇㅈㅉㅊㅋㅌㅍㅎ";
constexpr std::u32string_view kVowel =
    U"ㅏㅐㅑㅒㅓㅔㅕㅖㅗㅘㅙㅚㅛㅜㅝㅞㅟㅠㅡㅢㅣ";
using std::literals::string_view_literals::operator""sv;
constexpr auto kFinal =
    U"\0ㄱㄲㄳㄴㄵㄶㄷㄹㄺㄻㄼㄽㄾㄿㅀㅁㅂㅄㅅㅆㅇㅈㅊㅋㅌㅍㅎ"sv;
constexpr char32_t kSyllableBase = 0xAC00;
constexpr int kVowelCount = kVowel.size();
constexpr int kFinalCount = kFinal.size();

struct Combination {
  char32_t first;
  char32_t second;
  char32_t combined;
};

constexpr Combination kCompoundVowels[] = {
    {U'ㅗ', U'ㅏ', U'ㅘ'}, {U'ㅗ', U'ㅐ', U'ㅙ'}, {U'ㅗ', U'ㅣ', U'ㅚ'},
    {U'ㅜ', U'ㅓ', U'ㅝ'}, {U'ㅜ', U'ㅔ', U'ㅞ'}, {U'ㅜ', U'ㅣ', U'ㅟ'},
    {U'ㅡ', U'ㅣ', U'ㅢ'},
};
constexpr Combination kCompoundFinals[] = {
    {U'ㄱ', U'ㅅ', U'ㄳ'}, {U'ㄴ', U'ㅈ', U'ㄵ'}, {U'ㄴ', U'ㅎ', U'ㄶ'},
    {U'ㄹ', U'ㄱ', U'ㄺ'}, {U'ㄹ', U'ㅁ', U'ㄻ'}, {U'ㄹ', U'ㅂ', U'ㄼ'},
    {U'ㄹ', U'ㅅ', U'ㄽ'}, {U'ㄹ', U'ㅌ', U'ㄾ'}, {U'ㄹ', U'ㅍ', U'ㄿ'},
    {U'ㄹ', U'ㅎ', U'ㅀ'}, {U'ㅂ', U'ㅅ', U'ㅄ'},
};
constexpr std::span<const Combination> kCompoundJamo[] = {kCompoundVowels,
                                                          kCompoundFinals};

char32_t KeyToJamo(char key) {
  if (const size_t pos = kShiftKeys.find(key); pos != kShiftKeys.npos) {
    return kShiftLetters[pos];
  }
  if (key >= 'A' && key <= 'Z') {
    key = key - 'A' + 'a';
  }
  return key >= 'a' && key <= 'z' ? kLetters[key - 'a'] : 0;
}

class Composer {
 public:
  explicit Composer(std::string& out) : out_(out) {}

  void Push(char32_t jamo) {
    if (kVowel.find(jamo) != kVowel.npos) {
      PushVowel(jamo);
      return;
    }
    if (initial_ && vowel_ && kFinal.find(jamo) != kFinal.npos) {
      if (!final_) {
        final_ = jamo;
        return;
      }
      for (const auto& [first, second, combined] : kCompoundFinals) {
        if (first == final_ && second == jamo) {
          final_ = combined;
          return;
        }
      }
    }
    Flush();
    initial_ = jamo;
  }

  void Flush() {
    if (initial_ && vowel_) {
      const size_t syllable =
          (kInitial.find(initial_) * kVowelCount + kVowel.find(vowel_)) *
              kFinalCount +
          kFinal.find(final_);
      out_ += strings::Char32ToUtf8(kSyllableBase + syllable);
    } else if (initial_ || vowel_) {
      out_ += strings::Char32ToUtf8(initial_ ? initial_ : vowel_);
    }
    initial_ = vowel_ = final_ = 0;
  }

 private:
  void PushVowel(char32_t jamo) {
    if (!vowel_) {
      vowel_ = jamo;
      return;
    }
    if (final_) {
      char32_t next_initial = final_;
      final_ = 0;
      for (const auto& [first, second, combined] : kCompoundFinals) {
        if (combined == next_initial) {
          final_ = first;
          next_initial = second;
          break;
        }
      }
      Flush();
      initial_ = next_initial;
    } else {
      for (const auto& [first, second, combined] : kCompoundVowels) {
        if (first == vowel_ && second == jamo) {
          vowel_ = combined;
          return;
        }
      }
      Flush();
    }
    vowel_ = jamo;
  }

  std::string& out_;
  char32_t initial_ = 0;
  char32_t vowel_ = 0;
  char32_t final_ = 0;
};

bool AppendKeys(char32_t jamo, std::string& out) {
  if (const size_t pos = kLetters.find(jamo); pos != kLetters.npos) {
    out += static_cast<char>('a' + pos);
    return true;
  }
  if (const size_t pos = kShiftLetters.find(jamo); pos != kShiftLetters.npos) {
    out += kShiftKeys[pos];
    return true;
  }
  for (const auto combinations : kCompoundJamo) {
    for (const auto& [first, second, combined] : combinations) {
      if (combined == jamo) {
        AppendKeys(first, out);
        AppendKeys(second, out);
        return true;
      }
    }
  }
  return false;
}

}  // namespace

std::string QwertyToHangul(std::string_view keys) {
  std::string out;
  out.reserve(keys.size());
  Composer composer(out);
  for (const char key : keys) {
    if (const char32_t jamo = KeyToJamo(key)) {
      composer.Push(jamo);
    } else {
      composer.Flush();
      out += key;
    }
  }
  composer.Flush();
  return out;
}

std::string HangulToQwerty(std::string_view text) {
  std::string out;
  out.reserve(text.size());
  for (const UnicodeChar ch : Utf8AsUnicodeChar(text)) {
    const char32_t cp = ch.char32();
    if (cp >= kSyllableBase && cp <= 0xD7A3) {
      const int offset = cp - kSyllableBase;
      AppendKeys(kInitial[offset / (kVowelCount * kFinalCount)], out);
      AppendKeys(kVowel[offset / kFinalCount % kVowelCount], out);
      if (const int final = offset % kFinalCount) {
        AppendKeys(kFinal[final], out);
      }
      continue;
    }
    char32_t jamo = cp;
    if (cp >= 0x1100 && cp <= 0x1112) {
      jamo = kInitial[cp - 0x1100];
    } else if (cp >= 0x1161 && cp <= 0x1175) {
      jamo = kVowel[cp - 0x1161];
    } else if (cp >= 0x11A8 && cp <= 0x11C2) {
      jamo = kFinal[cp - 0x11A7];
    }
    if (!AppendKeys(jamo, out)) {
      out += ch.utf8();
    }
  }
  return out;
}

}  // namespace mozc::ko_rewriter
