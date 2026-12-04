// Copyright 2026, mozc-ko contributors.
// SPDX-License-Identifier: BSD-3-Clause

#include <windows.h>

#include <oleauto.h>
#include <uiautomation.h>
#include <wil/com.h>
#include <wil/resource.h>
#include <wrl/implements.h>

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <cstdlib>
#include <deque>
#include <mutex>
#include <string>
#include <string_view>
#include <thread>
#include <utility>

#include "base/const.h"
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

// A receiver window on another thread that keeps its queue responsive but
// delays the cancel handshake past the renderer's timeout.
constexpr DWORD kStepTimeoutMs = 8000;

class BlockingReceiver {
 public:
  explicit BlockingReceiver(DWORD delay_ms) : delay_ms_(delay_ms) {}
  ~BlockingReceiver() { Stop(); }

  bool Start() {
    ready_.reset(::CreateEventW(nullptr, TRUE, FALSE, nullptr));
    if (!ready_) {
      return false;
    }
    thread_ = std::thread([this] { Run(); });
    return ::WaitForSingleObject(ready_.get(), kStepTimeoutMs) == WAIT_OBJECT_0;
  }

  void Stop() {
    if (window_) {
      ::PostMessageW(window_, WM_CLOSE, 0, 0);
    }
    if (thread_.joinable()) {
      thread_.join();
    }
  }

  HWND window() const { return window_; }
  int messages() const { return messages_.load(); }

 private:
  static LRESULT CALLBACK WndProc(HWND hwnd, UINT message, WPARAM wparam,
                                  LPARAM lparam) {
    auto* self = reinterpret_cast<BlockingReceiver*>(
        ::GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    if (message == WM_NCCREATE) {
      const auto* create = reinterpret_cast<const CREATESTRUCTW*>(lparam);
      self = static_cast<BlockingReceiver*>(create->lpCreateParams);
      ::SetWindowLongPtrW(hwnd, GWLP_USERDATA,
                          reinterpret_cast<LONG_PTR>(self));
    }
    if (self == nullptr) {
      return ::DefWindowProcW(hwnd, message, wparam, lparam);
    }
    if (message == WM_CLOSE) {
      ::DestroyWindow(hwnd);
      return 0;
    }
    if (message == WM_DESTROY) {
      ::PostQuitMessage(0);
      return 0;
    }
    if (message == self->cancel_message_) {
      ++self->messages_;
      ::Sleep(self->delay_ms_);
      return 0;
    }
    return ::DefWindowProcW(hwnd, message, wparam, lparam);
  }

  void Run() {
    cancel_message_ = ::RegisterWindowMessageW(kHanjaRendererCancel);
    WNDCLASSW window_class{};
    window_class.lpfnWndProc = WndProc;
    window_class.hInstance = ::GetModuleHandleW(nullptr);
    window_class.lpszClassName = L"MozcKoBlockingCancelReceiver";
    ::RegisterClassW(&window_class);
    window_ =
        ::CreateWindowExW(0, window_class.lpszClassName, L"", 0, 0, 0, 0, 0,
                          HWND_MESSAGE, nullptr, window_class.hInstance, this);
    ::SetEvent(ready_.get());
    MSG message{};
    while (::GetMessageW(&message, nullptr, 0, 0) > 0) {
      ::TranslateMessage(&message);
      ::DispatchMessageW(&message);
    }
    window_ = nullptr;
  }

  const DWORD delay_ms_;
  wil::unique_handle ready_;
  std::thread thread_;
  HWND window_ = nullptr;
  UINT cancel_message_ = 0;
  std::atomic<int> messages_{0};
};

void CheckView(HWND hwnd, int selected_row, int first_position,
               const Rect& rendered_selection) {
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

    if (i == selected_row) {
      EXPECT_EQ(bounds.left, rendered_selection.Left());
      EXPECT_EQ(bounds.top, rendered_selection.Top());
      EXPECT_EQ(bounds.right, rendered_selection.Right());
      EXPECT_EQ(bounds.bottom, rendered_selection.Bottom());
    }
    wil::unique_variant selection_pattern;
    ASSERT_EQ(
        item->GetCurrentPropertyValue(
            UIA_IsSelectionItemPatternAvailablePropertyId, &selection_pattern),
        S_OK);
    ASSERT_EQ(selection_pattern.vt, VT_BOOL);
    EXPECT_EQ(selection_pattern.boolVal, VARIANT_FALSE);
    wil::com_ptr_nothrow<IUIAutomationElement> next;
    ASSERT_EQ(walker->GetNextSiblingElement(item.get(), next.put()), S_OK);
    item = std::move(next);
  }
  EXPECT_FALSE(item);

  wil::com_ptr_nothrow<IUIAutomationValuePattern> selection;
  ASSERT_EQ(list->GetCurrentPatternAs(UIA_ValuePatternId,
                                      IID_PPV_ARGS(selection.put())),
            S_OK);
  ASSERT_TRUE(selection);
  BOOL read_only = FALSE;
  ASSERT_EQ(selection->get_CurrentIsReadOnly(&read_only), S_OK);
  EXPECT_TRUE(read_only);
  wil::unique_bstr selected;
  ASSERT_EQ(selection->get_CurrentValue(selected.put()), S_OK);
  EXPECT_STREQ(selected.get(), selected_row == -1  ? L""
                               : selected_row == 0 ? L"水, 뜻: 물, 음: 수"
                                                   : L"手, 뜻: 손, 음: 수");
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
    const Rect rendered_selection = window.GetSelectionRectInScreenCord();
    InspectWithUiaClient([&] { CheckView(hwnd, 0, 1, rendered_selection); });
  }
  // Changing page changes the reported global position. Clearing focus
  // represents the unarmed-suggestion case.
  water->set_index(2);
  hand->set_index(3);
  candidates.set_focused_index(3);
  window.UpdateLayout(candidates);
  const Rect rendered_selection = window.GetSelectionRectInScreenCord();
  InspectWithUiaClient([&] { CheckView(hwnd, 1, 3, rendered_selection); });
  candidates.clear_focused_index();
  window.UpdateLayout(candidates);
  InspectWithUiaClient([&] { CheckView(hwnd, -1, 3, Rect()); });
  EXPECT_TRUE(window.DestroyWindow());
}

// A client that keeps calling Close must not be able to stall the renderer's
// STA once the TIP cancellation handshake has timed out.
TEST(CandidateAccessibilityTest, CloseCooldownAfterHungReceiver) {
  const ScopedCOMInitializer com;
  ASSERT_TRUE(SUCCEEDED(com.error_code()));
  auto renderer = TextRenderer::Create(USER_DEFAULT_SCREEN_DPI);
  ASSERT_TRUE(renderer);
  CandidateWindow window(renderer.get());
  ASSERT_TRUE(window.Create(nullptr));
  commands::CandidateWindow candidates;
  candidates.set_category(commands::CONVERSION);
  candidates.set_size(1);
  auto* water = candidates.add_candidate();
  water->set_value("水");
  water->set_index(0);
  candidates.set_focused_index(0);
  window.UpdateLayout(candidates);
  const Size size = window.GetLayoutSize();
  ASSERT_TRUE(window.SetWindowPos(HWND_TOPMOST, 40, 40, size.width, size.height,
                                  SWP_NOACTIVATE | SWP_SHOWWINDOW));
  BlockingReceiver receiver(400);
  ASSERT_TRUE(receiver.Start());
  const HWND hwnd = window.m_hWnd;
  ::SetPropW(hwnd, kHanjaVisibleReceiver, receiver.window());
  ::SetPropW(hwnd, kHanjaVisibleToken,
             reinterpret_cast<HANDLE>(static_cast<uintptr_t>(1)));
  const auto clean_up = wil::scope_exit([&] {
    ::RemovePropW(hwnd, kHanjaVisibleReceiver);
    ::RemovePropW(hwnd, kHanjaVisibleToken);
    receiver.Stop();
    window.DestroyWindow();
  });

  InspectWithUiaClient([&] {
    wil::com_ptr_nothrow<IUIAutomation> automation;
    ASSERT_TRUE(SUCCEEDED(::CoCreateInstance(__uuidof(CUIAutomation), nullptr,
                                             CLSCTX_INPROC_SERVER,
                                             IID_PPV_ARGS(automation.put()))));
    wil::com_ptr_nothrow<IUIAutomationElement> list;
    ASSERT_TRUE(SUCCEEDED(automation->ElementFromHandle(hwnd, list.put())));
    wil::com_ptr_nothrow<IUIAutomationWindowPattern> window_pattern;
    ASSERT_EQ(list->GetCurrentPatternAs(UIA_WindowPatternId,
                                        IID_PPV_ARGS(window_pattern.put())),
              S_OK);
    ASSERT_TRUE(window_pattern);
    const auto measure = [&] {
      const auto start = std::chrono::steady_clock::now();
      EXPECT_EQ(window_pattern->Close(), UIA_E_INVALIDOPERATION);
      return std::chrono::duration_cast<std::chrono::milliseconds>(
                 std::chrono::steady_clock::now() - start)
          .count();
    };
    const auto first = measure();
    const auto second = measure();
    RecordProperty("first_close_ms", std::to_string(first));
    RecordProperty("second_close_ms", std::to_string(second));
    // The first call waits for the whole handshake timeout. The retry is
    // refused immediately instead of blocking the STA for another timeout.
    EXPECT_GE(first, 180);
    EXPECT_LT(second, 100);
    EXPECT_TRUE(::IsWindowVisible(hwnd));
  });
  EXPECT_EQ(receiver.messages(), 1);
}

// The client runs in a second process, so this also exercises UIA's event
// routing and COM marshaling across the popup's process boundary.
constexpr UINT kClientStep = WM_APP + 1;
constexpr wchar_t kWater[] = L"水, 뜻: 물, 음: 수";
constexpr wchar_t kHand[] = L"手, 뜻: 손, 음: 수";

enum Step : WPARAM {
  kPublish,
  kMove,
  kPage,
  kUnselect,
  kBurst,
  kDismiss,
  kReopen,
  kDestroy
};

class NotificationHandler final
    : public Microsoft::WRL::RuntimeClass<
          Microsoft::WRL::RuntimeClassFlags<Microsoft::WRL::ClassicCom>,
          IUIAutomationNotificationEventHandler> {
 public:
  STDMETHODIMP HandleNotificationEvent(IUIAutomationElement*, NotificationKind,
                                       NotificationProcessing processing,
                                       BSTR display, BSTR activity) override {
    std::lock_guard lock(mutex_);
    messages_.emplace_back(display ? display : L"");
    EXPECT_EQ(processing, NotificationProcessing_MostRecent);
    EXPECT_STREQ(activity, L"MozcCandidateSelection");
    ready_.notify_all();
    return S_OK;
  }

  std::wstring Next() {
    std::unique_lock lock(mutex_);
    if (!ready_.wait_for(lock, std::chrono::milliseconds(kStepTimeoutMs),
                         [&] { return !messages_.empty(); })) {
      ADD_FAILURE() << "No UIA notification arrived";
      return {};
    }
    std::wstring message = std::move(messages_.front());
    messages_.pop_front();
    return message;
  }

  void ExpectQuiet() {
    std::unique_lock lock(mutex_);
    EXPECT_FALSE(ready_.wait_for(lock, std::chrono::milliseconds(150),
                                 [&] { return !messages_.empty(); }));
  }

 private:
  std::mutex mutex_;
  std::condition_variable ready_;
  std::deque<std::wstring> messages_;
};

void RunNotificationClient(DWORD parent_thread, HWND hwnd, HANDLE ack) {
  ASSERT_TRUE(SUCCEEDED(::CoInitializeEx(nullptr, COINIT_MULTITHREADED)));
  const auto uninitialize = wil::scope_exit([] { ::CoUninitialize(); });
  wil::com_ptr_nothrow<IUIAutomation5> automation;
  ASSERT_EQ(
      ::CoCreateInstance(__uuidof(CUIAutomation8), nullptr,
                         CLSCTX_INPROC_SERVER, IID_PPV_ARGS(automation.put())),
      S_OK);
  wil::com_ptr_nothrow<IUIAutomationElement> list;
  ASSERT_EQ(automation->ElementFromHandle(hwnd, list.put()), S_OK);
  ASSERT_TRUE(list);
  wil::com_ptr_nothrow<IUIAutomationWindowPattern> window_pattern;
  EXPECT_EQ(list->GetCurrentPatternAs(UIA_WindowPatternId,
                                      IID_PPV_ARGS(window_pattern.put())),
            S_OK);
  EXPECT_TRUE(window_pattern);
  if (window_pattern) {
    BOOL topmost = FALSE;
    EXPECT_EQ(window_pattern->get_CurrentIsTopmost(&topmost), S_OK);
    EXPECT_TRUE(topmost);
    // Standalone candidate windows have no TIP receiver to cancel. The close
    // must fail without hiding the list that the rest of this test inspects.
    EXPECT_EQ(window_pattern->Close(), UIA_E_INVALIDOPERATION);
    EXPECT_TRUE(::IsWindowVisible(hwnd));
  }
  wil::com_ptr_nothrow<IUIAutomationTreeWalker> walker;
  ASSERT_EQ(automation->get_ControlViewWalker(walker.put()), S_OK);
  auto first_row = [&] {
    wil::com_ptr_nothrow<IUIAutomationElement> row;
    EXPECT_EQ(walker->GetFirstChildElement(list.get(), row.put()), S_OK);
    return row;
  };
  auto original_row = first_row();
  ASSERT_TRUE(original_row);
  auto handler = Microsoft::WRL::Make<NotificationHandler>();
  ASSERT_TRUE(handler);
  ASSERT_EQ(automation->AddNotificationEventHandler(
                list.get(), TreeScope_Element, nullptr, handler.Get()),
            S_OK);
  const auto unsubscribe = wil::scope_exit([&] {
    automation->RemoveNotificationEventHandler(list.get(), handler.Get());
  });

  auto advance = [&](Step step) {
    return ::PostThreadMessageW(parent_thread, kClientStep, step, 0) &&
           ::WaitForSingleObject(ack, kStepTimeoutMs) == WAIT_OBJECT_0;
  };

  ASSERT_TRUE(advance(kPublish));
  EXPECT_EQ(handler->Next(), kWater);
  ASSERT_TRUE(advance(kMove));
  EXPECT_EQ(handler->Next(), kHand);
  wil::unique_bstr name;
  EXPECT_EQ(original_row->get_CurrentName(name.put()), S_OK);
  EXPECT_STREQ(name.get(), kWater);
  ASSERT_TRUE(advance(kPage));
  EXPECT_EQ(handler->Next(), kWater);
  EXPECT_EQ(original_row->get_CurrentName(name.put()),
            UIA_E_ELEMENTNOTAVAILABLE);
  ASSERT_TRUE(advance(kUnselect));
  const auto unselected = handler->Next();
  EXPECT_FALSE(unselected.empty());
  EXPECT_NE(unselected, kWater);
  EXPECT_NE(unselected, kHand);
  auto row_before_dismiss = first_row();
  ASSERT_TRUE(row_before_dismiss);
  ASSERT_TRUE(advance(kBurst));
  EXPECT_EQ(handler->Next(), kHand);
  handler->ExpectQuiet();
  ASSERT_TRUE(advance(kDismiss));
  const auto dismissal = handler->Next();
  EXPECT_FALSE(dismissal.empty());
  EXPECT_NE(dismissal, unselected);
  EXPECT_NE(dismissal, kWater);
  EXPECT_NE(dismissal, kHand);
  handler->ExpectQuiet();
  EXPECT_EQ(row_before_dismiss->get_CurrentName(name.put()),
            UIA_E_ELEMENTNOTAVAILABLE);
  ASSERT_TRUE(advance(kReopen));
  EXPECT_EQ(handler->Next(), kWater);
  EXPECT_EQ(row_before_dismiss->get_CurrentName(name.put()),
            UIA_E_ELEMENTNOTAVAILABLE);
  auto row_before_destroy = first_row();
  ASSERT_TRUE(row_before_destroy);
  ASSERT_TRUE(advance(kDestroy));
  EXPECT_EQ(row_before_destroy->get_CurrentName(name.put()),
            UIA_E_ELEMENTNOTAVAILABLE);
}

TEST(CandidateAccessibilityTest, NotifiesExternalClientAndInvalidatesOldRows) {
  const ScopedCOMInitializer com;
  ASSERT_TRUE(SUCCEEDED(com.error_code()));
  auto renderer = TextRenderer::Create(USER_DEFAULT_SCREEN_DPI);
  ASSERT_TRUE(renderer);
  CandidateWindow window(renderer.get());
  ASSERT_TRUE(window.Create(nullptr));
  commands::CandidateWindow candidates;
  candidates.set_category(commands::CONVERSION);
  candidates.set_size(4);
  auto* water = candidates.add_candidate();
  water->set_value("水");
  water->set_index(0);
  water->mutable_annotation()->set_description("뜻: 물, 음: 수");
  auto* hand = candidates.add_candidate();
  hand->set_value("手");
  hand->set_index(1);
  hand->mutable_annotation()->set_description("뜻: 손, 음: 수");
  candidates.set_focused_index(0);
  window.UpdateLayout(candidates);
  const Size size = window.GetLayoutSize();
  ASSERT_TRUE(window.SetWindowPos(HWND_TOPMOST, 40, 40, size.width, size.height,
                                  SWP_NOACTIVATE | SWP_SHOWWINDOW));
  auto update = [&](int focused) {
    if (focused == -1) {
      candidates.clear_focused_index();
    } else {
      candidates.set_focused_index(focused);
    }
    window.UpdateLayout(candidates);
    window.PublishAccessibility();
  };
  auto measure_burst = [&](const char* property, int first) {
    const auto start = std::chrono::steady_clock::now();
    for (int i = 0; i < 300; ++i) {
      update(first + i % 2);
      ::RedrawWindow(window.m_hWnd, nullptr, nullptr,
                     RDW_INVALIDATE | RDW_UPDATENOW);
    }
    const auto duration = std::chrono::steady_clock::now() - start;
    RecordProperty(property,
                   std::to_string(std::chrono::duration_cast<
                       std::chrono::microseconds>(duration).count()));
  };
  if (!::UiaClientsAreListening()) {
    measure_burst("300_updates_no_subscriber_us", 0);
    update(0);
  }
  SECURITY_ATTRIBUTES attributes{sizeof(attributes), nullptr, TRUE};
  wil::unique_handle ack(::CreateEventW(&attributes, FALSE, FALSE, nullptr));
  ASSERT_TRUE(ack);
  wchar_t image[MAX_PATH];
  const DWORD length = ::GetModuleFileNameW(nullptr, image, MAX_PATH);
  ASSERT_GT(length, 0);
  ASSERT_LT(length, MAX_PATH);
  std::wstring command =
      L"\"" + std::wstring(image, length) + L"\" --candidate-client " +
      std::to_wstring(::GetCurrentThreadId()) + L" " +
      std::to_wstring(reinterpret_cast<uintptr_t>(window.m_hWnd)) + L" " +
      std::to_wstring(reinterpret_cast<uintptr_t>(ack.get()));
  STARTUPINFOW startup{sizeof(startup)};
  PROCESS_INFORMATION process{};
  ASSERT_TRUE(::CreateProcessW(image, command.data(), nullptr, nullptr, TRUE, 0,
                               nullptr, nullptr, &startup, &process));
  wil::unique_handle client(process.hProcess);
  wil::unique_handle client_thread(process.hThread);
  const auto clean_up = wil::scope_exit([&] {
    if (::WaitForSingleObject(client.get(), 0) == WAIT_TIMEOUT) {
      ::TerminateProcess(client.get(), 1);
    }
    if (window.IsWindow()) {
      window.DestroyWindow();
    }
  });
  HANDLE process_handle = client.get();
  for (;;) {
    const DWORD status = ::MsgWaitForMultipleObjects(
        1, &process_handle, FALSE, 2 * kStepTimeoutMs, QS_ALLINPUT);
    if (status == WAIT_OBJECT_0) {
      break;
    }
    ASSERT_EQ(status, WAIT_OBJECT_0 + 1);
    MSG message{};
    while (::PeekMessageW(&message, nullptr, 0, 0, PM_REMOVE)) {
      if (message.message != kClientStep || message.hwnd != nullptr) {
        ::DispatchMessageW(&message);
        continue;
      }
      switch (message.wParam) {
        case kPublish:
          window.PublishAccessibility();
          break;
        case kMove:
          // Candidate IDs are internal and do not invalidate the UIA row.
          water->set_id(200);
          update(1);
          break;
        case kPage:
          water->set_index(2);
          hand->set_index(3);
          update(2);
          break;
        case kUnselect:
          update(-1);
          break;
        case kBurst:
          measure_burst("300_updates_with_subscriber_us", 2);
          break;
        case kDismiss:
          update(2);
          window.ShowWindow(SW_HIDE);
          break;
        case kReopen:
          window.ShowWindow(SW_SHOWNOACTIVATE);
          window.PublishAccessibility();
          break;
        case kDestroy:
          window.DestroyWindow();
          break;
      }
      ::SetEvent(ack.get());
    }
  }
  DWORD exit_code = 0;
  ASSERT_TRUE(::GetExitCodeProcess(client.get(), &exit_code));
  EXPECT_EQ(exit_code, 0);
}
}  // namespace
}  // namespace mozc::renderer::win32

int main(int argc, char** argv) {
  if (argc == 5 && std::string_view(argv[1]) == "--candidate-client") {
    mozc::renderer::win32::RunNotificationClient(
        std::strtoul(argv[2], nullptr, 10),
        reinterpret_cast<HWND>(std::strtoull(argv[3], nullptr, 10)),
        reinterpret_cast<HANDLE>(std::strtoull(argv[4], nullptr, 10)));
    return ::testing::UnitTest::GetInstance()->ad_hoc_test_result().Failed()
               ? 1
               : 0;
  }
  ::testing::InitGoogleTest(&argc, argv);
  return RUN_ALL_TESTS();
}
