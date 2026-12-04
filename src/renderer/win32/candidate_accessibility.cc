// Copyright 2026, mozc-ko contributors.
// SPDX-License-Identifier: BSD-3-Clause

#include <windows.h>

#include <oleauto.h>
#include <uiautomation.h>
#include <wil/com.h>
#include <wil/resource.h>

#include <atomic>
#include <cstring>
#include <new>
#include <string>
#include <string_view>
#include <utility>

#include "base/const.h"
#include "base/win32/wide_char.h"
#include "renderer/win32/candidate_window.h"

namespace mozc::renderer::win32 {
namespace {

using SafeArray = wil::unique_any<SAFEARRAY*, decltype(&::SafeArrayDestroy),
                                  ::SafeArrayDestroy>;
constexpr UINT_PTR kAccessibilityTimer = 1;

HRESULT SetString(VARIANT* value, std::wstring_view text) {
  value->bstrVal = ::SysAllocStringLen(text.data(), text.size());
  if (value->bstrVal == nullptr) {
    return E_OUTOFMEMORY;
  }
  value->vt = VT_BSTR;
  return S_OK;
}

std::wstring_view ListName() {
  switch (PRIMARYLANGID(::GetUserDefaultUILanguage())) {
    case LANG_KOREAN:
      return L"입력 후보";
    case LANG_JAPANESE:
      return L"入力候補";
    default:
      return L"Input candidates";
  }
}

std::wstring_view DismissedMessage(bool hidden) {
  switch (PRIMARYLANGID(::GetUserDefaultUILanguage())) {
    case LANG_KOREAN:
      return hidden ? L"후보 창 닫힘" : L"선택된 후보 없음";
    case LANG_JAPANESE:
      return hidden ? L"候補を閉じました" : L"選択された候補なし";
    default:
      return hidden ? L"Candidates closed" : L"No candidate selected";
  }
}

bool Announce(IRawElementProviderSimple* provider, std::wstring_view text) {
  wil::unique_bstr message(::SysAllocStringLen(text.data(), text.size()));
  wil::unique_bstr activity(::SysAllocString(L"MozcCandidateSelection"));
  return message && activity &&
         ::UiaRaiseNotificationEvent(provider, NotificationKind_Other,
                                     NotificationProcessing_MostRecent,
                                     message.get(), activity.get()) == S_OK;
}

}  // namespace

// The renderer's STA owns the candidate model and services provider calls.
// Virtual rows retain the root and become unavailable when their page changes
// or closes. The root detaches from the window before destruction.
class CandidateProvider final : public IRawElementProviderSimple,
                                public IRawElementProviderFragment,
                                public IRawElementProviderFragmentRoot,
                                public IWindowProvider,
                                public IValueProvider {
 public:
  explicit CandidateProvider(CandidateWindow* window) : window_(window) {}

  STDMETHODIMP QueryInterface(REFIID id, void** result) override {
    *result = nullptr;
    if (id == __uuidof(IUnknown) || id == __uuidof(IRawElementProviderSimple)) {
      *result = static_cast<IRawElementProviderSimple*>(this);
    } else if (id == __uuidof(IRawElementProviderFragment)) {
      *result = static_cast<IRawElementProviderFragment*>(this);
    } else if (IsRoot() && id == __uuidof(IRawElementProviderFragmentRoot)) {
      *result = static_cast<IRawElementProviderFragmentRoot*>(this);
    } else if (IsRoot() && id == __uuidof(IWindowProvider)) {
      *result = static_cast<IWindowProvider*>(this);
    } else if (IsRoot() && id == __uuidof(IValueProvider)) {
      *result = static_cast<IValueProvider*>(this);
    } else {
      return E_NOINTERFACE;
    }
    AddRef();
    return S_OK;
  }

  STDMETHODIMP_(ULONG) AddRef() override { return ++references_; }

  STDMETHODIMP_(ULONG) Release() override {
    const ULONG count = --references_;
    if (count == 0) {
      delete this;
    }
    return count;
  }

  STDMETHODIMP get_ProviderOptions(ProviderOptions* result) override {
    *result = static_cast<ProviderOptions>(ProviderOptions_ServerSideProvider |
                                           ProviderOptions_UseComThreading);
    return S_OK;
  }

  STDMETHODIMP get_HostRawElementProvider(
      IRawElementProviderSimple** result) override {
    *result = nullptr;
    if (IsRoot() && window_) {
      return ::UiaHostProviderFromHwnd(window_->m_hWnd, result);
    }
    return S_OK;
  }

  STDMETHODIMP GetPropertyValue(PROPERTYID property, VARIANT* value) override {
    ::VariantInit(value);
    CandidateWindow* window = Root()->window_;
    if (!window || (!IsRoot() && !IsAvailable())) {
      return UIA_E_ELEMENTNOTAVAILABLE;
    }

    switch (property) {
      case UIA_NamePropertyId:
        return IsRoot()
                   ? SetString(value, ListName())
                   : SetString(value, window->AccessibleCandidateName(row_));
      case UIA_AutomationIdPropertyId:
        return IsRoot() ? SetString(value, L"MozcCandidates") : S_OK;
      case UIA_HelpTextPropertyId:
        return IsRoot()
                   ? S_OK
                   : SetString(value, mozc::win32::Utf8ToWide(
                                          Row().annotation().description()));
      case UIA_AcceleratorKeyPropertyId:
        return IsRoot() ? S_OK
                        : SetString(value, mozc::win32::Utf8ToWide(
                                               Row().annotation().shortcut()));
      case UIA_ControlTypePropertyId:
        value->vt = VT_I4;
        value->lVal =
            IsRoot() ? UIA_ListControlTypeId : UIA_ListItemControlTypeId;
        return S_OK;
      case UIA_CulturePropertyId:
        value->vt = VT_I4;
        if (IsRoot()) {
          value->lVal = MAKELCID(::GetUserDefaultUILanguage(), SORT_DEFAULT);
        } else {
#ifdef GOOGLE_JAPANESE_INPUT_BUILD
          value->lVal = MAKELCID(MAKELANGID(LANG_JAPANESE, SUBLANG_DEFAULT),
                                 SORT_DEFAULT);
#else
          value->lVal =
              MAKELCID(MAKELANGID(LANG_KOREAN, SUBLANG_DEFAULT), SORT_DEFAULT);
#endif
        }
        return S_OK;
      case UIA_PositionInSetPropertyId:
      case UIA_SizeOfSetPropertyId:
        if (!IsRoot()) {
          value->vt = VT_I4;
          value->lVal = property == UIA_PositionInSetPropertyId
                            ? Row().index() + 1
                            : window->candidate_window_->size();
        }
        return S_OK;
      case UIA_IsControlElementPropertyId:
      case UIA_IsContentElementPropertyId:
      case UIA_IsEnabledPropertyId:
        value->vt = VT_BOOL;
        value->boolVal = VARIANT_TRUE;
        return S_OK;
      case UIA_IsKeyboardFocusablePropertyId:
      case UIA_HasKeyboardFocusPropertyId:
        value->vt = VT_BOOL;
        value->boolVal = VARIANT_FALSE;
        return S_OK;
      case UIA_IsOffscreenPropertyId:
        value->vt = VT_BOOL;
        value->boolVal = IsAvailable() ? VARIANT_FALSE : VARIANT_TRUE;
        return S_OK;
      default:
        return S_OK;
    }
  }

  STDMETHODIMP GetPatternProvider(PATTERNID pattern,
                                  IUnknown** result) override {
    *result = nullptr;
    if (IsRoot() && pattern == UIA_WindowPatternId) {
      *result = static_cast<IWindowProvider*>(this);
    } else if (IsRoot() && pattern == UIA_ValuePatternId) {
      *result = static_cast<IValueProvider*>(this);
    }
    if (*result) {
      AddRef();
    }
    return S_OK;
  }

  STDMETHODIMP Navigate(NavigateDirection direction,
                        IRawElementProviderFragment** result) override {
    *result = nullptr;
    if (!IsAvailable()) {
      return UIA_E_ELEMENTNOTAVAILABLE;
    }
    if (IsRoot()) {
      if (direction == NavigateDirection_FirstChild) {
        return MakeRow(0, result);
      }
      if (direction == NavigateDirection_LastChild) {
        return MakeRow(Count() - 1, result);
      }
    } else {
      switch (direction) {
        case NavigateDirection_Parent:
          Root()->AddRef();
          *result = Root();
          break;
        case NavigateDirection_PreviousSibling:
          return Root()->MakeRow(row_ - 1, result);
        case NavigateDirection_NextSibling:
          return Root()->MakeRow(row_ + 1, result);
        default:
          break;
      }
    }
    return S_OK;
  }

  STDMETHODIMP GetRuntimeId(SAFEARRAY** result) override {
    *result = nullptr;
    if (IsRoot()) {
      return S_OK;  // The HWND supplies the root runtime ID.
    }
    if (!IsAvailable()) {
      return UIA_E_ELEMENTNOTAVAILABLE;
    }
    const int id[] = {UiaAppendRuntimeId, generation_, row_};
    SafeArray array(::SafeArrayCreateVector(VT_I4, 0, 3));
    if (!array) {
      return E_OUTOFMEMORY;
    }
    void* buffer = nullptr;
    const HRESULT hr = ::SafeArrayAccessData(array.get(), &buffer);
    if (FAILED(hr)) {
      return hr;
    }
    memcpy(buffer, id, sizeof(id));
    ::SafeArrayUnaccessData(array.get());
    *result = array.release();
    return S_OK;
  }

  STDMETHODIMP get_BoundingRectangle(UiaRect* result) override {
    *result = {};
    if (!IsAvailable()) {
      return UIA_E_ELEMENTNOTAVAILABLE;
    }
    CandidateWindow* window = Root()->window_;
    RECT rect{};
    if (IsRoot()) {
      ::GetWindowRect(window->m_hWnd, &rect);
    } else {
      const Rect& row = window->table_layout_->GetRowRect(row_);
      POINT origin{row.Left(), row.Top()};
      ::ClientToScreen(window->m_hWnd, &origin);
      rect = {origin.x, origin.y, origin.x + row.Width(),
              origin.y + row.Height()};
    }
    *result = {static_cast<double>(rect.left), static_cast<double>(rect.top),
               static_cast<double>(rect.right - rect.left),
               static_cast<double>(rect.bottom - rect.top)};
    return S_OK;
  }

  STDMETHODIMP GetEmbeddedFragmentRoots(SAFEARRAY** result) override {
    *result = nullptr;
    return S_OK;
  }

  STDMETHODIMP SetFocus() override { return UIA_E_INVALIDOPERATION; }

  STDMETHODIMP get_FragmentRoot(
      IRawElementProviderFragmentRoot** result) override {
    Root()->AddRef();
    *result = Root();
    return S_OK;
  }

  STDMETHODIMP ElementProviderFromPoint(
      double x, double y, IRawElementProviderFragment** result) override {
    *result = nullptr;
    if (!IsAvailable()) {
      return UIA_E_ELEMENTNOTAVAILABLE;
    }
    UiaRect bounds{};
    get_BoundingRectangle(&bounds);
    if (x < bounds.left || x >= bounds.left + bounds.width || y < bounds.top ||
        y >= bounds.top + bounds.height) {
      return S_OK;
    }
    POINT point{static_cast<LONG>(x), static_cast<LONG>(y)};
    ::ScreenToClient(window_->m_hWnd, &point);
    for (int row = 0; row < Count(); ++row) {
      const Rect& rect = window_->table_layout_->GetRowRect(row);
      if (point.x >= rect.Left() && point.x < rect.Right() &&
          point.y >= rect.Top() && point.y < rect.Bottom()) {
        return MakeRow(row, result);
      }
    }
    AddRef();
    *result = this;
    return S_OK;
  }

  STDMETHODIMP GetFocus(IRawElementProviderFragment** result) override {
    *result = nullptr;
    return S_OK;  // The editing application keeps keyboard focus.
  }

  // Selection belongs to the host editing context. Expose its current value
  // without advertising an operation that can target the wrong context.
  STDMETHODIMP get_Value(BSTR* result) override {
    *result = nullptr;
    if (!IsAvailable()) {
      return UIA_E_ELEMENTNOTAVAILABLE;
    }
    const int row = window_->FocusedRow();
    const std::wstring text =
        row == -1 ? std::wstring() : window_->AccessibleCandidateName(row);
    *result = ::SysAllocStringLen(text.data(), text.size());
    return *result ? S_OK : E_OUTOFMEMORY;
  }

  STDMETHODIMP get_IsReadOnly(BOOL* result) override {
    *result = TRUE;
    return S_OK;
  }

  STDMETHODIMP SetValue(LPCWSTR) override { return UIA_E_INVALIDOPERATION; }

  STDMETHODIMP get_CanMaximize(BOOL* result) override {
    *result = FALSE;
    return S_OK;
  }

  STDMETHODIMP get_CanMinimize(BOOL* result) override {
    *result = FALSE;
    return S_OK;
  }

  STDMETHODIMP get_IsModal(BOOL* result) override {
    *result = FALSE;
    return S_OK;
  }

  STDMETHODIMP get_IsTopmost(BOOL* result) override {
    *result = TRUE;
    return S_OK;
  }

  STDMETHODIMP get_WindowVisualState(WindowVisualState* result) override {
    *result = WindowVisualState_Normal;
    return S_OK;
  }

  STDMETHODIMP get_WindowInteractionState(
      WindowInteractionState* result) override {
    *result = IsAvailable() ? WindowInteractionState_ReadyForUserInteraction
                            : WindowInteractionState_Closing;
    return S_OK;
  }

  STDMETHODIMP SetVisualState(WindowVisualState state) override {
    return state == WindowVisualState_Normal ? S_OK : UIA_E_INVALIDOPERATION;
  }

  STDMETHODIMP Close() override {
    if (!IsAvailable()) {
      return UIA_E_ELEMENTNOTAVAILABLE;
    }
    const HWND hwnd = window_->m_hWnd;
    const HWND receiver =
        static_cast<HWND>(::GetPropW(hwnd, kHanjaVisibleReceiver));
    const auto token =
        reinterpret_cast<WPARAM>(::GetPropW(hwnd, kHanjaVisibleToken));
    static const UINT cancel_message =
        ::RegisterWindowMessageW(kHanjaRendererCancel);
    if (!::IsWindow(receiver) || !token || !cancel_message) {
      return UIA_E_INVALIDOPERATION;
    }
    // A timed-out handshake already blocked this STA once. Reject immediate
    // retries for the same token instead of letting a client queue another
    // 200ms wait.
    constexpr ULONGLONG kRetryCooldownMs = 1000;
    const ULONGLONG now = ::GetTickCount64();
    if (token == window_->accessibility_close_retry_token_.load(
                     std::memory_order_relaxed) &&
        now < window_->accessibility_close_retry_after_.load(
                  std::memory_order_relaxed)) {
      return UIA_E_INVALIDOPERATION;
    }
    DWORD_PTR canceled = FALSE;
    // The TIP acknowledges only after canceling the matching conversion. It
    // posts its renderer update separately, so this call never waits on a
    // synchronous callback into the renderer.
    if (!::SendMessageTimeoutW(
            receiver, cancel_message, token, reinterpret_cast<LPARAM>(hwnd),
            SMTO_ABORTIFHUNG | SMTO_BLOCK | SMTO_ERRORONEXIT, 200, &canceled)) {
      window_->accessibility_close_retry_token_.store(
          token, std::memory_order_relaxed);
      window_->accessibility_close_retry_after_.store(
          now + kRetryCooldownMs, std::memory_order_relaxed);
      return UIA_E_INVALIDOPERATION;
    }
    if (canceled != TRUE) {
      return UIA_E_INVALIDOPERATION;
    }
    // The posted renderer update may not have run yet. Drop the token so a
    // stale window cannot acknowledge the cancelled session.
    ::RemovePropW(hwnd, kHanjaVisibleToken);
    window_->ShowWindow(SW_HIDE);
    return S_OK;
  }

  STDMETHODIMP WaitForInputIdle(int, BOOL* result) override {
    // The call is already running on the message-pumping renderer STA.
    *result = TRUE;
    return S_OK;
  }

  void Detach() { window_ = nullptr; }

  HRESULT MakeRow(int row, IRawElementProviderFragment** result) {
    *result = nullptr;
    if (row < 0 || row >= Count()) {
      return S_OK;
    }
    *result = new (std::nothrow) CandidateProvider(this, row);
    return *result ? S_OK : E_OUTOFMEMORY;
  }

 private:
  CandidateProvider(CandidateProvider* root, int row)
      : root_(root),
        row_(row),
        generation_(root->window_->accessibility_generation_) {}

  bool IsRoot() const { return row_ == -1; }
  CandidateProvider* Root() { return IsRoot() ? this : root_.get(); }
  bool IsAvailable() {
    CandidateWindow* window = Root()->window_;
    return window && window->IsWindowVisible() &&
           (IsRoot() || generation_ == window->accessibility_generation_);
  }
  int Count() const { return window_->candidate_window_->candidate_size(); }
  const commands::CandidateWindow::Candidate& Row() {
    return Root()->window_->candidate_window_->candidate(row_);
  }

  std::atomic<ULONG> references_{1};
  wil::com_ptr_nothrow<CandidateProvider> root_;
  CandidateWindow* window_ = nullptr;
  int row_ = -1;
  int generation_ = 0;
};

LRESULT CandidateWindow::OnGetObject(UINT, WPARAM wparam, LPARAM lparam,
                                     BOOL& handled) {
  if (static_cast<LONG>(lparam) != UiaRootObjectId || !IsWindowVisible() ||
      accessibility_disconnected_) {
    handled = FALSE;
    return 0;
  }
  if (!accessibility_) {
    accessibility_.attach(new (std::nothrow) CandidateProvider(this));
  }
  return ::UiaReturnRawElementProvider(m_hWnd, wparam, lparam,
                                       accessibility_.get());
}

LRESULT CandidateWindow::OnWindowPosChanged(UINT, WPARAM, LPARAM lparam,
                                            BOOL& handled) {
  const auto* position = reinterpret_cast<const WINDOWPOS*>(lparam);
  if (position->flags & SWP_HIDEWINDOW) {
    // Some positioning callers suppress WM_WINDOWPOSCHANGING.
    DismissAccessibility();
    ++accessibility_generation_;
    announced_row_ = -1;
    announced_generation_ = -1;
    if (accessibility_open_) {
      accessibility_open_ = false;
      ::UiaRaiseAutomationEvent(accessibility_.get(),
                                UIA_Window_WindowClosedEventId);
    }
  }
  handled = FALSE;
  return 0;
}

LRESULT CandidateWindow::OnWindowPosChanging(UINT, WPARAM, LPARAM lparam,
                                             BOOL& handled) {
  const auto* position = reinterpret_cast<const WINDOWPOS*>(lparam);
  if (position->flags & SWP_HIDEWINDOW) {
    DismissAccessibility();
  }
  handled = FALSE;
  return 0;
}

void CandidateWindow::DismissAccessibility() {
  if (accessibility_pending_) {
    ::KillTimer(m_hWnd, kAccessibilityTimer);
    accessibility_pending_ = false;
  }
  // Replace already queued speech while the source is still visible. The
  // identical activity and MostRecent processing let clients drop stale speech.
  if (!announced_name_.empty() && ::UiaClientsAreListening()) {
    Announce(accessibility_.get(), DismissedMessage(/*hidden=*/true));
  }
  announced_name_.clear();
}

void CandidateWindow::DisconnectAccessibility() {
  DismissAccessibility();
  accessibility_disconnected_ = true;
  if (accessibility_) {
    auto provider = std::move(accessibility_);
    if (accessibility_open_) {
      accessibility_open_ = false;
      ::UiaRaiseAutomationEvent(provider.get(), UIA_Window_WindowClosedEventId);
    }
    static_cast<CandidateProvider*>(provider.get())->Detach();
    ::UiaDisconnectProvider(provider.get());
  }
  ::UiaReturnRawElementProvider(m_hWnd, 0, 0, nullptr);
}

void CandidateWindow::PublishAccessibility() {
  if (accessibility_pending_ || !IsWindowVisible() ||
      !::UiaClientsAreListening()) {
    return;
  }
  // WM_TIMER runs after pending renderer updates and paint messages. One
  // outstanding timer is enough because it reads the latest candidate model.
  accessibility_pending_ =
      ::SetTimer(m_hWnd, kAccessibilityTimer, USER_TIMER_MINIMUM, nullptr) != 0;
}

LRESULT CandidateWindow::OnAccessibilityTimer(UINT, WPARAM timer, LPARAM,
                                              BOOL& handled) {
  if (timer != kAccessibilityTimer) {
    handled = FALSE;
    return 0;
  }
  if (accessibility_pending_) {
    ::KillTimer(m_hWnd, kAccessibilityTimer);
    accessibility_pending_ = false;
    FlushAccessibility();
  }
  return 0;
}

void CandidateWindow::FlushAccessibility() {
  if (!IsWindowVisible() || !::UiaClientsAreListening()) {
    return;
  }
  const int row = FocusedRow();
  const bool page_changed = announced_generation_ != accessibility_generation_;
  if (!page_changed && announced_row_ == row) {
    return;
  }
  if (!accessibility_) {
    accessibility_.attach(new (std::nothrow) CandidateProvider(this));
    if (!accessibility_) {
      return;
    }
  }
  if (!accessibility_open_) {
    accessibility_open_ = true;
    ::UiaRaiseAutomationEvent(accessibility_.get(),
                              UIA_Window_WindowOpenedEventId);
  }
  if (page_changed) {
    ::UiaRaiseStructureChangedEvent(accessibility_.get(),
                                    StructureChangeType_ChildrenInvalidated,
                                    nullptr, 0);
  }
  const std::wstring name =
      row == -1 ? std::wstring() : AccessibleCandidateName(row);
  if (name != announced_name_) {
    wil::unique_variant old_value;
    wil::unique_variant new_value;
    if (SUCCEEDED(SetString(&old_value, announced_name_)) &&
        SUCCEEDED(SetString(&new_value, name))) {
      ::UiaRaiseAutomationPropertyChangedEvent(
          accessibility_.get(), UIA_ValueValuePropertyId, old_value, new_value);
    }
  }
  // Keep the previous announcement state on failure so a later update retries.
  if ((row != -1 || !announced_name_.empty()) &&
      !Announce(accessibility_.get(), row == -1
                                          ? DismissedMessage(/*hidden=*/false)
                                          : std::wstring_view(name))) {
    return;
  }
  announced_generation_ = accessibility_generation_;
  announced_row_ = row;
  announced_name_ = name;
}

}  // namespace mozc::renderer::win32
