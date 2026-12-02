// Copyright 2026, mozc-ko contributors.
// SPDX-License-Identifier: BSD-3-Clause

#include "config/korean_config.h"

#include <cstdint>
#include <optional>

#ifdef _WIN32
#include <windows.h>

#include "base/const.h"
#endif

namespace mozc::config {

KoreanConfig WithKoreanRegistryDefaults(const KoreanConfig& config,
                                        KoreanRegistryReader read) {
  KoreanConfig result = config;
  if (!result.has_layout()) {
    if (const auto layout = read(L"KoreanLayout");
        layout && *layout <= KoreanConfig::SEBEOLSIK_FINAL) {
      result.set_layout(static_cast<KoreanConfig::Layout>(*layout));
    }
  }

  struct Binding {
    const wchar_t* name;
    bool (KoreanConfig::*has)() const;
    void (KoreanConfig::*set)(bool);
  };
  constexpr Binding kBindings[] = {
      {L"RightAltToggles", &KoreanConfig::has_right_alt_toggles,
       &KoreanConfig::set_right_alt_toggles},
      {L"RightCtrlConverts", &KoreanConfig::has_right_ctrl_converts,
       &KoreanConfig::set_right_ctrl_converts},
      {L"KoreanCompletion", &KoreanConfig::has_completion,
       &KoreanConfig::set_completion},
      {L"KoreanNextWord", &KoreanConfig::has_next_word,
       &KoreanConfig::set_next_word},
      {L"KoreanTypo", &KoreanConfig::has_typo, &KoreanConfig::set_typo},
      {L"KoreanNumber", &KoreanConfig::has_number, &KoreanConfig::set_number},
      {L"KoreanDate", &KoreanConfig::has_date, &KoreanConfig::set_date},
      {L"KoreanEmoji", &KoreanConfig::has_emoji, &KoreanConfig::set_emoji},
      {L"KoreanRepair", &KoreanConfig::has_repair, &KoreanConfig::set_repair},
      {L"KoreanSpacing", &KoreanConfig::has_spacing,
       &KoreanConfig::set_spacing},
      {L"KoreanLearning", &KoreanConfig::has_learning,
       &KoreanConfig::set_learning},
  };
  for (const auto& binding : kBindings) {
    if (!(result.*binding.has)()) {
      if (const auto value = read(binding.name)) {
        (result.*binding.set)(*value != 0);
      }
    }
  }
  return result;
}

#ifdef _WIN32
std::optional<uint32_t> ReadKoreanRegistryDword(const wchar_t* name) {
  DWORD value = 0;
  DWORD size = sizeof(value);
  if (::RegGetValueW(HKEY_CURRENT_USER, kMozcRegKey, name, RRF_RT_REG_DWORD,
                     nullptr, &value, &size) != ERROR_SUCCESS) {
    return std::nullopt;
  }
  return value;
}

KoreanConfig ReadKoreanConfig(const Config& config) {
  return WithKoreanRegistryDefaults(config.korean_config(),
                                    ReadKoreanRegistryDword);
}
#endif

}  // namespace mozc::config
