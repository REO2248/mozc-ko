#include "ko_spacing/mixed_spacing.h"

#include <algorithm>
#include <bitset>
#include <cstddef>
#include <span>
#include <string_view>

#include "hangul/jamo.h"

namespace mozc::ko_spacing::internal {

bool IsHangul(char32_t c) {
  return c >= hangul::kSBase && c < hangul::kSBase + hangul::kSCount;
}

bool IsWhitespace(char32_t c) {
  return c == U' ' || (U'\t' <= c && c <= U'\r') || c == 0x85 || c == 0xa0 ||
         c == 0x1680 || (0x2000 <= c && c <= 0x200a) || c == 0x2028 ||
         c == 0x2029 || c == 0x202f || c == 0x205f || c == 0x3000;
}

namespace {

bool IsLatinLetter(char32_t c) {
  return (U'a' <= c && c <= U'z') || (U'A' <= c && c <= U'Z') ||
         (0xc0 <= c && c <= 0x24f && c != U'×' && c != U'÷') ||
         (0x1e00 <= c && c <= 0x1eff) || (U'ａ' <= c && c <= U'ｚ') ||
         (U'Ａ' <= c && c <= U'Ｚ');
}

bool IsDigit(char32_t c) {
  return (U'0' <= c && c <= U'9') || (U'０' <= c && c <= U'９');
}

bool IsDotNeighbor(char32_t c) {
  return IsHangul(c) || IsLatinLetter(c) || IsDigit(c) || c == U'-' ||
         c == U'_';
}

bool IsAlphanumeric(char32_t c) { return IsLatinLetter(c) || IsDigit(c); }

bool NeedsProtection(std::u32string_view token) {
  for (size_t i = 0; i < token.size(); ++i) {
    const char32_t c = token[i];
    if (c == U'@' || c == U'/' || c == U'\\') {
      return true;
    }
    // Hostnames, filenames, URI schemes and drive-relative paths.
    if ((c == U'.' || c == U'。' || c == U'．' || c == U'｡') && i > 0 &&
        i + 1 < token.size() && IsDotNeighbor(token[i - 1]) &&
        IsDotNeighbor(token[i + 1]) &&
        !(IsDigit(token[i - 1]) && IsDigit(token[i + 1]))) {
      return true;
    }
    if (c == U':' && i > 0 && IsLatinLetter(token[i - 1])) {
      return true;
    }
  }
  return false;
}

size_t StructuredTokenStart(std::u32string_view token) {
  size_t prefix = 0;
  while (prefix < token.size() && IsHangul(token[prefix])) {
    ++prefix;
  }
  const auto tail = token.substr(prefix);
  if (prefix == 0 || tail.empty() || !IsLatinLetter(tail.front())) {
    return 0;
  }
  size_t scheme_end = 1;
  while (scheme_end < tail.size() &&
         (IsAlphanumeric(tail[scheme_end]) || tail[scheme_end] == U'+' ||
          tail[scheme_end] == U'-' || tail[scheme_end] == U'.')) {
    ++scheme_end;
  }
  const auto separators = tail.substr(scheme_end);
  if (separators.starts_with(U"://") ||
      (scheme_end == 1 &&
       (separators.starts_with(U":\\") || separators.starts_with(U":/")))) {
    return prefix;
  }
  return 0;
}

bool IsTokenSeparator(std::u32string_view text, size_t index) {
  return IsWhitespace(text[index]) &&
         (text[index] != U' ' || index == 0 || text[index - 1] != U'\\');
}

}  // namespace

std::bitset<kMaxInputBytes> MarkProtectedTokens(std::u32string_view text) {
  std::bitset<kMaxInputBytes> protected_chars;
  auto mark = [&](size_t begin, size_t end) {
    for (size_t i = begin; i < end; ++i) {
      protected_chars.set(i);
    }
  };
  // Recognize quoted paths with embedded spaces. Keep inline code and
  // unterminated quoted paths protected while the user types.
  for (size_t i = 0; i < text.size(); ++i) {
    const char32_t quote = text[i];
    if (quote != U'<' && quote != U'`' && quote != U'"' &&
        (quote != U'\'' || (i > 0 && !IsWhitespace(text[i - 1])))) {
      continue;
    }
    const size_t close =
        std::min(text.find(quote == U'<' ? U'>' : quote, i + 1), text.size());
    const size_t end = close < text.size() ? close + 1 : close;
    if (quote == U'`' || NeedsProtection(text.substr(i + 1, close - i - 1))) {
      mark(i, end);
    }
    i = end - 1;
  }
  for (size_t begin = 0; begin < text.size();) {
    if (IsTokenSeparator(text, begin) || protected_chars.test(begin)) {
      ++begin;
      continue;
    }
    size_t end = begin + 1;
    while (end < text.size() && !IsTokenSeparator(text, end) &&
           !protected_chars.test(end)) {
      ++end;
    }
    const auto token = text.substr(begin, end - begin);
    if (NeedsProtection(token)) {
      mark(begin + StructuredTokenStart(token), end);
    }
    begin = end;
  }
  return protected_chars;
}

namespace {

constexpr std::u32string_view kCounters[] = {
    U"킬로그램", U"킬로미터", U"킬로리터",     U"밀리그램", U"밀리미터",
    U"밀리리터", U"센티미터", U"마이크로미터", U"퍼센트",   U"피트",
    U"인치",     U"그램",     U"리터",         U"미터",     U"개월",
    U"그릇",     U"마리",     U"자루",         U"켤레",     U"달러",
    U"개",       U"대",       U"벌",           U"살",       U"돈",
    U"손",       U"죽",       U"채",           U"쾌",       U"명",
    U"인",       U"원",       U"년",           U"달",       U"월",
    U"주",       U"일",       U"시",           U"분",       U"초",
    U"번",       U"회",       U"차",           U"판",       U"장",
    U"권",       U"쪽",       U"줄",           U"통",       U"병",
    U"층",       U"동",       U"호",           U"조",       U"편",
    U"항",       U"도",       U"점",           U"표",       U"배",
};

size_t PrefixLength(std::u32string_view text,
                    std::span<const std::u32string_view> prefixes) {
  size_t longest = 0;
  for (const auto prefix : prefixes) {
    if (prefix.size() > longest && text.starts_with(prefix)) {
      longest = prefix.size();
    }
  }
  return longest;
}

// These syllables also start ordinary Korean words. Use longer, common
// lexical prefixes where the ambiguous reading would attach a particle.
size_t ParticleLength(std::u32string_view text) {
  constexpr std::u32string_view kLexicalPrefixes[] = {
      U"가격", U"가능",   U"가방",   U"가이드",   U"가져",     U"이름",
      U"이번", U"이벤트", U"이메일", U"이야기",   U"이다음",   U"이용",
      U"이미", U"의견",   U"의미",   U"로고",     U"로봇",     U"도구",
      U"도착", U"만들",   U"과정",   U"와이파이", U"보다시피",
  };
  if (PrefixLength(text, kLexicalPrefixes)) {
    return 0;
  }
  constexpr std::u32string_view kParticles[] = {
      U"에서부터", U"에게까지", U"에서만", U"으로는", U"에게도", U"까지는",
      U"이라고",   U"이라도",   U"에는",   U"에도",   U"로는",   U"으로도",
      U"한테",     U"에게",     U"에서",   U"으로",   U"보다",   U"부터",
      U"까지",     U"밖에",     U"처럼",   U"마저",   U"조차",   U"이나",
      U"하고",     U"이며",     U"만큼",   U"이다",   U"입니다", U"이었다",
      U"이에요",   U"예요",     U"이면",   U"이야",   U"이지",   U"이죠",
      U"은",       U"는",       U"이",     U"가",     U"을",     U"를",
      U"의",       U"에",       U"로",     U"도",     U"만",     U"과",
      U"와",       U"랑",       U"나",     U"쯤",
  };
  return PrefixLength(text, kParticles);
}

bool KeepParticleAttached(std::u32string_view tail, std::span<Gap> gaps) {
  const size_t particle = ParticleLength(tail);
  std::fill_n(gaps.begin(), particle, Gap::kJoin);
  if (particle && particle < gaps.size()) {
    gaps[particle] = Gap::kInsert;
  }
  return particle != 0;
}

void ApplyNumberRules(std::u32string_view right, std::span<Gap> gaps) {
  constexpr std::u32string_view kScales = U"십백천만억조경";
  size_t scale = 0;
  while (scale < right.size() &&
         kScales.find(right[scale]) != std::u32string_view::npos) {
    ++scale;
  }
  const size_t after_scale = PrefixLength(right.substr(scale), kCounters);
  const size_t counter = PrefixLength(right, kCounters);
  // Articles 43–44 permit 100원 and 3개월. A Hangul scale stays with the
  // digits, but the counter following it is spaced, as in 5만 원.
  const size_t unit_begin = scale && after_scale ? scale : 0;
  const size_t unit_end = unit_begin ? scale + after_scale : counter;
  if (!unit_end) {
    if (scale && right.size() == scale) {
      gaps[0] = Gap::kJoin;
    }
    return;
  }
  std::fill_n(gaps.begin(), unit_end, Gap::kJoin);
  if (unit_begin) {
    gaps[unit_begin] = Gap::kInsert;
  }
  const std::u32string_view tail = right.substr(unit_end);
  // Article 42 distinguishes elapsed-time/count 만 from the particle 만.
  if (tail.starts_with(U"만에") || tail.starts_with(U"만이다") ||
      tail.starts_with(U"만이었다")) {
    gaps[unit_end] = Gap::kInsert;
    gaps[unit_end + 1] = Gap::kJoin;
  } else {
    KeepParticleAttached(tail, gaps.subspan(unit_end));
  }
}

bool IsOrdinalPrefix(std::u32string_view text, size_t digit) {
  if (text[digit - 1] != U'제' || !IsDigit(text[digit])) {
    return false;
  }
  if (digit == 1 || IsWhitespace(text[digit - 2])) {
    return true;
  }
  size_t end = digit + 1;
  while (end < text.size() && IsDigit(text[end])) {
    ++end;
  }
  return end < text.size() &&
         std::u32string_view(U"차회조항호장절편권막판급").find(text[end]) !=
             std::u32string_view::npos;
}

// In clear standalone expressions, Article 43 calls for a space after a
// spelled-out quantity. Leave compounds and mixed syntax to the model.
void ApplyWrittenNumber(std::u32string_view text, std::span<Gap> gaps) {
  constexpr std::u32string_view kDeterminers[] = {
      U"스무", U"열", U"한", U"두", U"세", U"네",
  };
  // Short lexical words such as 한편, 두통, 세대 and 열차 look like
  // quantities. Limit this rule to counters with a clearer numeral reading.
  constexpr std::u32string_view kWrittenCounters[] = {
      U"킬로그램", U"킬로미터", U"센티미터", U"그램", U"리터", U"미터", U"개월",
      U"그릇",     U"마리",     U"자루",     U"켤레", U"개",   U"명",   U"살",
  };
  size_t number = PrefixLength(text, kDeterminers);
  size_t counter = 0;
  if (number) {
    counter = PrefixLength(text.substr(number), kWrittenCounters);
  } else {
    constexpr std::u32string_view kMeasures[] = {
        U"킬로그램", U"킬로미터", U"센티미터", U"밀리미터", U"그램",
        U"미터",     U"리터",     U"달러",     U"원",
    };
    constexpr std::u32string_view kDigits = U"일이삼사오육칠팔구십백천만억조경";
    while (number < text.size() &&
           kDigits.find(text[number]) != std::u32string_view::npos) {
      ++number;
    }
    if (text.substr(0, number).find_first_of(U"십백천만억") ==
        std::u32string_view::npos) {
      return;
    }
    counter = PrefixLength(text.substr(number), kMeasures);
  }
  const auto tail = text.substr(number + counter);
  if (!counter || ParticleLength(tail) != tail.size()) {
    return;
  }
  std::fill_n(gaps.begin() + 1, gaps.size() - 1, Gap::kJoin);
  gaps[number] = Gap::kInsert;
}

}  // namespace

void ApplyMixedRules(std::u32string_view text,
                     const std::bitset<kMaxInputBytes>& protected_chars,
                     SpacingMode mode, std::span<Gap> gaps) {
  constexpr std::u32string_view kLabelUnits[] = {
      U"구역", U"타입", U"등급", U"층", U"동", U"호", U"조", U"형",
  };
  constexpr std::u32string_view kTechnicalWords[] = {
      U"업데이트", U"비밀번호", U"다운로드", U"업로드", U"로그인", U"로그아웃",
  };
  for (size_t i = 1; i < text.size(); ++i) {
    const char32_t left = text[i - 1], right = text[i];
    const bool left_protected = protected_chars.test(i - 1);
    const bool right_protected = protected_chars.test(i);
    if (left_protected && right_protected) {
      continue;
    }
    const bool starts_signed_number =
        (right == U'+' || right == U'-' || right == U'−') &&
        i + 1 < text.size() && IsDigit(text[i + 1]);
    if (IsHangul(left) && !left_protected && !IsWhitespace(right) &&
        (IsAlphanumeric(right) || right_protected || starts_signed_number)) {
      if (!IsOrdinalPrefix(text, i)) {
        gaps[i] = Gap::kInsert;
      }
      continue;
    }
    if (!IsHangul(right) || right_protected) {
      continue;
    }
    size_t right_of_latin = i;
    while (right_of_latin > 0 && text[right_of_latin - 1] == U' ' &&
           !protected_chars.test(right_of_latin - 1)) {
      --right_of_latin;
    }
    if (!right_of_latin) {
      continue;
    }
    const bool has_space = right_of_latin != i;
    const char32_t before = text[right_of_latin - 1];
    const bool adjacent_protected = left_protected && !IsWhitespace(left);
    if (!IsAlphanumeric(before) && !adjacent_protected) {
      continue;
    }
    size_t end = i + 1;
    while (end < text.size() && IsHangul(text[end]) &&
           !protected_chars.test(end)) {
      ++end;
    }
    const auto right_run = text.substr(i, end - i);
    const auto right_gaps = gaps.subspan(i, end - i);
    size_t begin = right_of_latin - 1;
    while (begin > 0 && IsAlphanumeric(text[begin - 1]) &&
           !protected_chars.test(begin - 1)) {
      --begin;
    }
    if (IsDigit(before) && IsDigit(text[begin]) &&
        !protected_chars.test(right_of_latin - 1)) {
      ApplyNumberRules(right_run, right_gaps);
      if (has_space || gaps[i] == Gap::kJoin) {
        continue;
      }
    }
    if (has_space) {
      continue;
    }
    const size_t label = i - begin == 1 && IsLatinLetter(left)
                             ? PrefixLength(right_run, kLabelUnits)
                             : 0;
    if (label) {
      std::fill_n(right_gaps.begin(), label, Gap::kJoin);
      KeepParticleAttached(right_run.substr(label), right_gaps.subspan(label));
      continue;
    }
    if (KeepParticleAttached(right_run, right_gaps)) {
      continue;
    }
    gaps[i] = Gap::kInsert;
    const size_t word = PrefixLength(right_run, kTechnicalWords);
    if (word) {
      std::fill_n(right_gaps.begin() + 1, word - 1, Gap::kJoin);
      KeepParticleAttached(right_run.substr(word), right_gaps.subspan(word));
    }
  }
  if (mode == SpacingMode::kComplete) {
    for (size_t begin = 0; begin < text.size(); ++begin) {
      if ((begin > 0 && !IsWhitespace(text[begin - 1])) ||
          !IsHangul(text[begin]) || protected_chars.test(begin) ||
          gaps[begin] != Gap::kFree) {
        continue;
      }
      size_t end = begin + 1;
      while (end < text.size() && IsHangul(text[end]) &&
             !protected_chars.test(end)) {
        ++end;
      }
      if (end == text.size() || IsWhitespace(text[end]) || text[end] == U'.' ||
          text[end] == U'?' || text[end] == U'!' || text[end] == U',') {
        ApplyWrittenNumber(text.substr(begin, end - begin),
                           gaps.subspan(begin, end - begin));
      }
      begin = end - 1;
    }
  }
}

}  // namespace mozc::ko_spacing::internal
