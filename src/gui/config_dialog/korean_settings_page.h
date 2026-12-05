// Copyright 2026, mozc-ko contributors.
// SPDX-License-Identifier: BSD-3-Clause

#ifndef MOZC_GUI_CONFIG_DIALOG_KOREAN_SETTINGS_PAGE_H_
#define MOZC_GUI_CONFIG_DIALOG_KOREAN_SETTINGS_PAGE_H_

#include <QCoreApplication>
#include <QWidget>
#include <array>

#include "protocol/config.pb.h"

class QCheckBox;
class QComboBox;
class QPushButton;

namespace mozc::gui {

class KoreanSettingsPage : public QWidget {
  Q_DECLARE_TR_FUNCTIONS(KoreanSettingsPage)

 public:
  explicit KoreanSettingsPage(QWidget* parent);

  void Load(const config::KoreanConfig& settings,
            config::Config::HistoryLearningLevel history_policy,
            bool incognito);
  void Save(const config::Config& initial, config::Config* config) const;
  config::KoreanConfig::Layout selected_layout() const;

  QPushButton* clear_history_button() const { return clear_history_; }

 private:
  config::KoreanConfig::Layout loaded_layout_ = config::KoreanConfig::DUBEOLSIK;
  QComboBox* layout_;
  QComboBox* order_;
  QComboBox* isolated_jamo_;
  QComboBox* commit_isolated_jamo_;
  QComboBox* history_policy_;
  std::array<QComboBox*, 7> engine_switches_;
  std::array<QCheckBox*, 12> switches_;
  QCheckBox* hangul_key_toggles_;
  QCheckBox* shift_space_toggles_;
  QCheckBox* right_ctrl_toggles_;
  QCheckBox* no_space_mode_;
  QComboBox* no_space_toggle_;
  QComboBox* no_space_keys_;
  QComboBox* respace_key_;
  QCheckBox* incognito_;
  QPushButton* clear_history_;
};

}  // namespace mozc::gui

#endif  // MOZC_GUI_CONFIG_DIALOG_KOREAN_SETTINGS_PAGE_H_
