// Copyright 2026, mozc-ko contributors.
// SPDX-License-Identifier: BSD-3-Clause

#include <inputscope.h>
#include <msctf.h>
#include <textstor.h>
#include <wil/com.h>
#include <windows.h>

#include <algorithm>
#include <chrono>
#include <cstring>
#include <iostream>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "base/const.h"
#include "base/file_util.h"
#include "base/system_util.h"
#include "base/win32/com_implements.h"
#include "config/config_handler.h"
#include "protocol/config.pb.h"
#include "protocol/renderer_command.pb.h"
#include "renderer/win32/text_renderer.h"
#include "renderer/win32/window_manager.h"
#include "testing/gunit.h"
#include "testing/mozctest.h"
#include "win32/tip/tip_edit_session.h"
#include "win32/tip/tip_edit_session_impl.h"
#include "win32/tip/tip_keyevent_handler.h"
#include "win32/tip/tip_private_context.h"
#include "win32/tip/tip_status.h"
#include "win32/tip/tip_text_service.h"
#include "win32/tip/tip_thread_context.h"

namespace mozc::win32::tsf {
namespace {

using Clock = std::chrono::steady_clock;
using renderer::win32::TextRenderer;
using renderer::win32::WindowManager;

constexpr GUID kInputScope = {0x1713dd5a,
                              0x68e7,
                              0x4a5b,
                              {0x9a, 0xf6, 0x59, 0x2a, 0x59, 0x5c, 0x77, 0x8d}};

class InputScopeValue final
    : public ComImplements<ComImplementsTraits, ITfInputScope> {
 public:
  explicit InputScopeValue(InputScope scope) : scope_(scope) {}
  STDMETHODIMP GetInputScopes(InputScope** scopes, UINT* count) override {
    *scopes = static_cast<InputScope*>(::CoTaskMemAlloc(sizeof(InputScope)));
    if (!*scopes) return E_OUTOFMEMORY;
    **scopes = scope_;
    *count = 1;
    return S_OK;
  }
  STDMETHODIMP GetPhrase(BSTR**, UINT*) override { return E_NOTIMPL; }
  STDMETHODIMP GetRegularExpression(BSTR*) override { return E_NOTIMPL; }
  STDMETHODIMP GetSRGS(BSTR*) override { return E_NOTIMPL; }
  STDMETHODIMP GetXML(BSTR*) override { return E_NOTIMPL; }

 private:
  InputScope scope_;
};

// A plain UTF-16 host. Windows supplies the context, edit records, selections,
// range gravity, composition objects, and COM edit-session scheduling.
class TextStore final : public ComImplements<ComImplementsTraits, ITextStoreACP,
                                             ITfContextOwner> {
 public:
  STDMETHODIMP AdviseSink(REFIID, IUnknown* sink, DWORD) override {
    return sink->QueryInterface(IID_PPV_ARGS(&sink_));
  }
  STDMETHODIMP UnadviseSink(IUnknown*) override {
    sink_.reset();
    return S_OK;
  }
  STDMETHODIMP RequestLock(DWORD flags, HRESULT* session) override {
    ++locks;
    if (deny_sync && (flags & TS_LF_SYNC) &&
        (flags & TS_LF_READWRITE) == TS_LF_READWRITE) {
      deny_sync = false;
      ++refused;
      *session = TS_E_SYNCHRONOUS;
    } else if (locked || (refused && hold_async && !(flags & TS_LF_SYNC))) {
      if (flags & TS_LF_SYNC) {
        *session = TS_E_SYNCHRONOUS;
      } else {
        pending = flags;
        *session = TS_S_ASYNC;
      }
    } else {
      locked = true;
      *session = sink_->OnLockGranted(flags);
      locked = false;
    }
    return S_OK;
  }
  void GrantPending() {
    hold_async = false;
    if (!pending) return;
    const DWORD flags = std::exchange(pending, 0);
    locked = true;
    sink_->OnLockGranted(flags);
    locked = false;
  }
  bool HasPending() const { return pending != 0; }
  STDMETHODIMP GetStatus(TS_STATUS* status) override {
    *status = {.dwDynamicFlags = read_only ? DWORD{TS_SD_READONLY} : DWORD{0},
               .dwStaticFlags = TS_SS_NOHIDDENTEXT};
    return S_OK;
  }
  STDMETHODIMP GetAttribute(REFGUID id, VARIANT* value) override {
    ::VariantInit(value);
    if (id == kInputScope) {
      value->vt = VT_UNKNOWN;
      value->punkVal = MakeComPtr<InputScopeValue>(scope).detach();
    }
    return S_OK;
  }
  STDMETHODIMP QueryInsert(LONG start, LONG end, ULONG size, LONG* result_start,
                           LONG* result_end) override {
    if (start < 0 || end < start || end > End()) return TS_E_INVALIDPOS;
    *result_start = start;
    *result_end = start + size;
    return S_OK;
  }
  STDMETHODIMP GetSelection(ULONG index, ULONG count, TS_SELECTION_ACP* out,
                            ULONG* fetched) override {
    *fetched = 0;
    if (count && (index == TS_DEFAULT_SELECTION || index == 0)) {
      *out = selection;
      *fetched = 1;
    }
    return S_OK;
  }
  STDMETHODIMP SetSelection(ULONG count,
                            const TS_SELECTION_ACP* value) override {
    if (count != 1) return E_INVALIDARG;
    selection = *value;
    return S_OK;
  }
  STDMETHODIMP GetText(LONG start, LONG end, WCHAR* buffer, ULONG capacity,
                       ULONG* chars, TS_RUNINFO* runs, ULONG run_capacity,
                       ULONG* n_runs, LONG* next) override {
    if (end == -1) end = End();
    if (start < 0 || end < start || end > End()) return TS_E_INVALIDPOS;
    const ULONG count =
        capacity ? std::min<ULONG>(end - start, capacity) : end - start;
    if (capacity && count) std::wmemcpy(buffer, text.data() + start, count);
    *chars = capacity ? count : 0;
    *n_runs = run_capacity && count ? 1 : 0;
    if (*n_runs) *runs = {count, TS_RT_PLAIN};
    *next = start + count;
    return S_OK;
  }
  STDMETHODIMP SetText(DWORD, LONG start, LONG end, const WCHAR* value,
                       ULONG size, TS_TEXTCHANGE* change) override {
    if (start < 0 || end < start || end > End()) return TS_E_INVALIDPOS;
    text.replace(start, end - start, value, size);
    const LONG new_end = start + size;
    if (change) *change = {start, end, new_end};
    selection.acpStart = selection.acpEnd = new_end;
    return S_OK;
  }
  STDMETHODIMP InsertTextAtSelection(DWORD flags, const WCHAR* value,
                                     ULONG size, LONG* start, LONG* end,
                                     TS_TEXTCHANGE* change) override {
    const LONG at = selection.acpStart;
    if (start) *start = at;
    if (end) *end = flags & TS_IAS_QUERYONLY ? selection.acpEnd : at + size;
    if (flags & TS_IAS_QUERYONLY) return S_OK;
    return SetText(0, at, selection.acpEnd, value, size, change);
  }
  STDMETHODIMP GetFormattedText(LONG, LONG, IDataObject**) override {
    return E_NOTIMPL;
  }
  STDMETHODIMP GetEmbedded(LONG, REFGUID, REFIID, IUnknown**) override {
    return E_NOTIMPL;
  }
  STDMETHODIMP QueryInsertEmbedded(const GUID*, const FORMATETC*,
                                   BOOL* ok) override {
    *ok = FALSE;
    return S_OK;
  }
  STDMETHODIMP InsertEmbedded(DWORD, LONG, LONG, IDataObject*,
                              TS_TEXTCHANGE*) override {
    return E_NOTIMPL;
  }
  STDMETHODIMP InsertEmbeddedAtSelection(DWORD, IDataObject*, LONG*, LONG*,
                                         TS_TEXTCHANGE*) override {
    return E_NOTIMPL;
  }
  STDMETHODIMP RequestSupportedAttrs(DWORD, ULONG count,
                                     const TS_ATTRID* ids) override {
    want_scope =
        count == 0 || std::find(ids, ids + count, kInputScope) != ids + count;
    return S_OK;
  }
  STDMETHODIMP RequestAttrsAtPosition(LONG, ULONG count, const TS_ATTRID* ids,
                                      DWORD flags) override {
    return RequestSupportedAttrs(flags, count, ids);
  }
  STDMETHODIMP RequestAttrsTransitioningAtPosition(LONG, ULONG count,
                                                   const TS_ATTRID* ids,
                                                   DWORD flags) override {
    return RequestSupportedAttrs(flags, count, ids);
  }
  STDMETHODIMP FindNextAttrTransition(LONG, LONG halt, ULONG, const TS_ATTRID*,
                                      DWORD, LONG* next, BOOL* found,
                                      LONG* offset) override {
    *next = halt;
    *found = FALSE;
    *offset = 0;
    return S_OK;
  }
  STDMETHODIMP RetrieveRequestedAttrs(ULONG count, TS_ATTRVAL* values,
                                      ULONG* fetched) override {
    *fetched = count && want_scope ? 1 : 0;
    if (*fetched) {
      values->idAttr = kInputScope;
      values->dwOverlapId = 0;
      GetAttribute(kInputScope, &values->varValue);
      want_scope = false;
    }
    return S_OK;
  }
  STDMETHODIMP GetEndACP(LONG* end) override {
    *end = End();
    return S_OK;
  }
  STDMETHODIMP GetActiveView(TsViewCookie* view) override {
    *view = 1;
    return S_OK;
  }
  STDMETHODIMP GetACPFromPoint(TsViewCookie, const POINT*, DWORD,
                               LONG* at) override {
    *at = selection.acpEnd;
    return no_layout ? TS_E_NOLAYOUT : S_OK;
  }
  STDMETHODIMP GetTextExt(TsViewCookie, LONG start, LONG end, RECT* rect,
                          BOOL* clipped) override {
    if (no_layout) return TS_E_NOLAYOUT;
    *rect = {24 + start % 32 * 8, 50, 25 + end % 32 * 8, 69};
    if (rect->right <= rect->left) rect->right = rect->left + 1;
    *clipped = FALSE;
    return S_OK;
  }
  STDMETHODIMP GetScreenExt(TsViewCookie, RECT* rect) override {
    *rect = {16, 16, 600, 450};
    return S_OK;
  }
  STDMETHODIMP GetWnd(TsViewCookie, HWND* result) override {
    *result = window;
    return S_OK;
  }
  STDMETHODIMP GetACPFromPoint(const POINT* point, DWORD flags,
                               LONG* at) override {
    return GetACPFromPoint(1, point, flags, at);
  }
  STDMETHODIMP GetTextExt(LONG start, LONG end, RECT* rect,
                          BOOL* clipped) override {
    return GetTextExt(1, start, end, rect, clipped);
  }
  STDMETHODIMP GetScreenExt(RECT* rect) override {
    return GetScreenExt(1, rect);
  }
  STDMETHODIMP GetWnd(HWND* result) override { return GetWnd(1, result); }
  void TypeNative(wchar_t value) {
    TS_TEXTCHANGE change{};
    SetText(0, selection.acpStart, selection.acpEnd, &value, 1, &change);
    sink_->OnTextChange(0, &change);
    sink_->OnSelectionChange();
  }
  void PlaceCaret(LONG position) {
    selection.acpStart = selection.acpEnd = position;
    sink_->OnSelectionChange();
  }
  void SetScope(InputScope next) {
    scope = next;
    sink_->OnAttrsChange(0, End(), 1, &kInputScope);
  }
  void SetReadOnly() {
    read_only = true;
    sink_->OnStatusChange(TS_SD_READONLY);
  }

  LONG End() const { return static_cast<LONG>(text.size()); }
  std::wstring text;
  TS_SELECTION_ACP selection{0, 0, {TS_AE_NONE, FALSE}};
  HWND window = nullptr;
  bool deny_sync = false;
  bool hold_async = false;
  bool no_layout = false;
  bool read_only = false;
  InputScope scope = IS_DEFAULT;
  int locks = 0;
  int refused = 0;

 private:
  wil::com_ptr_nothrow<ITextStoreACPSink> sink_;
  bool locked = false;
  DWORD pending = 0;
  bool want_scope = false;
};

class CompositionSink final
    : public ComImplements<ComImplementsTraits, ITfCompositionSink> {
 public:
  STDMETHODIMP OnCompositionTerminated(TfEditCookie, ITfComposition*) override {
    return S_OK;
  }
};

// Keep the process in the background. Logical focus, documents, compartments,
// edit sessions and locks still belong to the Windows thread manager.
class BackgroundThreadManager final
    : public ComImplements<ComImplementsTraits, ITfThreadMgr> {
 public:
  explicit BackgroundThreadManager(ITfThreadMgr* manager) : manager_(manager) {}
  STDMETHODIMP QueryInterface(REFIID id, void** out) override {
    if (id == __uuidof(IUnknown) || id == __uuidof(ITfThreadMgr)) {
      return ComImplements::QueryInterface(id, out);
    }
    return manager_->QueryInterface(id, out);
  }
  STDMETHODIMP Activate(TfClientId* id) override {
    return manager_->Activate(id);
  }
  STDMETHODIMP Deactivate() override { return manager_->Deactivate(); }
  STDMETHODIMP CreateDocumentMgr(ITfDocumentMgr** document) override {
    return manager_->CreateDocumentMgr(document);
  }
  STDMETHODIMP EnumDocumentMgrs(IEnumTfDocumentMgrs** documents) override {
    return manager_->EnumDocumentMgrs(documents);
  }
  STDMETHODIMP GetFocus(ITfDocumentMgr** document) override {
    return manager_->GetFocus(document);
  }
  STDMETHODIMP SetFocus(ITfDocumentMgr* document) override {
    return manager_->SetFocus(document);
  }
  STDMETHODIMP AssociateFocus(HWND window, ITfDocumentMgr* document,
                              ITfDocumentMgr** previous) override {
    return manager_->AssociateFocus(window, document, previous);
  }
  STDMETHODIMP IsThreadFocus(BOOL* focused) override {
    *focused = TRUE;
    return S_OK;
  }
  STDMETHODIMP GetFunctionProvider(REFCLSID id,
                                   ITfFunctionProvider** provider) override {
    return manager_->GetFunctionProvider(id, provider);
  }
  STDMETHODIMP EnumFunctionProviders(
      IEnumTfFunctionProviders** providers) override {
    return manager_->EnumFunctionProviders(providers);
  }
  STDMETHODIMP GetGlobalCompartment(ITfCompartmentMgr** compartments) override {
    return manager_->GetGlobalCompartment(compartments);
  }

 private:
  wil::com_ptr_nothrow<ITfThreadMgr> manager_;
};

class TestService final : public TipTextService, public ITfTextEditSink {
 public:
  STDMETHODIMP_(ULONG) AddRef() override { return ++refs_; }
  STDMETHODIMP_(ULONG) Release() override { return --refs_; }
  STDMETHODIMP QueryInterface(REFIID id, void** out) override {
    if (id == __uuidof(ITfTextEditSink)) {
      *out = static_cast<ITfTextEditSink*>(this);
    } else if (id == __uuidof(IUnknown)) {
      *out = static_cast<TipTextService*>(this);
    } else {
      *out = nullptr;
      return E_NOINTERFACE;
    }
    AddRef();
    return S_OK;
  }
  STDMETHODIMP OnEndEdit(ITfContext* context, TfEditCookie cookie,
                         ITfEditRecord* record) override {
    ++edits;
    return TipEditSessionImpl::OnEndEdit(this, context, cookie, record);
  }
  TfClientId GetClientID() const override { return client_id; }
  ITfThreadMgr* GetThreadManager() const override { return manager.get(); }
  TipPrivateContext* GetPrivateContext(ITfContext* other) override {
    return other == context ? &private_context : nullptr;
  }
  TipThreadContext* GetThreadContext() override { return &thread; }
  void PostUIUpdateMessage() override { posted = true; }
  bool CanDeferKoreanInput(HWND) override { return true; }
  bool PostKoreanReplay(ITfContext*, const KoreanNativeKey& key) override {
    ++replays;
    native->TypeNative(static_cast<wchar_t>(key.wparam));
    return false;
  }
  bool CanShowKoreanSuggestion(ITfContext* context,
                               TfEditCookie cookie) override {
    return TipEditSessionImpl::CanShowKoreanSuggestion(this, context, cookie);
  }
  bool DispatchRendererCommand(
      const commands::RendererCommand& command) override {
    if (command.visible()) ++rendered;
    if (defer_render) {
      pending_render = command;
    } else {
      windows->UpdateLayout(command);
    }
    return true;
  }
  TfGuidAtom input_attribute() const override { return TF_INVALID_GUIDATOM; }
  TfGuidAtom converted_attribute() const override {
    return TF_INVALID_GUIDATOM;
  }
  HWND renderer_callback_window_handle() const override { return receiver; }
  wil::com_ptr_nothrow<ITfCompositionSink> CreateCompositionSink(
      ITfContext*) override {
    return MakeComPtr<CompositionSink>();
  }
  void UpdateLangbar(bool, uint32_t) override {}
  bool IsLangbarInitialized() const override { return false; }

  void Pump() {
    if (std::exchange(posted, false)) {
      TipEditSession::OnLayoutChangedAsync(this, context);
    }
    MSG msg{};
    const UINT receipt = ::RegisterWindowMessageW(kHanjaRendererReceipt);
    while (::PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) {
      if (msg.hwnd == receiver && msg.message == receipt) {
        auto state = private_context.korean_state();
        state->AcceptRendererReceipt(receiver, msg.wParam,
                                     reinterpret_cast<HWND>(msg.lParam),
                                     thread.GetFocusRevision());
        if (state->session.SuggestionPresented()) ++receipts;
      } else {
        ::DispatchMessageW(&msg);
      }
    }
  }

  ULONG refs_ = 1;
  wil::com_ptr_nothrow<ITfThreadMgr> manager;
  ITfContext* context = nullptr;
  TextStore* native = nullptr;
  TfClientId client_id = TF_CLIENTID_NULL;
  TipPrivateContext private_context;
  TipThreadContext thread;
  HWND receiver = nullptr;
  WindowManager* windows = nullptr;
  bool defer_render = false;
  bool posted = false;
  std::optional<commands::RendererCommand> pending_render;
  int edits = 0;
  int rendered = 0;
  int replays = 0;
  int receipts = 0;
};

class KoreanTsfTest : public testing::TestWithTempUserProfile {
 protected:
  void SetUp() override {
    original_config_ = config::ConfigHandler::GetConfigFileNameForTesting();
    config::ConfigHandler::SetConfigFileNameForTesting(FileUtil::JoinPath(
        SystemUtil::GetUserProfileDirectory(), "tsf-test.db"));
    ASSERT_TRUE(SUCCEEDED(::CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED)));
    com_ = true;
    wil::com_ptr_nothrow<ITfThreadMgr> manager;
    ASSERT_TRUE(SUCCEEDED(::CoCreateInstance(CLSID_TF_ThreadMgr, nullptr,
                                             CLSCTX_INPROC_SERVER,
                                             IID_PPV_ARGS(&manager))));
    service_.manager = MakeComPtr<BackgroundThreadManager>(manager.get());
    ASSERT_TRUE(SUCCEEDED(service_.manager->Activate(&service_.client_id)));
    ASSERT_TRUE(SUCCEEDED(service_.manager->CreateDocumentMgr(&document_)));
    store_ = MakeComPtr<TextStore>();
    store_->window =
        ::CreateWindowExW(0, L"STATIC", L"", WS_POPUP, 0, 0, 640, 480, nullptr,
                          nullptr, ::GetModuleHandleW(nullptr), nullptr);
    ASSERT_NE(store_->window, nullptr);
    service_.receiver = store_->window;
    service_.native = store_.get();
    TfEditCookie owner = TF_INVALID_COOKIE;
    ASSERT_TRUE(SUCCEEDED(document_->CreateContext(
        service_.client_id, 0, static_cast<ITextStoreACP*>(store_.get()),
        &context_, &owner)));
    ASSERT_TRUE(SUCCEEDED(document_->Push(context_.get())));
    service_.context = context_.get();
    State().session = KoreanSession(KoreanLayout::kDubeolsik);
    ASSERT_TRUE(SUCCEEDED(context_->QueryInterface(IID_PPV_ARGS(&source_))));
    ASSERT_TRUE(SUCCEEDED(source_->AdviseSink(
        __uuidof(ITfTextEditSink), static_cast<ITfTextEditSink*>(&service_),
        &sink_cookie_)));
    ::SetFocus(store_->window);
    ASSERT_TRUE(SUCCEEDED(service_.manager->SetFocus(document_.get())));
    ASSERT_TRUE(TipStatus::SetIMEOpen(service_.manager.get(),
                                      service_.client_id, true));
    text_renderer_ = TextRenderer::Create(96);
    ASSERT_TRUE(text_renderer_);
    renderer_ = std::make_unique<WindowManager>(text_renderer_.get());
    renderer_->Initialize();
    service_.windows = renderer_.get();
    service_.Pump();
  }
  void TearDown() override {
    if (renderer_) renderer_->DestroyAllWindows();
    if (source_ && sink_cookie_ != TF_INVALID_COOKIE)
      source_->UnadviseSink(sink_cookie_);
    source_.reset();
    if (document_) document_->Pop(TF_POPF_ALL);
    context_.reset();
    document_.reset();
    if (service_.manager) service_.manager->Deactivate();
    service_.manager.reset();
    if (store_ && store_->window) ::DestroyWindow(store_->window);
    if (com_) ::CoUninitialize();
    config::ConfigHandler::SetConfigFileNameForTesting(original_config_);
  }
  void Key(UINT vk, UINT scan = 0, bool pump = true) {
    if (scan == 0) scan = ::MapVirtualKeyW(vk, MAPVK_VK_TO_VSC) & 0xff;
    const LPARAM flags = 1 | (scan << 16);
    BOOL eaten = FALSE;
    EXPECT_EQ(TipKeyeventHandler::OnTestKeyDown(&service_, context_.get(), vk,
                                                flags, &eaten),
              S_OK);
    if (eaten) {
      EXPECT_EQ(TipKeyeventHandler::OnKeyDown(&service_, context_.get(), vk,
                                              flags, &eaten),
                S_OK);
    }
    if (!eaten && !store_->read_only &&
        (vk == VK_RETURN || vk == VK_SPACE || vk == VK_TAB ||
         (vk >= '0' && vk <= '9'))) {
      store_->TypeNative(vk == VK_RETURN ? L'\n' : static_cast<wchar_t>(vk));
    }
    if (pump) service_.Pump();
  }
  void Type(std::string_view keys) {
    for (const char c : keys) Key(static_cast<UINT>(c - 'a' + 'A'));
  }
  KoreanContextState& State() {
    return *service_.private_context.korean_state();
  }

  TestService service_;
  wil::com_ptr_nothrow<TextStore> store_;
  wil::com_ptr_nothrow<ITfDocumentMgr> document_;
  wil::com_ptr_nothrow<ITfContext> context_;
  wil::com_ptr_nothrow<ITfSource> source_;
  DWORD sink_cookie_ = TF_INVALID_COOKIE;
  std::unique_ptr<TextRenderer> text_renderer_;
  std::unique_ptr<WindowManager> renderer_;
  bool com_ = false;
  std::string original_config_;
};

TEST_F(KoreanTsfTest, DrawnRowAndArmedRowHaveSeparateReceipts) {
  State().session.EnableSuggestions({});
  Type("gkr");
  ASSERT_TRUE(State().session.SuggestionPresented());
  service_.defer_render = true;
  Key(VK_DOWN);
  EXPECT_FALSE(State().session.SuggestionPresented());
  Key(VK_RETURN);
  EXPECT_EQ(store_->text, L"학");
  service_.defer_render = false;
  Key(VK_SPACE);
  Type("gkr");
  ASSERT_TRUE(State().session.SuggestionPresented());
  Key(VK_DOWN);
  ASSERT_TRUE(State().session.SuggestionPresented());
  renderer_->HideAllWindows();
  Key('1');
  EXPECT_TRUE(store_->text.ends_with(L" 학1"));
}

TEST_F(KoreanTsfTest, NextWordLeavesFollowingTextAndSpacesIntact) {
  State().session.EnableSuggestions({});
  Type("rlwhs");  // 기존
  Key(VK_RETURN);
  store_->PlaceCaret(0);
  Type("gkrry");  // 학교
  Key(VK_SPACE);
  EXPECT_EQ(store_->text, L"학교 기존");
  EXPECT_FALSE(State().session.HasSuggestions());
  store_->PlaceCaret(store_->End());
  Key(VK_SPACE);
  ASSERT_TRUE(State().session.SuggestionPresented());
  Key(VK_TAB);
  EXPECT_EQ(std::ranges::count(store_->text, L' '), 2);
  EXPECT_GT(store_->text.size(), std::wstring_view(L"학교 기존 ").size());
}

TEST_F(KoreanTsfTest, PrivateScopeChangeRevokesRenderedSuggestion) {
  State().session.EnableSuggestions({.learning = true});
  Type("gkr");
  ASSERT_TRUE(State().session.SuggestionPresented());
  store_->SetScope(IS_PRIVATE);
  TipEditSession::OnLayoutChangedAsync(&service_, context_.get());
  service_.Pump();
  EXPECT_FALSE(State().session.HasSuggestions());
  Key(VK_RETURN);
  EXPECT_EQ(store_->text, L"학");
}

TEST_F(KoreanTsfTest, ChangingHistoryPolicyRevokesRenderedSuggestion) {
  for (const auto level :
       {config::Config::DEFAULT_HISTORY, config::Config::NO_HISTORY,
        config::Config::READ_ONLY}) {
    config::Config settings;
    config::ConfigHandler::GetDefaultConfig(&settings);
    config::ConfigHandler::SetConfig(settings);
    State().session.EnableSuggestions({.learning = true});
    if (!store_->text.empty()) Key(VK_SPACE);
    Type("gkr");
    ASSERT_TRUE(State().session.SuggestionPresented());
    settings.set_incognito_mode(level == config::Config::DEFAULT_HISTORY);
    settings.set_history_learning_level(level);
    config::ConfigHandler::SetConfig(settings);
    TipEditSession::OnLayoutChangedAsync(&service_, context_.get());
    service_.Pump();
    EXPECT_FALSE(State().session.HasSuggestions());
    Key(VK_RETURN);
    EXPECT_TRUE(store_->text.ends_with(L"학"));
  }
}

TEST_F(KoreanTsfTest, ReadOnlyHostCannotSelectDisplayedSuggestion) {
  State().session.EnableSuggestions({.learning = true});
  Type("gkr");
  ASSERT_TRUE(State().session.SuggestionPresented());
  store_->SetReadOnly();
  TipEditSession::OnLayoutChangedAsync(&service_, context_.get());
  service_.Pump();
  EXPECT_FALSE(State().session.HasSuggestions());
  Key(VK_TAB);
  EXPECT_EQ(store_->text, L"학");
}

TEST_F(KoreanTsfTest, HidingDuringLockWaitFallsBackToOrdinaryEnterOnce) {
  State().session.EnableSuggestions({});
  Type("gkr");
  Key(VK_DOWN);
  ASSERT_TRUE(State().session.SuggestionPresented());
  store_->deny_sync = true;
  store_->hold_async = true;
  Key(VK_RETURN, 0, false);
  renderer_->HideAllWindows();
  store_->GrantPending();
  service_.Pump();
  EXPECT_EQ(store_->text, L"학");
  EXPECT_EQ(service_.replays, 0);
  EXPECT_FALSE(State().session.HasSuggestions());
  EXPECT_GT(store_->refused, 0);
}

TEST_F(KoreanTsfTest, FocusRoundTripInvalidatesQueuedSuggestion) {
  State().session.EnableSuggestions({});
  Type("gkr");
  ASSERT_TRUE(State().session.SuggestionPresented());
  store_->deny_sync = true;
  store_->hold_async = true;
  Key(VK_DOWN, 0, false);
  const auto generation = State().suggestion_generation;
  ASSERT_TRUE(SUCCEEDED(service_.manager->SetFocus(nullptr)));
  service_.thread.IncrementFocusRevision();
  TipEditSession::SubmitKorean(&service_, context_.get(), false);
  ASSERT_TRUE(SUCCEEDED(service_.manager->SetFocus(document_.get())));
  service_.thread.IncrementFocusRevision();
  store_->GrantPending();
  service_.Pump();
  EXPECT_GT(State().suggestion_generation, generation);
  EXPECT_FALSE(State().session.HasSuggestions());
  EXPECT_EQ(store_->text, L"학");
}

TEST_F(KoreanTsfTest, AcceptedHangulIsAvailableForHanjaReconversion) {
  State().session.EnableSuggestions({});
  Type("gkr");
  ASSERT_TRUE(State().session.SuggestionPresented());
  Key(VK_TAB);
  ASSERT_NE(store_->text, L"학");
  EXPECT_EQ(State().recent_hangul, store_->text);
  EXPECT_TRUE(State().recent_hangul_range);
}

TEST_F(KoreanTsfTest, ReportsAddedComAndRendererLatency) {
  constexpr int samples = 80;
  constexpr std::string_view word = "gkrry rkdy 123 ";
  std::vector<double> overhead;
  std::vector<double> refused;
  std::vector<double> paints;
  // The shipping sender coalesces commands off the key thread. Drain a sample
  // of its latest commands through the real renderer and measure paint
  // separately from the input path.
  service_.defer_render = true;
  const auto sample = [&](bool enabled, bool reject, bool probe_render) {
    KoreanSuggestionOptions options;
    if (enabled) {
      options.learning = true;
    } else {
      options.completion = options.next_word = options.typo = options.number =
          options.date = options.emoji = options.repair = options.spacing =
              false;
    }
    State().session.EnableSuggestions(options);
    std::vector<double> times;
    for (char c : word) {
      const UINT vk = c >= 'a' && c <= 'z' ? c - 'a' + 'A' : c;
      store_->deny_sync = reject;
      store_->hold_async = reject;
      const auto start = Clock::now();
      Key(vk, 0, false);
      if (store_->HasPending()) {
        const auto release = Clock::now() + std::chrono::microseconds(250);
        while (Clock::now() < release) {
          YieldProcessor();
        }
      }
      store_->GrantPending();
      service_.Pump();
      times.push_back(
          std::chrono::duration<double, std::milli>(Clock::now() - start)
              .count());
      if (enabled && probe_render && (c == 'y' || c == '3') &&
          service_.pending_render && service_.pending_render->visible()) {
        const auto draw_start = Clock::now();
        renderer_->UpdateLayout(*service_.pending_render);
        service_.pending_render.reset();
        service_.Pump();
        paints.push_back(
            std::chrono::duration<double, std::milli>(Clock::now() - draw_start)
                .count());
      }
    }
    return times;
  };
  for (int i = 0; i < samples; ++i) {
    const bool reject = i % 8 == 0;
    const auto first = sample(i % 2 != 0, reject, i % 2 == 0);
    const auto second = sample(i % 2 == 0, reject, i % 2 == 0);
    for (size_t k = 0; k < first.size(); ++k) {
      (reject ? refused : overhead)
          .push_back(i % 2 == 0 ? second[k] - first[k] : first[k] - second[k]);
    }
  }
  const auto percentile = [](const std::vector<double>& times, size_t pct) {
    return times[(times.size() * pct + 99) / 100 - 1];
  };
  const auto report = [&](std::string_view kind, std::vector<double>& times) {
    std::ranges::sort(times);
    const auto p95 = percentile(times, 95);
    const auto p99 = percentile(times, 99);
    std::cout << "TSF " << kind << " added ms, n=" << times.size()
              << " p95=" << p95 << " p99=" << p99 << '\n';
    EXPECT_LE(p95, 2.0);
    EXPECT_LE(p99, 5.0);
  };
  report("sync", overhead);
  report("refused sync then async", refused);
  ASSERT_GT(paints.size(), 1);
  const double first_paint = paints.front();
  paints.erase(paints.begin());
  std::ranges::sort(paints);
  std::cout << "TSF draw-to-receipt ms, first=" << first_paint
            << " warm n=" << paints.size() << " p95=" << percentile(paints, 95)
            << " p99=" << percentile(paints, 99) << '\n';
  EXPECT_GT(store_->refused, 0);
  EXPECT_GT(service_.edits, 0);
  EXPECT_GT(service_.rendered, 0);
  EXPECT_GT(service_.receipts, 0);
}

}  // namespace
}  // namespace mozc::win32::tsf
