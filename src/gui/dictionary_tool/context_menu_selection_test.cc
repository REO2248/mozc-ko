// Copyright 2026, mozc-ko contributors.
// SPDX-License-Identifier: BSD-3-Clause

#include "gui/dictionary_tool/context_menu_selection.h"

#include <QItemSelectionModel>
#include <QStandardItemModel>

#include "testing/gunit.h"

namespace mozc::gui {
namespace {

TEST(ContextMenuSelectionTest, CtrlArrowTargetReplacesUnrelatedSelection) {
  QStandardItemModel model(3, 4);
  QItemSelectionModel selection(&model);
  selection.select(model.index(0, 1), QItemSelectionModel::Select);
  selection.setCurrentIndex(model.index(1, 2), QItemSelectionModel::NoUpdate);
  SelectContextMenuRow(selection, selection.currentIndex());
  EXPECT_EQ(selection.selectedRows(), QModelIndexList{model.index(1, 0)});
  EXPECT_FALSE(selection.rowIntersectsSelection(0, {}));
}

TEST(ContextMenuSelectionTest, ContextMenuOnSelectedRowKeepsMultiselection) {
  QStandardItemModel model(3, 4);
  QItemSelectionModel selection(&model);
  selection.select(model.index(0, 0), QItemSelectionModel::Select);
  selection.select(model.index(2, 1), QItemSelectionModel::Select);
  SelectContextMenuRow(selection, model.index(2, 2));
  EXPECT_EQ(selection.selectedIndexes().size(), 2);
  EXPECT_TRUE(selection.rowIntersectsSelection(0, {}));
  EXPECT_TRUE(selection.rowIntersectsSelection(2, {}));
}

TEST(ContextMenuSelectionTest, DictionaryListFollowsCurrentItem) {
  QStandardItemModel model(2, 1);
  QItemSelectionModel selection(&model);
  selection.setCurrentIndex(model.index(0, 0), QItemSelectionModel::Select);
  selection.setCurrentIndex(model.index(1, 0), QItemSelectionModel::NoUpdate);
  SelectContextMenuRow(selection, selection.currentIndex());
  EXPECT_EQ(selection.selectedRows(), QModelIndexList{model.index(1, 0)});
}

}  // namespace
}  // namespace mozc::gui
