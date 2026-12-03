// Copyright 2026, mozc-ko contributors.
// SPDX-License-Identifier: BSD-3-Clause

#ifndef MOZC_GUI_DICTIONARY_TOOL_CONTEXT_MENU_SELECTION_H_
#define MOZC_GUI_DICTIONARY_TOOL_CONTEXT_MENU_SELECTION_H_

#include <QItemSelectionModel>
#include <QModelIndex>

namespace mozc::gui {

// Keep a multi-row selection when the menu was opened on one of its rows.
// Ctrl+arrow can move the current index without moving that selection.
inline void SelectContextMenuRow(QItemSelectionModel& selection,
                                 const QModelIndex& index) {
  if (!selection.rowIntersectsSelection(index.row(), index.parent())) {
    selection.setCurrentIndex(
        index, QItemSelectionModel::ClearAndSelect | QItemSelectionModel::Rows);
  }
}

}  // namespace mozc::gui

#endif  // MOZC_GUI_DICTIONARY_TOOL_CONTEXT_MENU_SELECTION_H_
