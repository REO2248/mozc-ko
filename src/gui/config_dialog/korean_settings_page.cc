// Copyright 2026, mozc-ko contributors.
// SPDX-License-Identifier: BSD-3-Clause

#include "gui/config_dialog/korean_settings_page.h"

#include <QApplication>
#include <QCheckBox>
#include <QComboBox>
#include <QFormLayout>
#include <QGroupBox>
#include <QLabel>
#include <QPushButton>
#include <QScrollArea>
#include <QStringList>
#include <QVBoxLayout>
#include <array>
#include <cstddef>
#include <initializer_list>
#include <utility>

#include "config/korean_config.h"
#include "hangul/layout.pb.h"
#include "hangul/user_layouts.h"
#include "protocol/config.pb.h"

namespace mozc::gui {
namespace {

using config::KoreanConfig;
using hangul::Options;

struct EngineSwitch {
  const char* label;
  bool (Options::*has)() const;
  bool (Options::*get)() const;
  void (Options::*set)(bool);
  void (Options::*clear)();
};

#define ENGINE_SWITCH(label, field)                                       \
  {QT_TRANSLATE_NOOP("KoreanSettingsPage", label), &Options::has_##field, \
   &Options::field, &Options::set_##field, &Options::clear_##field}
constexpr std::array kEngineSwitches = {
    EngineSwitch ENGINE_SWITCH("&Move the final consonant to the next syllable",
                               move_final),
    EngineSwitch ENGINE_SWITCH("Double-&tap for tense consonants",
                               tense_by_double_stroke),
    EngineSwitch ENGINE_SWITCH("Combine two keys into a compound &final",
                               compound_final_by_strokes),
    EngineSwitch ENGINE_SWITCH("Combine two keys into a compound &vowel",
                               compound_vowel_by_strokes),
    EngineSwitch ENGINE_SWITCH("Combine consonants without a&n initial (2-set)",
                               non_choseong_combine),
    EngineSwitch ENGINE_SWITCH("Allow a final after a &lone vowel (2-set)",
                               lone_vowel_takes_final),
    EngineSwitch ENGINE_SWITCH("&Backspace deletes a whole syllable",
                               backspace_by_syllable),
};
#undef ENGINE_SWITCH

struct SettingSwitch {
  const char* label;
  bool (KoreanConfig::*get)() const;
  void (KoreanConfig::*set)(bool);
};

#define SETTING_SWITCH(label, field)                                     \
  {QT_TRANSLATE_NOOP("KoreanSettingsPage", label), &KoreanConfig::field, \
   &KoreanConfig::set_##field}
constexpr std::array kSettingSwitches = {
    SettingSwitch SETTING_SWITCH("Also use Right Alt to switch Korean/English",
                                 right_alt_toggles),
    SettingSwitch SETTING_SWITCH("Also use Right Ctrl for Hanja conversion",
                                 right_ctrl_converts),
    SettingSwitch SETTING_SWITCH("Word completion", completion),
    SettingSwitch SETTING_SWITCH("Next-word suggestions", next_word),
    SettingSwitch SETTING_SWITCH("Typo correction suggestions", typo),
    SettingSwitch SETTING_SWITCH("Number formats", number),
    SettingSwitch SETTING_SWITCH("Dates and times", date),
    SettingSwitch SETTING_SWITCH("Emoji", emoji),
    SettingSwitch SETTING_SWITCH("Wrong input mode correction", repair),
    SettingSwitch SETTING_SWITCH("Word spacing suggestions", spacing),
    SettingSwitch SETTING_SWITCH("Learn from Korean input for suggestions",
                                 learning),
    SettingSwitch SETTING_SWITCH("Remember Hanja selections", hanja_learning),
};
#undef SETTING_SWITCH

QComboBox* AddChoice(QFormLayout* form, const QString& label,
                     std::initializer_list<QString> choices) {
  auto* combo = new QComboBox;
  for (const auto& choice : choices) {
    combo->addItem(choice);
  }
  auto* buddy = new QLabel(label);
  buddy->setWordWrap(true);
  buddy->setBuddy(combo);
  // Publish the translated label as the combo's name without its mnemonic.
  QString accessible_name = label;
  combo->setAccessibleName(accessible_name.remove(QLatin1Char('&')));
  form->addRow(buddy, combo);
  return combo;
}

}  // namespace

KoreanSettingsPage::KoreanSettingsPage(QWidget* parent) : QWidget(parent) {
  auto* scroll = new QScrollArea(this);
  scroll->setWidgetResizable(true);
  scroll->setFocusPolicy(Qt::NoFocus);
  scroll->setFrameShape(QFrame::NoFrame);
  auto* outer = new QVBoxLayout(this);
  outer->addWidget(scroll);
  auto* content = new QWidget;
  auto* sections = new QVBoxLayout(content);
  scroll->setWidget(content);

  auto* keyboard = new QGroupBox(tr("Keyboard"));
  auto* keyboard_form = new QFormLayout(keyboard);
  keyboard_form->setRowWrapPolicy(QFormLayout::WrapLongRows);
  layout_ = AddChoice(keyboard_form, tr("H&angul layout"),
                      {tr("두벌식"), tr("세벌식 390"), tr("세벌식 최종"),
                       tr("두벌식 옛한글"), tr("세벌식 최종 옛한글"),
                       tr("신세벌식 P2"), tr("신세벌식 2012"),
                       tr("갈마들이 공세벌식 3-2014"), tr("국규건반")});
  const auto catalog =
      hangul::DiscoverUserLayouts(hangul::UserLayoutDirectory());
  for (const auto& layout : catalog.layouts) {
    const auto id = QString::fromStdString(layout->id);
    layout_->addItem(
        tr("%1 (%2)").arg(QString::fromStdString(layout->name), id), id);
  }
  if (!catalog.errors.empty()) {
    QStringList errors;
    for (const auto& error : catalog.errors) {
      errors.append(QString::fromStdString(error));
    }
    auto* diagnostics = new QLabel(errors.join(u'\n'));
    diagnostics->setTextFormat(Qt::PlainText);
    diagnostics->setTextInteractionFlags(Qt::TextSelectableByMouse);
    diagnostics->setWordWrap(true);
    keyboard_form->addRow(diagnostics);
  }
  setFocusProxy(layout_);
  auto* keys = new QLabel(
      tr("Choose the keys that switch Korean/English. 한자 opens Hanja "
         "conversion."));
  keys->setWordWrap(true);
  keyboard_form->addRow(keys);
  hangul_key_toggles_ =
      new QCheckBox(tr("Use the 한/영 key to switch Korean/English"));
  shift_space_toggles_ =
      new QCheckBox(tr("Use Shift+Space to switch Korean/English"));
  right_ctrl_toggles_ =
      new QCheckBox(tr("Use Right Ctrl to switch Korean/English"));
  keyboard_form->addRow(hangul_key_toggles_);
  keyboard_form->addRow(shift_space_toggles_);
  keyboard_form->addRow(right_ctrl_toggles_);
  sections->addWidget(keyboard);

  auto* engine = new QGroupBox(tr("Hangul composition"));
  auto* engine_form = new QFormLayout(engine);
  engine_form->setRowWrapPolicy(QFormLayout::WrapLongRows);
  const auto default_layout = tr("Layout default");
  order_ = AddChoice(engine_form, tr("&Jamo input order"),
                     {default_layout, tr("Initial, vowel, final"),
                      tr("Fill empty positions (모아치기)")});
  const auto compatibility = tr("Compatibility jamo (ㄱ)");
  const auto conjoining = tr("Conjoining jamo (with fillers)");
  isolated_jamo_ = AddChoice(engine_form, tr("Standalone jamo wh&ile typing"),
                             {default_layout, compatibility, conjoining});
  commit_isolated_jamo_ =
      AddChoice(engine_form, tr("Standalone jamo on &commit"),
                {tr("Same as while typing"), compatibility, conjoining});
  for (size_t i = 0; i < kEngineSwitches.size(); ++i) {
    engine_switches_[i] = AddChoice(engine_form, tr(kEngineSwitches[i].label),
                                    {default_layout, tr("Off"), tr("On")});
  }
  sections->addWidget(engine);

  auto* spacing = new QGroupBox(tr("No-space input"));
  auto* spacing_layout = new QFormLayout(spacing);
  spacing_layout->setRowWrapPolicy(QFormLayout::WrapLongRows);
  no_space_mode_ = new QCheckBox(tr("Start Korean input in no-space mode"));
  spacing_layout->addRow(no_space_mode_);
  no_space_toggle_ = AddChoice(
      spacing_layout, tr("Switch no-space mode"),
      {tr("Off"), tr("Ctrl+Alt+Shift+F6"), tr("Ctrl+Alt+Shift+Insert")});
  no_space_keys_ = AddChoice(
      spacing_layout, tr("Split caret, split and join"),
      {tr("Ctrl+Alt+Shift with F7, F8, F10 and F12"),
       tr("Ctrl+Alt+Shift with Home, End, Page Up and Page Down"), tr("Off")});
  respace_key_ = AddChoice(
      spacing_layout, tr("Respace committed text"),
      {tr("Ctrl+Shift+F11"), tr("Ctrl+Shift+Space"),
       tr("Ctrl+Alt+Shift+F11"), tr("Off")});
  auto* spacing_keys = new QLabel(
      tr("The switch shortcut applies to the current input field. The four "
         "editing keys move the split caret left or right, split, and join, "
         "in that order. Use left Alt and left Ctrl. Left/Right selects a "
         "segment and Shift+Left/Right resizes it. Space applies spacing, "
         "Enter commits, and Esc hides the preview spaces."));
  spacing_keys->setWordWrap(true);
  spacing_layout->addRow(spacing_keys);
  sections->addWidget(spacing);

  auto* suggestions = new QGroupBox(tr("Suggestions"));
  auto* suggestion_layout = new QVBoxLayout(suggestions);
  sections->addWidget(suggestions);

  auto* history = new QGroupBox(tr("History and privacy"));
  auto* history_layout = new QVBoxLayout(history);
  auto* history_form = new QFormLayout;
  history_form->setRowWrapPolicy(QFormLayout::WrapLongRows);
  history_layout->addLayout(history_form);
  history_policy_ = AddChoice(history_form, tr("&History policy"),
                              {tr("Allow suggestions and learning"),
                               tr("Read existing Hanja history only"),
                               tr("Disable suggestions and history")});
  auto* policy_help =
      new QLabel(tr("The history policy and incognito mode take priority over "
                    "the individual settings."));
  policy_help->setWordWrap(true);
  history_form->addRow(policy_help);
  sections->addWidget(history);
  for (size_t i = 0; i < kSettingSwitches.size(); ++i) {
    auto* checkbox = new QCheckBox(tr(kSettingSwitches[i].label));
    switches_[i] = checkbox;
    if (i < 2) {
      keyboard_form->addRow(checkbox);
    } else if (i < 10) {
      suggestion_layout->addWidget(checkbox);
    } else {
      history_layout->addWidget(checkbox);
    }
  }
  incognito_ = new QCheckBox(tr("Incognito mode"));
  history_layout->addWidget(incognito_);
  clear_history_ = new QPushButton(tr("Clear Korean history…"));
  history_layout->addWidget(clear_history_, 0, Qt::AlignLeft);
  sections->addStretch();
  setTabOrder(layout_, hangul_key_toggles_);
  setTabOrder(hangul_key_toggles_, shift_space_toggles_);
  setTabOrder(shift_space_toggles_, right_ctrl_toggles_);
  setTabOrder(right_ctrl_toggles_, switches_[0]);
  setTabOrder(switches_[0], switches_[1]);
  setTabOrder(switches_[1], order_);
  setTabOrder(order_, isolated_jamo_);
  setTabOrder(isolated_jamo_, commit_isolated_jamo_);
  setTabOrder(commit_isolated_jamo_, engine_switches_.front());
  for (size_t i = 1; i < engine_switches_.size(); ++i) {
    setTabOrder(engine_switches_[i - 1], engine_switches_[i]);
  }
  setTabOrder(engine_switches_.back(), no_space_mode_);
  setTabOrder(no_space_mode_, no_space_toggle_);
  setTabOrder(no_space_toggle_, no_space_keys_);
  setTabOrder(no_space_keys_, respace_key_);
  setTabOrder(respace_key_, switches_[2]);
  for (size_t i = 3; i < 10; ++i) {
    setTabOrder(switches_[i - 1], switches_[i]);
  }
  setTabOrder(switches_[9], history_policy_);
  setTabOrder(history_policy_, switches_[10]);
  setTabOrder(switches_[10], switches_[11]);
  setTabOrder(switches_[11], incognito_);
  setTabOrder(incognito_, clear_history_);
  // Scroll to the focused control during both forward and backward navigation.
  connect(qApp, &QApplication::focusChanged, scroll,
          [scroll, content](QWidget*, QWidget* focused) {
            if (focused && content->isAncestorOf(focused)) {
              scroll->ensureWidgetVisible(focused);
            }
          });
}

void KoreanSettingsPage::Load(
    const KoreanConfig& settings,
    config::Config::HistoryLearningLevel history_policy, bool incognito) {
  loaded_layout_ = settings.layout();
  layout_->setCurrentIndex(loaded_layout_);
  if (!settings.custom_layout_id().empty()) {
    const auto id = QString::fromStdString(settings.custom_layout_id());
    int index = layout_->findData(id);
    if (index < 0) {
      layout_->addItem(tr("Unavailable custom layout (%1)").arg(id), id);
      index = layout_->count() - 1;
    }
    layout_->setCurrentIndex(index);
  }
  const auto& options = settings.engine_options();
  order_->setCurrentIndex(options.order());
  isolated_jamo_->setCurrentIndex(options.isolated_jamo());
  commit_isolated_jamo_->setCurrentIndex(options.commit_isolated_jamo());
  for (size_t i = 0; i < kEngineSwitches.size(); ++i) {
    const auto& binding = kEngineSwitches[i];
    engine_switches_[i]->setCurrentIndex(
        (options.*binding.has)() ? 1 + (options.*binding.get)() : 0);
  }
  for (size_t i = 0; i < kSettingSwitches.size(); ++i) {
    switches_[i]->setChecked((settings.*kSettingSwitches[i].get)());
  }
  hangul_key_toggles_->setChecked(settings.hangul_key_toggles());
  shift_space_toggles_->setChecked(settings.shift_space_toggles());
  right_ctrl_toggles_->setChecked(settings.right_ctrl_toggles());
  incognito_->setChecked(incognito);
  no_space_mode_->setChecked(settings.no_space_mode());
  no_space_keys_->setCurrentIndex(settings.no_space_keys());
  no_space_toggle_->setCurrentIndex(settings.no_space_toggle());
  respace_key_->setCurrentIndex(settings.respace_key());
  history_policy_->setCurrentIndex(history_policy);
}

config::KoreanConfig::Layout KoreanSettingsPage::selected_layout() const {
  return layout_->currentData().toString().isEmpty()
             ? static_cast<KoreanConfig::Layout>(layout_->currentIndex())
             : loaded_layout_;
}

void KoreanSettingsPage::Save(const config::Config& initial,
                              config::Config* config) const {
  KoreanConfig edited;
  const auto id = layout_->currentData().toString();
  if (id.isEmpty()) {
    edited.set_layout(
        static_cast<KoreanConfig::Layout>(layout_->currentIndex()));
  } else {
    edited.set_layout(initial.korean_config().layout());
    edited.set_custom_layout_id(id.toStdString());
  }
  edited.set_no_space_mode(no_space_mode_->isChecked());
  edited.set_no_space_keys(
      static_cast<KoreanConfig::NoSpaceKeys>(no_space_keys_->currentIndex()));
  edited.set_no_space_toggle(static_cast<KoreanConfig::NoSpaceToggle>(
      no_space_toggle_->currentIndex()));
  edited.set_respace_key(
      static_cast<KoreanConfig::RespaceKey>(respace_key_->currentIndex()));
  auto* options = edited.mutable_engine_options();
  if (order_->currentIndex() == 0) {
    options->clear_order();
  } else {
    options->set_order(static_cast<Options::Order>(order_->currentIndex()));
  }
  if (isolated_jamo_->currentIndex() == 0) {
    options->clear_isolated_jamo();
  } else {
    options->set_isolated_jamo(
        static_cast<Options::IsolatedJamo>(isolated_jamo_->currentIndex()));
  }
  if (commit_isolated_jamo_->currentIndex() == 0) {
    options->clear_commit_isolated_jamo();
  } else {
    options->set_commit_isolated_jamo(static_cast<Options::IsolatedJamo>(
        commit_isolated_jamo_->currentIndex()));
  }
  for (size_t i = 0; i < kEngineSwitches.size(); ++i) {
    const int choice = engine_switches_[i]->currentIndex();
    const auto& binding = kEngineSwitches[i];
    if (choice == 0) {
      (options->*binding.clear)();
    } else {
      (options->*binding.set)(choice == 2);
    }
  }
  for (size_t i = 0; i < kSettingSwitches.size(); ++i) {
    (edited.*kSettingSwitches[i].set)(switches_[i]->isChecked());
  }
  edited.set_hangul_key_toggles(hangul_key_toggles_->isChecked());
  edited.set_shift_space_toggles(shift_space_toggles_->isChecked());
  edited.set_right_ctrl_toggles(right_ctrl_toggles_->isChecked());
  auto settings = config->korean_config();
  config::ApplyKoreanSettingsEdits(initial.korean_config(), edited, &settings);
  if (settings.SerializeAsString() !=
      config->korean_config().SerializeAsString()) {
    *config->mutable_korean_config() = std::move(settings);
  }
  const auto history_policy = static_cast<config::Config::HistoryLearningLevel>(
      history_policy_->currentIndex());
  if (initial.history_learning_level() != history_policy) {
    config->set_history_learning_level(history_policy);
  }
  if (initial.incognito_mode() != incognito_->isChecked()) {
    config->set_incognito_mode(incognito_->isChecked());
  }
}

}  // namespace mozc::gui
