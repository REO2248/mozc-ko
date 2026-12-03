// Copyright 2010-2021, Google Inc.
// All rights reserved.
//
// Redistribution and use in source and binary forms, with or without
// modification, are permitted provided that the following conditions are
// met:
//
//     * Redistributions of source code must retain the above copyright
// notice, this list of conditions and the following disclaimer.
//     * Redistributions in binary form must reproduce the above
// copyright notice, this list of conditions and the following disclaimer
// in the documentation and/or other materials provided with the
// distribution.
//     * Neither the name of Google Inc. nor the names of its
// contributors may be used to endorse or promote products derived from
// this software without specific prior written permission.
//
// THIS SOFTWARE IS PROVIDED BY THE COPYRIGHT HOLDERS AND CONTRIBUTORS
// "AS IS" AND ANY EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT
// LIMITED TO, THE IMPLIED WARRANTIES OF MERCHANTABILITY AND FITNESS FOR
// A PARTICULAR PURPOSE ARE DISCLAIMED. IN NO EVENT SHALL THE COPYRIGHT
// OWNER OR CONTRIBUTORS BE LIABLE FOR ANY DIRECT, INDIRECT, INCIDENTAL,
// SPECIAL, EXEMPLARY, OR CONSEQUENTIAL DAMAGES (INCLUDING, BUT NOT
// LIMITED TO, PROCUREMENT OF SUBSTITUTE GOODS OR SERVICES; LOSS OF USE,
// DATA, OR PROFITS; OR BUSINESS INTERRUPTION) HOWEVER CAUSED AND ON ANY
// THEORY OF LIABILITY, WHETHER IN CONTRACT, STRICT LIABILITY, OR TORT
// (INCLUDING NEGLIGENCE OR OTHERWISE) ARISING IN ANY WAY OUT OF THE USE
// OF THIS SOFTWARE, EVEN IF ADVISED OF THE POSSIBILITY OF SUCH DAMAGE.

#include "gui/dictionary_tool/import_dialog.h"

#include <QFileDialog>
#include <QtGui>

#include "base/port.h"
#include "client/user_dictionary/user_dictionary_importer.h"
#include "gui/base/util.h"

namespace mozc {
namespace gui {

QString DictionaryImportFormatName(user_dictionary::IMEType format) {
  using namespace user_dictionary;
  switch (format) {
    case MOZC:
      return QObject::tr("Mozc / TSV");
    case KOREAN_TSV:
      return QObject::tr("Korean TSV");
    case KOREAN_TWO_COLUMN:
      return QObject::tr("Two-column exchange text");
    case NALGAESET:
      return QObject::tr("날개셋 (modern Hangul readings)");
    case MSIME:
      return QObject::tr("Microsoft Japanese IME");
    case ATOK:
      return QObject::tr("ATOK");
    case KOTOERI:
      return QObject::tr("Kotoeri");
    case GBOARD_V1:
      return QObject::tr("Gboard");
    case IME_AUTO_DETECT:
      return QObject::tr("Auto detection");
    default:
      return QObject::tr("Unknown format");
  }
}

QString DictionaryImportEncodingName(user_dictionary::EncodingType encoding) {
  using namespace user_dictionary;
  switch (encoding) {
    case UTF8:
      return QStringLiteral("UTF-8");
    case UTF16:
      return QStringLiteral("UTF-16LE");
    case UTF16_BE:
      return QStringLiteral("UTF-16BE");
    case CP949:
      return QStringLiteral("CP949");
    case SHIFT_JIS:
      return QStringLiteral("Shift JIS");
    default:
      return QObject::tr("Auto detection");
  }
}

ImportDialog::ImportDialog(QWidget* parent)
    : QDialog(parent,
              // To disable context help on Windows.
              Qt::WindowTitleHint | Qt::WindowSystemMenuHint) {
  setupUi(this);

  if constexpr (port::IsAppleBase()) {
    layout()->setContentsMargins(8, 12, 8, 8);
  }

  // Initialize combo boxes for lists of IMEs and character encodings.
  using namespace user_dictionary;
  for (const auto format :
       {IME_AUTO_DETECT, MOZC, KOREAN_TSV, KOREAN_TWO_COLUMN, NALGAESET, MSIME,
        ATOK, KOTOERI}) {
    ime_combobox_->addItem(DictionaryImportFormatName(format),
                           static_cast<int>(format));
  }

  for (const auto encoding :
       {ENCODING_AUTO_DETECT, UTF8, UTF16, UTF16_BE, CP949, SHIFT_JIS}) {
    if (encoding != CP949 || port::IsWindows()) {
      encoding_combobox_->addItem(DictionaryImportEncodingName(encoding),
                                  static_cast<int>(encoding));
    }
  }
  encoding_combobox_->setToolTip(
      tr("Use CP949 for Korean legacy files. Select UTF-16LE or UTF-16BE "
         "explicitly for UTF-16 files without a byte order mark."));

  QPushButton* button = buttonbox_->button(QDialogButtonBox::Ok);
  if (button != nullptr) {
    button->setText(tr("Import"));
  }

  // Signals and slots to connect buttons and actions.
  connect(select_file_pushbutton_, SIGNAL(clicked()), this, SLOT(SelectFile()));

  connect(buttonbox_, SIGNAL(clicked(QAbstractButton*)), this,
          SLOT(Clicked(QAbstractButton*)));

  // Signals and slots to manage availability of GUI components.
  connect(file_name_lineedit_, SIGNAL(textChanged(const QString&)), this,
          SLOT(OnFormValueChanged()));
  connect(dic_name_lineedit_, SIGNAL(textChanged(const QString&)), this,
          SLOT(OnFormValueChanged()));

  GuiUtil::ReplaceWidgetLabels(this);
}

QString ImportDialog::file_name() const { return file_name_lineedit_->text(); }

QString ImportDialog::dic_name() const { return dic_name_lineedit_->text(); }

user_dictionary::IMEType ImportDialog::ime_type() const {
  return static_cast<user_dictionary::IMEType>(
      ime_combobox_->itemData(ime_combobox_->currentIndex()).toInt());
}

user_dictionary::EncodingType ImportDialog::encoding_type() const {
  return static_cast<user_dictionary::EncodingType>(
      encoding_combobox_->itemData(encoding_combobox_->currentIndex()).toInt());
}

int ImportDialog::ExecInCreateMode() {
  mode_ = CREATE;
  Reset();
  return exec();
}

int ImportDialog::ExecInAppendMode() {
  mode_ = APPEND;
  Reset();
  return exec();
}

bool ImportDialog::IsAcceptButtonEnabled() const {
  const bool is_enabled =
      (mode_ == CREATE && !file_name_lineedit_->text().isEmpty() &&
       !dic_name_lineedit_->text().isEmpty()) ||
      (mode_ == APPEND && !file_name_lineedit_->text().isEmpty());
  return is_enabled;
}

void ImportDialog::OnFormValueChanged() {
  QPushButton* button = buttonbox_->button(QDialogButtonBox::Ok);
  if (button != nullptr) {
    button->setEnabled(IsAcceptButtonEnabled());
  }
}

void ImportDialog::Reset() {
  file_name_lineedit_->clear();
  dic_name_lineedit_->clear();
  ime_combobox_->setCurrentIndex(0);
  encoding_combobox_->setCurrentIndex(0);

  if (mode_ == CREATE) {
    dic_name_lineedit_->show();
    dic_name_label_->show();
  } else {
    dic_name_lineedit_->hide();
    dic_name_label_->hide();
  }

  OnFormValueChanged();
  file_name_lineedit_->setFocus();
}

void ImportDialog::SelectFile() {
  const QString initial_path = file_name_lineedit_->text().isEmpty()
                                   ? QDir::homePath()
                                   : file_name_lineedit_->text();
  const QString filename = QFileDialog::getOpenFileName(
      this, tr("Import dictionary"), initial_path,
      tr("Text Files (*.txt *.tsv);;All Files (*)"));
  if (filename.isEmpty()) {
    return;
  }
  file_name_lineedit_->setText(QDir::toNativeSeparators(filename));
}

void ImportDialog::Clicked(QAbstractButton* button) {
  switch (buttonbox_->buttonRole(button)) {
    case QDialogButtonBox::AcceptRole:
      if (IsAcceptButtonEnabled()) {
        accept();
      }
      break;
    case QDialogButtonBox::RejectRole:
      reject();
      break;
    default:
      break;
  }
}
}  // namespace gui
}  // namespace mozc
