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

namespace {

constexpr wchar_t kLayoutValue[] = L"KoreanLayout";

std::optional<KoreanConfig::Layout> KoreanRegistryLayout(
    KoreanRegistryReader read) {
  const auto layout = read(kLayoutValue);
  if (!layout || *layout > KoreanConfig::Layout_MAX ||
      !KoreanConfig::Layout_IsValid(static_cast<int>(*layout))) {
    return std::nullopt;
  }
  return static_cast<KoreanConfig::Layout>(*layout);
}

}  // namespace

Config::HistoryLearningLevel KoreanHanjaHistoryLevel(const Config& config) {
  return config.incognito_mode() || !config.korean_config().hanja_learning()
             ? Config::NO_HISTORY
             : config.history_learning_level();
}

void ApplyKoreanSettingsEdits(const KoreanConfig& initial,
                              const KoreanConfig& edited,
                              KoreanConfig* settings) {
#define COPY_IF_EDITED(field)              \
  if (initial.field() != edited.field()) { \
    settings->set_##field(edited.field()); \
  }
  if (initial.custom_layout_id() != edited.custom_layout_id()) {
    if (edited.custom_layout_id().empty()) {
      settings->clear_custom_layout_id();
    } else {
      settings->set_custom_layout_id(edited.custom_layout_id());
    }
  }
  COPY_IF_EDITED(right_alt_toggles)
  COPY_IF_EDITED(right_ctrl_converts)
  COPY_IF_EDITED(completion)
  COPY_IF_EDITED(next_word)
  COPY_IF_EDITED(typo)
  COPY_IF_EDITED(number)
  COPY_IF_EDITED(date)
  COPY_IF_EDITED(emoji)
  COPY_IF_EDITED(repair)
  COPY_IF_EDITED(spacing)
  COPY_IF_EDITED(no_space_mode)
  COPY_IF_EDITED(no_space_keys)
  COPY_IF_EDITED(no_space_toggle)
  COPY_IF_EDITED(respace_key)
  COPY_IF_EDITED(hangul_key_toggles)
  COPY_IF_EDITED(shift_space_toggles)
  COPY_IF_EDITED(right_ctrl_toggles)
  COPY_IF_EDITED(learning)
  COPY_IF_EDITED(hanja_learning)
#undef COPY_IF_EDITED
  const auto& before = initial.engine_options();
  const auto& after = edited.engine_options();
  // The enum controls display absent and explicitly unspecified alike.
#define COPY_ENGINE_OPTION_IF_EDITED(field, changed)                  \
  if (changed) {                                                      \
    if (after.has_##field()) {                                        \
      settings->mutable_engine_options()->set_##field(after.field()); \
    } else if (settings->has_engine_options()) {                      \
      settings->mutable_engine_options()->clear_##field();            \
    }                                                                 \
  }
  COPY_ENGINE_OPTION_IF_EDITED(order, before.order() != after.order())
  COPY_ENGINE_OPTION_IF_EDITED(isolated_jamo,
                               before.isolated_jamo() != after.isolated_jamo())
  COPY_ENGINE_OPTION_IF_EDITED(
      commit_isolated_jamo,
      before.commit_isolated_jamo() != after.commit_isolated_jamo())

  // The boolean controls distinguish the layout default from on and off.
#define COPY_ENGINE_SWITCH_IF_EDITED(field)                                   \
  COPY_ENGINE_OPTION_IF_EDITED(field,                                         \
                               before.has_##field() != after.has_##field() || \
                                   before.field() != after.field())
  COPY_ENGINE_SWITCH_IF_EDITED(move_final)
  COPY_ENGINE_SWITCH_IF_EDITED(tense_by_double_stroke)
  COPY_ENGINE_SWITCH_IF_EDITED(non_choseong_combine)
  COPY_ENGINE_SWITCH_IF_EDITED(lone_vowel_takes_final)
  COPY_ENGINE_SWITCH_IF_EDITED(backspace_by_syllable)
  COPY_ENGINE_SWITCH_IF_EDITED(compound_final_by_strokes)
  COPY_ENGINE_SWITCH_IF_EDITED(compound_vowel_by_strokes)
#undef COPY_ENGINE_SWITCH_IF_EDITED
#undef COPY_ENGINE_OPTION_IF_EDITED
}

KoreanConfig WithKoreanRegistrySettings(const KoreanConfig& config,
                                       KoreanRegistryReader read) {
  KoreanConfig result = config;
  if (const auto layout = KoreanRegistryLayout(read)) {
    result.set_layout(*layout);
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
      {L"HangulKeyToggles", &KoreanConfig::has_hangul_key_toggles,
       &KoreanConfig::set_hangul_key_toggles},
      {L"ShiftSpaceToggles", &KoreanConfig::has_shift_space_toggles,
       &KoreanConfig::set_shift_space_toggles},
      {L"RightCtrlToggles", &KoreanConfig::has_right_ctrl_toggles,
       &KoreanConfig::set_right_ctrl_toggles},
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

KoreanConfig::Layout ReadKoreanLayout(const KoreanConfig& config) {
  // The config file carries this setting for installations predating the
  // persistent registry setting in the Windows dialog.
  return KoreanRegistryLayout(ReadKoreanRegistryDword).value_or(config.layout());
}

bool WriteKoreanLayout(KoreanConfig::Layout layout) {
  if (!KoreanConfig::Layout_IsValid(layout)) return false;
  const auto value = static_cast<DWORD>(layout);
  return ::RegSetKeyValueW(HKEY_CURRENT_USER, kMozcRegKey, kLayoutValue,
                           REG_DWORD, &value, sizeof(value)) == ERROR_SUCCESS;
}

KoreanConfig ReadKoreanConfig(const Config& config) {
  return WithKoreanRegistrySettings(config.korean_config(),
                                    ReadKoreanRegistryDword);
}
#endif

}  // namespace mozc::config
