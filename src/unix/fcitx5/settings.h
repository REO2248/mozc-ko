// Copyright 2026, mozc-ko contributors.
// SPDX-License-Identifier: BSD-3-Clause

#ifndef MOZC_UNIX_FCITX5_SETTINGS_H_
#define MOZC_UNIX_FCITX5_SETTINGS_H_

#include <array>
#include <cstddef>
#include <string>
#include <utility>
#include <vector>

#include "fcitx-config/configuration.h"
#include "fcitx-config/enum.h"
#include "fcitx-config/option.h"
#include "hangul/layout.pb.h"
#include "protocol/config.pb.h"

namespace mozc::fcitx5ko {

inline constexpr char kSettingsPath[] = "conf/mozc-ko.conf";
inline constexpr char kUseSettingsFile[] = "@settings";

struct LayoutChoices : fcitx::EnumAnnotation {
  std::string selected;
  std::vector<std::pair<std::string, std::string>> layouts;
  std::string diagnostics;

  void dumpDescription(fcitx::RawConfig& config) const {
    fcitx::EnumAnnotation::dumpDescription(config);
    config.setValueByPath("Enum/0", kUseSettingsFile);
    config.setValueByPath("EnumI18n/0", "Use built-in layout");
    size_t index = 1;
    bool available = selected == kUseSettingsFile;
    for (const auto& [id, name] : layouts) {
      const auto row = std::to_string(index++);
      config.setValueByPath("Enum/" + row, id);
      config.setValueByPath("EnumI18n/" + row, name);
      available |= selected == id;
    }
    if (!available) {
      const auto row = std::to_string(index);
      config.setValueByPath("Enum/" + row, selected);
      config.setValueByPath("EnumI18n/" + row, "Unavailable: " + selected);
    }
    if (!diagnostics.empty()) {
      config.setValueByPath("Tooltip", diagnostics);
    }
  }
};

inline constexpr char kClearHistoryPath[] = "clear-history";

enum class Layout {
  Dubeolsik = config::KoreanConfig::DUBEOLSIK,
  Sebeolsik390 = config::KoreanConfig::SEBEOLSIK_390,
  SebeolsikFinal = config::KoreanConfig::SEBEOLSIK_FINAL,
  DubeolsikOld = config::KoreanConfig::DUBEOLSIK_OLD,
  SebeolsikOld = config::KoreanConfig::SEBEOLSIK_OLD,
  ShinSebeolsikP2 = config::KoreanConfig::SHIN_SEBEOLSIK_P2,
  ShinSebeolsik2012 = config::KoreanConfig::SHIN_SEBEOLSIK_2012,
  Sebeolsik2014 = config::KoreanConfig::SEBEOLSIK_2014,
  DubeolsikKukgyu = config::KoreanConfig::DUBEOLSIK_KUKGYU,
  Count,
};
enum class Order { LayoutDefault, Strict, Fill };
enum class HistoryPolicy { Enabled, HanjaReadOnly, Disabled };
FCITX_CONFIG_ENUM_NAME(Layout, "두벌식", "세벌식 390", "세벌식 최종",
                       "두벌식 옛한글", "세벌식 최종 옛한글", "신세벌식 P2",
                       "신세벌식 2012", "갈마들이 공세벌식 3-2014", "국규건반")
static_assert(std::size(_Layout_Names) == static_cast<size_t>(Layout::Count));
static_assert(config::KoreanConfig::Layout_MAX + 1 ==
              static_cast<int>(Layout::Count));
FCITX_CONFIG_ENUM_NAME(Order, "Layout default", "Initial, vowel, final",
                       "Fill empty positions (모아치기)")

// Standalone jamo have different defaults in preedit and on commit.
enum class PreeditJamo { LayoutDefault, Compatibility, Conjoining };
enum class CommitJamo { SameAsPreedit, Compatibility, Conjoining };
FCITX_CONFIG_ENUM_NAME(PreeditJamo, "Layout default", "Compatibility jamo (ㄱ)",
                       "Conjoining jamo (with fillers)")
FCITX_CONFIG_ENUM_NAME(CommitJamo, "Same as while typing",
                       "Compatibility jamo (ㄱ)",
                       "Conjoining jamo (with fillers)")
FCITX_CONFIG_ENUM_NAME(HistoryPolicy, "enabled", "hanja-read-only", "disabled")
enum class EngineSwitch { LayoutDefault, Off, On };
FCITX_CONFIG_ENUM_NAME(EngineSwitch, "Layout default", "Off", "On")

struct HistoryPolicyLabels : fcitx::NoAnnotation {
  void dumpDescription(fcitx::RawConfig& config) const {
    constexpr std::array labels = {"Enable suggestions and learning",
                                    "Read existing Hanja history only",
                                    "Disable suggestions and history"};
    for (size_t i = 0; i < labels.size(); ++i) {
      config.setValueByPath("EnumI18n/" + std::to_string(i), labels[i]);
    }
  }
};

struct HistoryPolicyMarshaller : fcitx::DefaultMarshaller<HistoryPolicy> {
  bool unmarshall(HistoryPolicy& value, const fcitx::RawConfig& raw,
                   bool partial) const {
    if (Parse(value, raw, partial)) {
      return true;
    }
    value = HistoryPolicy::Disabled;
    return true;
  }

  static bool Parse(HistoryPolicy& value, const fcitx::RawConfig& raw,
                    bool partial = false) {
    if (fcitx::DefaultMarshaller<HistoryPolicy>{}.unmarshall(value, raw,
                                                             partial)) {
      return true;
    }
    // Accept the labels saved by the first version of the addon.
    constexpr std::array legacy = {"Allow suggestions and learning",
                                    "Read existing Hanja history only",
                                    "Disable suggestions and history"};
    for (size_t i = 0; i < legacy.size(); ++i) {
      if (raw.value() == legacy[i]) {
        value = static_cast<HistoryPolicy>(i);
        return true;
      }
    }
    return false;
  }
};

// Keep the editable options and their protobuf bindings in the same order.
#define MOZC_FCITX_engine_switches(X)                                       \
  X(MoveFinal, "Move the final consonant to the next syllable", move_final) \
  X(TenseByDoubleStroke, "Double-tap for tense consonants",                 \
    tense_by_double_stroke)                                                 \
  X(CompoundFinalByStrokes, "Combine two keys into a compound final",       \
    compound_final_by_strokes)                                              \
  X(CompoundVowelByStrokes, "Combine two keys into a compound vowel",       \
    compound_vowel_by_strokes)                                              \
  X(NonChoseongCombine, "Combine consonants without an initial (2-set)",    \
    non_choseong_combine)                                                   \
  X(LoneVowelTakesFinal, "Allow a final after a lone vowel (2-set)",        \
    lone_vowel_takes_final)                                                 \
  X(BackspaceBySyllable, "Backspace deletes a whole syllable",              \
    backspace_by_syllable)

#define MOZC_FCITX_setting_switches(X)                             \
  X(Completion, "Word completion", completion)                     \
  X(NextWord, "Next-word suggestions", next_word)                  \
  X(Typo, "Typo correction suggestions", typo)                     \
  X(Number, "Number formats", number)                              \
  X(Date, "Dates and times", date)                                 \
  X(Emoji, "Emoji", emoji)                                         \
  X(Repair, "Wrong input mode correction", repair)                 \
  X(Spacing, "Word spacing suggestions", spacing)                  \
  X(NoSpaceMode, "No-space input with automatic spacing", no_space_mode) \
  X(Learning, "Learn from Korean input for suggestions", learning) \
  X(HanjaLearning, "Remember Hanja selections", hanja_learning)

#define MOZC_FCITX_key_switches(X)                                      \
  X(HangulKeyToggles, "Use the 한/영 key to switch Korean/English",     \
    hangul_key_toggles)                                                 \
  X(RightAltToggles, "Also use Right Alt to switch Korean/English",     \
    right_alt_toggles)                                                  \
  X(ShiftSpaceToggles, "Use Shift+Space to switch Korean/English",      \
    shift_space_toggles)                                                \
  X(RightCtrlToggles, "Use Right Ctrl to switch Korean/English",        \
    right_ctrl_toggles)                                                 \
  X(RightCtrlConverts, "Also use Right Ctrl for Hanja conversion",      \
    right_ctrl_converts)

#define MOZC_FCITX_bool_option(key, label, field) \
  fcitx::Option<bool> field{this, #key, label,    \
                            config::KoreanConfig::default_instance().field()};
#define MOZC_FCITX_engine_option(key, label, field)    \
  fcitx::Option<EngineSwitch> field{this, #key, label, \
                                    EngineSwitch::LayoutDefault};

class Settings : public fcitx::Configuration {
 public:
  Settings() = default;
  Settings(const Settings& other) : Settings() { copyHelper(other); }
  Settings& operator=(const Settings& other) {
    copyHelper(other);
    return *this;
  }
  bool operator==(const Settings& other) const { return compareHelper(other); }
  const char* typeName() const override { return "Settings"; }

  fcitx::Option<Layout> layout{this, "Layout", "Hangul layout"};
  fcitx::OptionWithAnnotation<std::string, LayoutChoices> custom_layout{
      this, "CustomLayout", "Custom Hangul layout", kUseSettingsFile};
  MOZC_FCITX_key_switches(MOZC_FCITX_bool_option)

  fcitx::Option<Order> order{this, "Order", "Jamo input order"};
  fcitx::Option<PreeditJamo> isolated_jamo{this, "IsolatedJamo",
                                         "Standalone jamo while typing"};
  fcitx::Option<CommitJamo> commit_isolated_jamo{this, "CommitIsolatedJamo",
                                               "Standalone jamo on commit"};
  MOZC_FCITX_engine_switches(MOZC_FCITX_engine_option)
  MOZC_FCITX_setting_switches(MOZC_FCITX_bool_option)

  fcitx::Option<HistoryPolicy, fcitx::NoConstrain<HistoryPolicy>,
                HistoryPolicyMarshaller, HistoryPolicyLabels>
      history_policy{this, "HistoryPolicy", "History policy"};
  fcitx::Option<bool> incognito{this, "Incognito", "Incognito mode", false};
  fcitx::SubConfigOption clear_history{
      this, "ClearHistory", "Clear Korean history",
      "fcitx://config/addon/mozc-ko/clear-history"};

  config::Config ToProto() const {
    config::Config result;
    result.set_history_learning_level(
        static_cast<config::Config::HistoryLearningLevel>(*history_policy));
    result.set_incognito_mode(*incognito);
    auto& korean = *result.mutable_korean_config();
    korean.set_layout(static_cast<config::KoreanConfig::Layout>(*layout));
    if (*custom_layout != kUseSettingsFile) {
      korean.set_custom_layout_id(*custom_layout);
    }
    auto& engine = *korean.mutable_engine_options();
    if (*order != Order::LayoutDefault) {
      engine.set_order(static_cast<hangul::Options::Order>(*order));
    }
    if (*isolated_jamo != PreeditJamo::LayoutDefault) {
      engine.set_isolated_jamo(
          static_cast<hangul::Options::IsolatedJamo>(*isolated_jamo));
    }
    if (*commit_isolated_jamo != CommitJamo::SameAsPreedit) {
      engine.set_commit_isolated_jamo(
          static_cast<hangul::Options::IsolatedJamo>(*commit_isolated_jamo));
    }
#define MOZC_FCITX_write_engine(key, label, field)  \
  if (*field != EngineSwitch::LayoutDefault) {      \
    engine.set_##field(*field == EngineSwitch::On); \
  }
    MOZC_FCITX_engine_switches(MOZC_FCITX_write_engine)
#undef MOZC_FCITX_write_engine
#define MOZC_FCITX_write_bool(key, label, field) korean.set_##field(*field);
    MOZC_FCITX_key_switches(MOZC_FCITX_write_bool)
    MOZC_FCITX_setting_switches(MOZC_FCITX_write_bool)
#undef MOZC_FCITX_write_bool
    return result;
  }

  void Import(const config::KoreanConfig& korean) {
    // Fcitx serializes the layout by indexing its name table.
    const int index = korean.layout();
    layout.setValue(index >= 0 && index < static_cast<int>(Layout::Count)
                        ? static_cast<Layout>(index)
                        : Layout::Dubeolsik);
    if (!korean.custom_layout_id().empty()) {
      custom_layout.setValue(korean.custom_layout_id());
    }
    const auto& engine = korean.engine_options();
    order.setValue(static_cast<Order>(engine.order()));
    isolated_jamo.setValue(static_cast<PreeditJamo>(engine.isolated_jamo()));
    commit_isolated_jamo.setValue(
        static_cast<CommitJamo>(engine.commit_isolated_jamo()));
#define MOZC_FCITX_read_engine(key, label, field)                          \
  if (engine.has_##field()) {                                              \
    field.setValue(engine.field() ? EngineSwitch::On : EngineSwitch::Off); \
  }
    MOZC_FCITX_engine_switches(MOZC_FCITX_read_engine)
#undef MOZC_FCITX_read_engine
#define MOZC_FCITX_read_bool(key, label, field) field.setValue(korean.field());
    MOZC_FCITX_key_switches(MOZC_FCITX_read_bool)
    MOZC_FCITX_setting_switches(MOZC_FCITX_read_bool)
#undef MOZC_FCITX_read_bool
  }
};

#undef MOZC_FCITX_bool_option
#undef MOZC_FCITX_engine_option
#undef MOZC_FCITX_engine_switches
#undef MOZC_FCITX_setting_switches
#undef MOZC_FCITX_key_switches

FCITX_CONFIGURATION_CLASS(
    ClearHistorySettings,
    fcitx::Option<bool> confirmed{
        this, "Confirmed", "Delete learned words and Hanja choices", false};)

}  // namespace mozc::fcitx5ko

#endif  // MOZC_UNIX_FCITX5_SETTINGS_H_
