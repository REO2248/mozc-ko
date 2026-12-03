// Copyright 2026, mozc-ko contributors.
// SPDX-License-Identifier: BSD-3-Clause

#include <windows.h>

#include <oleauto.h>
#include <uiautomation.h>
#include <wil/com.h>
#include <wil/resource.h>

#include <cstdint>
#include <string>
#include <thread>
#include <utility>

#include "base/win32/scoped_com.h"
#include "protocol/candidate_window.pb.h"
#include "renderer/win32/candidate_window.h"
#include "renderer/win32/text_renderer.h"
#include "testing/gunit.h"

namespace mozc::renderer::win32 {
namespace {

template <class Client>
void InspectWithUiaClient(Client client) {
  // A UIA client inspecting its own process must run in a separate MTA.
  wil::unique_handle done(::CreateEvent(nullptr, TRUE, FALSE, nullptr));
  ASSERT_TRUE(done);
  std::thread worker([&] {
    const auto signal_done = wil::scope_exit([&] { ::SetEvent(done.get()); });
    ASSERT_TRUE(SUCCEEDED(::CoInitializeEx(nullptr, COINIT_MULTITHREADED)));
    const auto uninitialize = wil::scope_exit([] { ::CoUninitialize(); });
    client();
  });
  HANDLE wait_handle = done.get();
  DWORD index = 0;
  const HRESULT hr = ::CoWaitForMultipleHandles(
      COWAIT_DISPATCH_CALLS | COWAIT_DISPATCH_WINDOW_MESSAGES, INFINITE, 1,
      &wait_handle, &index);
  worker.join();
  ASSERT_TRUE(SUCCEEDED(hr));
}

void CheckView(HWND hwnd, int selected_row, int first_position) {
  wil::com_ptr_nothrow<IUIAutomation> automation;
  ASSERT_TRUE(SUCCEEDED(::CoCreateInstance(__uuidof(CUIAutomation), nullptr,
                                           CLSCTX_INPROC_SERVER,
                                           IID_PPV_ARGS(automation.put()))));
  wil::com_ptr_nothrow<IUIAutomationElement> list;
  ASSERT_TRUE(SUCCEEDED(automation->ElementFromHandle(hwnd, list.put())));
  ASSERT_TRUE(list);
  CONTROLTYPEID type = 0;
  ASSERT_EQ(list->get_CurrentControlType(&type), S_OK);
  EXPECT_EQ(type, UIA_ListControlTypeId);
  wil::unique_bstr id;
  ASSERT_EQ(list->get_CurrentAutomationId(id.put()), S_OK);
  EXPECT_STREQ(id.get(), L"MozcCandidates");
  BOOL has_focus = TRUE;
  ASSERT_EQ(list->get_CurrentHasKeyboardFocus(&has_focus), S_OK);
  EXPECT_FALSE(has_focus);

  wil::com_ptr_nothrow<IUIAutomationTreeWalker> walker;
  ASSERT_EQ(automation->get_ControlViewWalker(walker.put()), S_OK);
  wil::com_ptr_nothrow<IUIAutomationElement> item;
  ASSERT_EQ(walker->GetFirstChildElement(list.get(), item.put()), S_OK);
  RECT last{};
  for (int i = 0; i < 2; ++i) {
    ASSERT_TRUE(item);
    ASSERT_EQ(item->get_CurrentControlType(&type), S_OK);
    EXPECT_EQ(type, UIA_ListItemControlTypeId);
    wil::unique_bstr name, help, key;
    ASSERT_EQ(item->get_CurrentName(name.put()), S_OK);
    ASSERT_EQ(item->get_CurrentHelpText(help.put()), S_OK);
    ASSERT_EQ(item->get_CurrentAcceleratorKey(key.put()), S_OK);
    EXPECT_STREQ(name.get(),
                 i == 0 ? L"水, 뜻: 물, 음: 수" : L"手, 뜻: 손, 음: 수");
    EXPECT_STREQ(help.get(), i == 0 ? L"뜻: 물, 음: 수" : L"뜻: 손, 음: 수");
    EXPECT_STREQ(key.get(), i == 0 ? L"1" : L"2");
    wil::unique_variant position;
    ASSERT_EQ(
        item->GetCurrentPropertyValue(UIA_PositionInSetPropertyId, &position),
        S_OK);
    ASSERT_EQ(position.vt, VT_I4);
    EXPECT_EQ(position.lVal, first_position + i);
    wil::unique_variant size;
    ASSERT_EQ(item->GetCurrentPropertyValue(UIA_SizeOfSetPropertyId, &size),
              S_OK);
    ASSERT_EQ(size.vt, VT_I4);
    EXPECT_EQ(size.lVal, 4);
    RECT bounds{};
    ASSERT_EQ(item->get_CurrentBoundingRectangle(&bounds), S_OK);
    EXPECT_GT(bounds.right, bounds.left);
    EXPECT_GT(bounds.bottom, bounds.top);
    if (i != 0) {
      EXPECT_GE(bounds.top, last.bottom);
    }
    last = bounds;

    wil::com_ptr_nothrow<IUIAutomationSelectionItemPattern> selection_item;
    ASSERT_EQ(item->GetCurrentPatternAs(UIA_SelectionItemPatternId,
                                        IID_PPV_ARGS(selection_item.put())),
              S_OK);
    BOOL is_selected = FALSE;
    ASSERT_EQ(selection_item->get_CurrentIsSelected(&is_selected), S_OK);
    EXPECT_EQ(is_selected != FALSE, i == selected_row);
    wil::com_ptr_nothrow<IUIAutomationElement> next;
    ASSERT_EQ(walker->GetNextSiblingElement(item.get(), next.put()), S_OK);
    item = std::move(next);
  }
  EXPECT_FALSE(item);

  wil::com_ptr_nothrow<IUIAutomationSelectionPattern> selection;
  ASSERT_EQ(list->GetCurrentPatternAs(UIA_SelectionPatternId,
                                      IID_PPV_ARGS(selection.put())),
            S_OK);
  wil::com_ptr_nothrow<IUIAutomationElementArray> selected;
  ASSERT_EQ(selection->GetCurrentSelection(selected.put()), S_OK);
  ASSERT_TRUE(selected);
  int length = -1;
  ASSERT_EQ(selected->get_Length(&length), S_OK);
  EXPECT_EQ(length, selected_row == -1 ? 0 : 1);
  if (length == 1) {
    wil::com_ptr_nothrow<IUIAutomationElement> selected_item;
    ASSERT_EQ(selected->GetElement(0, selected_item.put()), S_OK);
    wil::unique_variant position;
    ASSERT_EQ(selected_item->GetCurrentPropertyValue(
                  UIA_PositionInSetPropertyId, &position),
              S_OK);
    ASSERT_EQ(position.vt, VT_I4);
    EXPECT_EQ(position.lVal, first_position + selected_row);
  }
}

TEST(CandidateAccessibilityTest, UiaClientReadsAnnotatedListAndSelection) {
  const ScopedCOMInitializer com;
  ASSERT_TRUE(SUCCEEDED(com.error_code()));
  auto renderer = TextRenderer::Create(USER_DEFAULT_SCREEN_DPI);
  ASSERT_TRUE(renderer);
  CandidateWindow window(renderer.get());
  ASSERT_TRUE(window.Create(nullptr));
  commands::CandidateWindow candidates;
  candidates.set_category(commands::CONVERSION);
  candidates.set_size(4);
  candidates.set_focused_index(0);
  auto* water = candidates.add_candidate();
  water->set_value("水");
  water->set_index(0);
  water->mutable_annotation()->set_description("뜻: 물, 음: 수");
  water->mutable_annotation()->set_shortcut("1");
  auto* hand = candidates.add_candidate();
  hand->set_value("手");
  hand->set_index(1);
  hand->mutable_annotation()->set_description("뜻: 손, 음: 수");
  hand->mutable_annotation()->set_shortcut("2");
  const HWND hwnd = window.m_hWnd;
  // Simulate the DPI passed by WindowManager, without changing OS settings.
  int previous_height = 0;
  for (uint32_t dpi : {96, 120, 144, 168, 192}) {
    SCOPED_TRACE(dpi);
    renderer->OnDpiChanged(dpi);
    window.UpdateDpi(dpi);
    window.UpdateLayout(candidates);
    const Size size = window.GetLayoutSize();
    EXPECT_GT(size.height, previous_height);
    RecordProperty("height_px_at_" + std::to_string(dpi) + "_dpi", size.height);
    previous_height = size.height;
    ASSERT_TRUE(window.SetWindowPos(HWND_TOPMOST, 40, 40, size.width,
                                    size.height,
                                    SWP_NOACTIVATE | SWP_SHOWWINDOW));
    InspectWithUiaClient([&] { CheckView(hwnd, 0, 1); });
  }
  // Changing page changes the reported global position. Clearing focus
  // represents the unarmed-suggestion case.
  water->set_index(2);
  hand->set_index(3);
  candidates.set_focused_index(3);
  window.UpdateLayout(candidates);
  InspectWithUiaClient([&] { CheckView(hwnd, 1, 3); });
  candidates.clear_focused_index();
  window.UpdateLayout(candidates);
  InspectWithUiaClient([&] { CheckView(hwnd, -1, 3); });
  EXPECT_TRUE(window.DestroyWindow());
}

}  // namespace
}  // namespace mozc::renderer::win32
