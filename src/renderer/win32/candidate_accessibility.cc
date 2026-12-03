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

#include "base/win32/wide_char.h"
#include "renderer/win32/candidate_window.h"

namespace mozc::renderer::win32 {
namespace {

using SafeArray = wil::unique_any<SAFEARRAY*, decltype(&::SafeArrayDestroy),
                                  ::SafeArrayDestroy>;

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

}  // namespace

// The renderer's STA owns the candidate model and services provider calls.
// Virtual rows retain the root and become unavailable when their page changes
// or closes. The root detaches from the window before destruction.
class CandidateProvider final : public IRawElementProviderSimple,
                                public IRawElementProviderFragment,
                                public IRawElementProviderFragmentRoot,
                                public ISelectionProvider,
                                public ISelectionItemProvider {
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
    } else if (IsRoot() && id == __uuidof(ISelectionProvider)) {
      *result = static_cast<ISelectionProvider*>(this);
    } else if (!IsRoot() && id == __uuidof(ISelectionItemProvider)) {
      *result = static_cast<ISelectionItemProvider*>(this);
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
    if (IsRoot() && pattern == UIA_SelectionPatternId) {
      *result = static_cast<ISelectionProvider*>(this);
    } else if (!IsRoot() && pattern == UIA_SelectionItemPatternId) {
      *result = static_cast<ISelectionItemProvider*>(this);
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

  STDMETHODIMP get_CanSelectMultiple(BOOL* result) override {
    *result = FALSE;
    return S_OK;
  }

  STDMETHODIMP get_IsSelectionRequired(BOOL* result) override {
    *result = FALSE;  // Unarmed suggestions have no selected row.
    return S_OK;
  }

  STDMETHODIMP GetSelection(SAFEARRAY** result) override {
    *result = nullptr;
    if (!IsAvailable()) {
      return UIA_E_ELEMENTNOTAVAILABLE;
    }
    wil::com_ptr_nothrow<IRawElementProviderFragment> selected;
    const HRESULT hr = MakeRow(window_->FocusedRow(), selected.put());
    if (FAILED(hr)) {
      return hr;
    }
    SafeArray array(::SafeArrayCreateVector(VT_UNKNOWN, 0, selected ? 1 : 0));
    if (!array) {
      return E_OUTOFMEMORY;
    }
    if (selected) {
      const auto provider = selected.try_query<IRawElementProviderSimple>();
      LONG index = 0;
      const HRESULT status =
          ::SafeArrayPutElement(array.get(), &index, provider.get());
      if (FAILED(status)) {
        return status;
      }
    }
    *result = array.release();
    return S_OK;
  }

  STDMETHODIMP get_IsSelected(BOOL* result) override {
    *result = FALSE;
    if (!IsAvailable()) {
      return UIA_E_ELEMENTNOTAVAILABLE;
    }
    *result = Root()->window_->FocusedRow() == row_;
    return S_OK;
  }

  STDMETHODIMP get_SelectionContainer(
      IRawElementProviderSimple** result) override {
    *result = nullptr;
    if (!IsAvailable()) {
      return UIA_E_ELEMENTNOTAVAILABLE;
    }
    Root()->AddRef();
    *result = Root();
    return S_OK;
  }

  // The IME handles selection in the focused application. Synthetic commands
  // from this popup cannot safely target an arbitrary input context.
  STDMETHODIMP Select() override { return UIA_E_INVALIDOPERATION; }
  STDMETHODIMP AddToSelection() override { return UIA_E_INVALIDOPERATION; }
  STDMETHODIMP RemoveFromSelection() override { return UIA_E_INVALIDOPERATION; }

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
    ++accessibility_generation_;
    announced_row_ = -1;
    announced_generation_ = -1;
  }
  handled = FALSE;
  return 0;
}

void CandidateWindow::DisconnectAccessibility() {
  accessibility_disconnected_ = true;
  if (accessibility_) {
    auto provider = std::move(accessibility_);
    static_cast<CandidateProvider*>(provider.get())->Detach();
    ::UiaDisconnectProvider(provider.get());
  }
  ::UiaReturnRawElementProvider(m_hWnd, 0, 0, nullptr);
}

void CandidateWindow::PublishAccessibility() {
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
  announced_generation_ = accessibility_generation_;
  announced_row_ = row;
  if (page_changed) {
    ::UiaRaiseStructureChangedEvent(accessibility_.get(),
                                    StructureChangeType_ChildrenInvalidated,
                                    nullptr, 0);
  }
  wil::com_ptr_nothrow<IRawElementProviderFragment> selected;
  static_cast<CandidateProvider*>(accessibility_.get())
      ->MakeRow(row, selected.put());
  if (!selected) {
    ::UiaRaiseAutomationEvent(accessibility_.get(),
                              UIA_Selection_InvalidatedEventId);
    return;
  }
  const auto provider = selected.try_query<IRawElementProviderSimple>();
  ::UiaRaiseAutomationEvent(provider.get(),
                            UIA_SelectionItem_ElementSelectedEventId);

  // Selection lives in a non-activating popup, outside the focused edit
  // control's UIA subtree. A notification lets Narrator speak it in place.
  const std::wstring name = AccessibleCandidateName(row);
  wil::unique_bstr message(::SysAllocStringLen(name.data(), name.size()));
  wil::unique_bstr activity(::SysAllocString(L"MozcCandidateSelection"));
  if (message && activity) {
    ::UiaRaiseNotificationEvent(accessibility_.get(), NotificationKind_Other,
                                NotificationProcessing_MostRecent,
                                message.get(), activity.get());
  }
}

}  // namespace mozc::renderer::win32
