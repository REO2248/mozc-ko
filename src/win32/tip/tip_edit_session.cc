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

#include "win32/tip/tip_edit_session.h"

#include <msctf.h>
#include <wil/com.h>
#include <wil/resource.h>
#include <windows.h>

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/log/check.h"
#include "base/win32/com.h"
#include "base/win32/wide_char.h"
#include "client/client_interface.h"
#include "protocol/candidate_window.pb.h"
#include "protocol/commands.pb.h"
#include "session/korean_session.h"
#include "win32/base/conversion_mode_util.h"
#include "win32/base/deleter.h"
#include "win32/base/input_state.h"
#include "win32/tip/tip_composition_util.h"
#include "win32/tip/tip_dll_module.h"
#include "win32/tip/tip_edit_session_impl.h"
#include "win32/tip/tip_input_mode_manager.h"
#include "win32/tip/tip_private_context.h"
#include "win32/tip/tip_range_util.h"
#include "win32/tip/tip_status.h"
#include "win32/tip/tip_surrounding_text.h"
#include "win32/tip/tip_text_service.h"
#include "win32/tip/tip_thread_context.h"
#include "win32/tip/tip_transitory_extension.h"
#include "win32/tip/tip_ui_handler.h"

namespace mozc {
namespace win32 {
namespace tsf {
namespace {

using ::mozc::commands::CandidateWindow;
using ::mozc::commands::DeletionRange;
using ::mozc::commands::Output;
using ::mozc::commands::SessionCommand;
using Candidate = ::mozc::commands::CandidateWindow_Candidate;
using CompositionMode = ::mozc::commands::CompositionMode;
using SpecialKey = ::mozc::commands::KeyEvent_SpecialKey;
using CommandType = ::mozc::commands::SessionCommand::CommandType;

std::shared_ptr<KoreanContextState> GetKoreanState(TipTextService* service,
                                                   ITfContext* context) {
  auto* state = service->GetPrivateContext(context);
  return state ? state->korean_state() : nullptr;
}

// A commit-only store holds the preedit in the session, and its transitory
// context can be re-attached to another control with no focus notification.
// The old control can no longer be written through this context, and writing
// to the new one would put the syllable in the wrong place, so the held
// preedit is dropped. Boundaries that precede the move (keys, clicks, focus
// changes, Hangul toggle) still commit it normally.
bool DropReattachedHeldPreedit(TipTextService* service, ITfContext* context,
                               KoreanContextState& state) {
  if (!state.held_window || state.composition || !state.session.IsComposing() ||
      state.editing || state.edit || state.key_requested ||
      state.close.pending || !state.keys.empty() ||
      !TipEditSessionImpl::UsesCommitOnlyKoreanInput(context)) {
    return false;
  }
  const HWND attached = TipEditSessionImpl::GetAttachedWindow(context);
  if (!attached || attached == state.held_window) {
    return false;
  }
  const bool had_suggestions = state.session.HasSuggestions();
  state.AbandonEdit();
  if (had_suggestions) service->PostUIUpdateMessage();
  return true;
}

bool MatchesKoreanFocus(TipTextService* service, ITfContext* context,
                        const KoreanNativeKey& key) {
  BOOL thread_focus = FALSE;
  return service->GetThreadContext() &&
         SUCCEEDED(service->GetThreadManager()->IsThreadFocus(&thread_focus)) &&
         thread_focus &&
         service->GetThreadContext()->GetFocusRevision() ==
             key.focus_revision &&
         TipEditSession::IsFocusedContext(service, context);
}

bool RequestKoreanKeyAsync(TipTextService* service, ITfContext* context,
                           const std::shared_ptr<KoreanContextState>& state);

// Hands a key the TIP does not claim back to the host through the native
// replay hook, if the key is still current.
bool ReplayHostKey(TipTextService* service, ITfContext* context,
                   const std::shared_ptr<KoreanContextState>& state,
                   const KoreanNativeKey& key) {
  if (key.action == KoreanNativeKey::Action::kKey && !key.consumed &&
      key.window && key.window == ::GetFocus() &&
      state->input_revision == key.input_revision &&
      (!key.selection_revision ||
       state->selection_revision == *key.selection_revision) &&
      MatchesKoreanFocus(service, context, key)) {
    state->replay_pending = service->PostKoreanReplay(context, key);
    return state->replay_pending;
  }
  return false;
}

void FinishKoreanKey(TipTextService* service, ITfContext* context,
                     const std::shared_ptr<KoreanContextState>& state) {
  const KoreanNativeKey key = std::move(state->keys.front());
  state->keys.pop_front();
  ReplayHostKey(service, context, state, key);
  if (!state->keys.empty() || state->retired) {
    service->PostKoreanWork();
  }
}

class KoreanKeyEditSession final : public TipComImplements<ITfEditSession> {
 public:
  KoreanKeyEditSession(TipTextService* service, ITfContext* context,
                       std::shared_ptr<KoreanContextState> state, bool async)
      : service_(service),
        context_(context),
        state_(std::move(state)),
        async_(async) {}

  STDMETHODIMP DoEditSession(TfEditCookie cookie) override {
    ran_ = true;
    if (GetKoreanState(service_.get(), context_.get()) != state_ ||
        state_->keys.empty()) {
      return S_OK;
    }
    auto& key = state_->keys.front();
    const HRESULT result = Apply(cookie, key);
    key.consumed = key.consumed || eaten_;
    eaten_ = key.consumed;
    state_->key_requested = false;
    if (FAILED(result)) {
      if (!async_) {
        return E_PENDING;
      }
      if (!key.attempts.exhausted() &&
          (service_->PostKoreanWork() ||
           RequestKoreanKeyAsync(service_.get(), context_.get(), state_))) {
        return S_OK;
      }
      const bool had_candidates = state_->session.candidates() != nullptr;
      state_->AbandonEdit();
      if (had_candidates) {
        service_->PostUIUpdateMessage();
      }
    }

    if (async_) {
      FinishKoreanKey(service_.get(), context_.get(), state_);
    } else {
      state_->keys.pop_front();
      if (!state_->keys.empty()) {
        service_->PostKoreanWork();
      }
    }
    return S_OK;
  }
  BOOL eaten() const { return eaten_; }
  bool ran() const { return ran_; }

 private:
  HRESULT Apply(TfEditCookie cookie, const KoreanNativeKey& key) {
    using Action = KoreanNativeKey::Action;
    const bool focused =
        MatchesKoreanFocus(service_.get(), context_.get(), key);
    if (state_->close.pending && !state_->edit) {
      const HRESULT result = TipEditSessionImpl::EndKoreanComposition(
          service_.get(), context_.get(), cookie, state_);
      if (FAILED(result)) {
        return result;
      }
    }
    if (key.action != Action::kKey) {
      const bool mode =
          key.action == Action::kSetMode || key.action == Action::kModeChanged;
      eaten_ = TRUE;
      if (!mode || !key.open) {
        state_->close.pending = true;
        const HRESULT result = TipEditSessionImpl::EndKoreanComposition(
            service_.get(), context_.get(), cookie, state_);
        if (FAILED(result)) {
          return result;
        }
      }
      if (mode && focused) {
        if (key.action == Action::kSetMode) {
          state_->changing_mode = true;
          const bool changed = TipStatus::SetIMEOpen(
              service_->GetThreadManager(), service_->GetClientID(), key.open);
          state_->changing_mode = false;
          return changed ? S_OK : E_FAIL;
        }
        service_->GetThreadContext()
            ->GetInputModeManager()
            ->OnChangeKoreanOpenClose(key.open);
        service_->PostUIUpdateMessage();
      }
      return S_OK;
    }

    if (state_->abandoned ||
        key.key.kind == KoreanSession::Key::Kind::kModifier ||
        key.key.kind == KoreanSession::Key::Kind::kKeyUp ||
        (!state_->edit && (state_->input_revision != key.input_revision ||
                           (key.selection_revision &&
                            state_->selection_revision !=
                                *key.selection_revision) ||
                           (!focused && !state_->composition)))) {
      return S_OK;
    }
    if (!state_->edit && !focused &&
        (key.key.kind == KoreanSession::Key::Kind::kHanja ||
         state_->session.HasHanja())) {
      state_->CancelHanja();
      service_->PostUIUpdateMessage();
      eaten_ = TRUE;
      return S_OK;
    }
    return TipEditSessionImpl::ApplyKoreanKey(service_.get(), context_.get(),
                                              cookie, key, &eaten_);
  }

  wil::com_ptr_nothrow<TipTextService> service_;
  wil::com_ptr_nothrow<ITfContext> context_;
  std::shared_ptr<KoreanContextState> state_;
  bool async_;
  bool ran_ = false;
  BOOL eaten_ = FALSE;
};

class PendingUnwrittenHanjaEditSession final
    : public TipComImplements<ITfEditSession> {
 public:
  PendingUnwrittenHanjaEditSession(TipTextService* service, ITfContext* context,
                                   std::shared_ptr<KoreanContextState> state)
      : service_(service), context_(context), state_(std::move(state)) {}

  STDMETHODIMP DoEditSession(TfEditCookie cookie) override {
    if (GetKoreanState(service_.get(), context_.get()) != state_ ||
        state_->pending_hanja_replacement.empty() ||
        !state_->pending_hanja_write_ready) {
      return S_OK;
    }
    const bool current =
        state_->pending_hanja_window == ::GetFocus() &&
        state_->pending_hanja_window ==
            TipEditSessionImpl::GetAttachedWindow(context_.get()) &&
        state_->pending_hanja_focus_revision ==
            service_->GetThreadContext()->GetFocusRevision() &&
        TipEditSessionImpl::UsesCommitOnlyKoreanInput(context_.get());
    if (!current) {
      state_->ClearPendingHanjaReplacement();
      return S_OK;
    }
    const std::wstring text = state_->pending_hanja_replacement;
    const auto insert = ComQuery<ITfInsertAtSelection>(context_.get());
    wil::com_ptr_nothrow<ITfRange> inserted;
    state_->editing = true;
    const HRESULT result =
        insert ? insert->InsertTextAtSelection(cookie, 0, text.data(),
                                               text.size(), &inserted)
               : E_FAIL;
    state_->editing = false;
    if (FAILED(result)) {
      return E_PENDING;
    }
    state_->ClearPendingHanjaReplacement();
    state_->pending_caret = std::move(inserted);
    state_->ClearCommittedPrefix();
    return S_OK;
  }

 private:
  wil::com_ptr_nothrow<TipTextService> service_;
  wil::com_ptr_nothrow<ITfContext> context_;
  std::shared_ptr<KoreanContextState> state_;
};

bool RequestPendingUnwrittenHanja(
    TipTextService* service, ITfContext* context,
    const std::shared_ptr<KoreanContextState>& state) {
  auto edit =
      MakeComPtr<PendingUnwrittenHanjaEditSession>(service, context, state);
  if (!edit) return false;
  HRESULT edit_result = E_FAIL;
  const HRESULT request =
      context->RequestEditSession(service->GetClientID(), edit.get(),
                                  TF_ES_ASYNC | TF_ES_READWRITE, &edit_result);
  return SUCCEEDED(request) &&
         (SUCCEEDED(edit_result) || edit_result == E_PENDING);
}

class ParentSpacingEditSession final : public TipComImplements<ITfEditSession> {
 public:
  ParentSpacingEditSession(TipTextService* service, ITfContext* child_context,
                           ITfContext* parent_context,
                           std::shared_ptr<KoreanContextState> state, bool write)
      : service_(service),
        child_context_(child_context),
        parent_context_(parent_context),
        state_(std::move(state)),
        write_(write) {}

  STDMETHODIMP DoEditSession(TfEditCookie cookie) override {
    if (GetKoreanState(service_.get(), child_context_.get()) != state_) {
      return S_OK;
    }
    const HRESULT result =
        write_ ? TipEditSessionImpl::ApplyParentSpacingReconversion(
                     service_.get(), child_context_.get(),
                     parent_context_.get(), cookie, state_)
               : TipEditSessionImpl::StartParentSpacingReconversion(
                     service_.get(), child_context_.get(),
                     parent_context_.get(), cookie, state_);
    if (result != S_OK) {
      // Both S_FALSE (verification declined) and failures drop the pending
      // request; otherwise the work loop would keep asking for it.
      state_->ClearPendingParentSpacing();
    } else if (!write_) {
      state_->parent_spacing_probe_pending = false;
    }
    return S_OK;
  }

 private:
  wil::com_ptr_nothrow<TipTextService> service_;
  wil::com_ptr_nothrow<ITfContext> child_context_;
  wil::com_ptr_nothrow<ITfContext> parent_context_;
  std::shared_ptr<KoreanContextState> state_;
  bool write_ = false;
};

class ParentHanjaEditSession final : public TipComImplements<ITfEditSession> {
 public:
  ParentHanjaEditSession(TipTextService* service, ITfContext* child_context,
                         ITfContext* parent_context,
                         std::shared_ptr<KoreanContextState> state)
      : service_(service),
        child_context_(child_context),
        parent_context_(parent_context),
        state_(std::move(state)) {}

  STDMETHODIMP DoEditSession(TfEditCookie cookie) override {
    if (GetKoreanState(service_.get(), child_context_.get()) != state_) {
      return S_OK;
    }
    const HRESULT result = TipEditSessionImpl::ApplyParentHanjaReplacement(
        service_.get(), child_context_.get(), parent_context_.get(), cookie,
        state_);
    if (result != S_OK) {
      state_->ClearPendingParentHanja();
    }
    return S_OK;
  }

 private:
  wil::com_ptr_nothrow<TipTextService> service_;
  wil::com_ptr_nothrow<ITfContext> child_context_;
  wil::com_ptr_nothrow<ITfContext> parent_context_;
  std::shared_ptr<KoreanContextState> state_;
};

bool RequestParentHanja(TipTextService* service, ITfContext* context,
                        const std::shared_ptr<KoreanContextState>& state) {
  const auto parent = TipTransitoryExtension::AsFullContext(context);
  if (!parent || parent.get() == context ||
      state->pending_parent_hanja_context.get() != parent.get()) {
    return false;
  }
  auto edit = MakeComPtr<ParentHanjaEditSession>(service, context, parent.get(),
                                                 state);
  if (!edit) return false;
  HRESULT edit_result = E_FAIL;
  const HRESULT request = parent->RequestEditSession(
      service->GetClientID(), edit.get(), TF_ES_ASYNC | TF_ES_READWRITE,
      &edit_result);
  return SUCCEEDED(request) &&
         (SUCCEEDED(edit_result) || edit_result == E_PENDING);
}

bool RequestParentSpacing(TipTextService* service, ITfContext* context,
                          const std::shared_ptr<KoreanContextState>& state,
                          bool write) {
  const auto parent = TipTransitoryExtension::AsFullContext(context);
  if (!parent || parent.get() == context) return false;
  if (write && state->pending_parent_spacing_context.get() != parent.get()) {
    // The child was re-attached to another parent after the probe. The pending
    // range belongs to the previous parent and must not be written.
    return false;
  }
  auto edit = MakeComPtr<ParentSpacingEditSession>(
      service, context, parent.get(), state, write);
  if (!edit) return false;
  HRESULT edit_result = E_FAIL;
  const HRESULT request = parent->RequestEditSession(
      service->GetClientID(), edit.get(), TF_ES_ASYNC | TF_ES_READWRITE,
      &edit_result);
  return SUCCEEDED(request) &&
         (SUCCEEDED(edit_result) || edit_result == E_PENDING);
}

bool RequestKoreanKeyAsync(TipTextService* service, ITfContext* context,
                           const std::shared_ptr<KoreanContextState>& state) {
  if (state->key_requested || state->replay_pending || state->keys.empty()) {
    return true;
  }
  while (state->keys.front().attempts.Take()) {
    auto edit = MakeComPtr<KoreanKeyEditSession>(service, context, state, true);
    if (!edit) {
      break;
    }
    state->key_requested = true;
    HRESULT edit_result = E_FAIL;
    const HRESULT request = context->RequestEditSession(
        service->GetClientID(), edit.get(), TF_ES_ASYNC | TF_ES_READWRITE,
        &edit_result);
    if (SUCCEEDED(request) && SUCCEEDED(edit_result)) {
      return true;
    }
    state->key_requested = false;
    if (request == TF_E_DISCONNECTED || edit_result == TF_E_DISCONNECTED) {
      ++state->revision;
      state->composition.reset();
      break;
    }
  }
  state->AbandonEdit();
  return false;
}

class EndKoreanCompositionEditSession final
    : public TipComImplements<ITfEditSession> {
 public:
  EndKoreanCompositionEditSession(TipTextService* service, ITfContext* context,
                                  std::shared_ptr<KoreanContextState> state)
      : service_(service),
        context_(context),
        state_(std::move(state)),
        revision_(state_->revision) {}

  STDMETHODIMP DoEditSession(TfEditCookie cookie) override {
    const auto current = GetKoreanState(service_.get(), context_.get());
    if ((current != state_ && (current || !state_->retired)) ||
        state_->revision != revision_) {
      return S_OK;
    }
    state_->close.requested = false;
    const HRESULT result = TipEditSessionImpl::EndKoreanComposition(
        service_.get(), context_.get(), cookie, state_);
    if (FAILED(result) &&
        !(state_->close.Retry() && service_->PostKoreanWork())) {
      state_->AbandonEdit();
    }
    if (state_->retired && !state_->close.pending) {
      service_->PostKoreanWork();
    }
    return result;
  }

 private:
  wil::com_ptr_nothrow<TipTextService> service_;
  wil::com_ptr_nothrow<ITfContext> context_;
  std::shared_ptr<KoreanContextState> state_;
  uint64_t revision_;
};

// This class is an implementation class for the ITfEditSession classes, which
// is an observer for exclusively updating the text store of a TSF thread
// manager.
class AsyncLayoutChangeEditSessionImpl final
    : public TipComImplements<ITfEditSession> {
 public:
  AsyncLayoutChangeEditSessionImpl(
      wil::com_ptr_nothrow<TipTextService> text_service,
      wil::com_ptr_nothrow<ITfContext> context)
      : text_service_(std::move(text_service)), context_(std::move(context)) {}

  // The ITfEditSession interface method.
  // This function is called back by the TSF thread manager when an edit
  // request is granted.
  STDMETHODIMP DoEditSession(TfEditCookie read_cookie) override {
    // Ignore the returned code as TipUiHandler::UpdateUI will be called
    // anyway.
    text_service_->GetThreadContext()
        ->GetInputModeManager()
        ->OnMoveFocusedWindow();

    TipEditSessionImpl::RefreshKoreanSuggestions(text_service_.get(),
                                                 context_.get(), read_cookie);
    TipEditSessionImpl::UpdateUI(text_service_.get(), context_.get(),
                                 read_cookie);
    return S_OK;
  }

 private:
  wil::com_ptr_nothrow<TipTextService> text_service_;
  wil::com_ptr_nothrow<ITfContext> context_;
};

bool OnLayoutChangedAsyncImpl(TipTextService* text_service,
                              ITfContext* context) {
  if (!text_service || !context) {
    return false;
  }

  auto edit_session =
      MakeComPtr<AsyncLayoutChangeEditSessionImpl>(text_service, context);

  HRESULT edit_session_result = S_OK;
  const HRESULT hr = context->RequestEditSession(
      text_service->GetClientID(), edit_session.get(),
      TF_ES_ASYNCDONTCARE | TF_ES_READ, &edit_session_result);
  return SUCCEEDED(hr) && SUCCEEDED(edit_session_result);
}

// This class is an implementation class for the ITfEditSession classes, which
// is an observer for exclusively updating the text store of a TSF thread
// manager.
class AsyncSetFocusEditSessionImpl final
    : public TipComImplements<ITfEditSession> {
 public:
  AsyncSetFocusEditSessionImpl(
      wil::com_ptr_nothrow<TipTextService> text_service,
      wil::com_ptr_nothrow<ITfContext> context)
      : text_service_(std::move(text_service)),
        context_(std::move(context)),
        focus_revision_(text_service_->GetThreadContext()->GetFocusRevision()) {
  }

  // The ITfEditSession interface method.
  // This function is called back by the TSF thread manager when an edit
  // request is granted.
  STDMETHODIMP DoEditSession(TfEditCookie read_cookie) override {
    std::vector<InputScope> input_scopes;
    wil::com_ptr_nothrow<ITfRange> selection_range;
    TfActiveSelEnd active_sel_end = TF_AE_NONE;
    if (SUCCEEDED(TipRangeUtil::GetDefaultSelection(
            context_.get(), read_cookie, &selection_range, &active_sel_end))) {
      TipRangeUtil::GetInputScopes(selection_range.get(), read_cookie,
                                   &input_scopes);
    }
    if (!text_service_->GetThreadContext() ||
        focus_revision_ !=
            text_service_->GetThreadContext()->GetFocusRevision() ||
        !TipEditSession::IsFocusedContext(text_service_.get(),
                                          context_.get())) {
      return S_OK;
    }
    ITfThreadMgr* thread_manager = text_service_->GetThreadManager();
    TipThreadContext* thread_context = text_service_->GetThreadContext();
    DWORD system_input_mode = 0;
    if (!TipStatus::GetInputModeConversion(
            thread_manager, text_service_->GetClientID(), &system_input_mode)) {
      return E_FAIL;
    }
    auto* modes = thread_context->GetInputModeManager();
    const bool open = TipStatus::IsOpen(thread_manager);
    auto action = modes->OnSetFocus(open, system_input_mode, input_scopes);
#ifndef GOOGLE_JAPANESE_INPUT_BUILD
    if (modes->OnChangeKoreanOpenClose(open) ==
        TipInputModeManager::kUpdateUI) {
      action = TipInputModeManager::kUpdateUI;
    }
#endif
    if (action == TipInputModeManager::kUpdateUI) {
      TipEditSessionImpl::UpdateUI(text_service_.get(), context_.get(),
                                   read_cookie);
    }
    return S_OK;
  }

 private:
  wil::com_ptr_nothrow<TipTextService> text_service_;
  wil::com_ptr_nothrow<ITfContext> context_;
  int32_t focus_revision_;
};

bool OnUpdateOnOffModeAsync(TipTextService* text_service, ITfContext* context,
                            bool open) {
  auto* modes = text_service->GetThreadContext()->GetInputModeManager();
#ifdef GOOGLE_JAPANESE_INPUT_BUILD
  const auto action = modes->OnChangeOpenClose(open);
#else
  const auto action = modes->OnChangeKoreanOpenClose(open);
#endif
  if (action == TipInputModeManager::kUpdateUI) {
    return OnLayoutChangedAsyncImpl(text_service, context);
  }
  return true;
}

// This class is an implementation class for the ITfEditSession classes, which
// is an observer for exclusively updating the text store of a TSF thread
// manager.
class AsyncSwitchInputModeEditSessionImpl final
    : public TipComImplements<ITfEditSession> {
 public:
  AsyncSwitchInputModeEditSessionImpl(
      wil::com_ptr_nothrow<TipTextService> text_service,
      wil::com_ptr_nothrow<ITfContext> context, bool open, uint32_t native_mode)
      : text_service_(std::move(text_service)),
        context_(std::move(context)),
        open_(open),
        native_mode_(native_mode) {}

  // The ITfEditSession interface method.
  // This function is called back by the TSF thread manager when an edit
  // request is granted.
  STDMETHODIMP DoEditSession(TfEditCookie write_cookie) override {
    TipPrivateContext* private_context =
        text_service_->GetPrivateContext(context_.get());
    if (!private_context) {
      // This is an unmanaged context. It's OK. Nothing to do.
      return S_OK;
    }

    const TipInputModeManager* input_mode_manager =
        text_service_->GetThreadContext()->GetInputModeManager();

    CompositionMode mozc_mode = commands::HIRAGANA;
    if (!ConversionModeUtil::ToMozcMode(native_mode_, &mozc_mode)) {
      return E_FAIL;
    }
    Output output;
    if (!open_) {
      // The next on/off mode is OFF. Send TURN_OFF_IME to update the converter
      // state.
      SessionCommand command;
      command.set_type(commands::SessionCommand::TURN_OFF_IME);
      command.set_composition_mode(mozc_mode);
      if (!private_context->GetClient()->SendCommand(command, &output)) {
        return E_FAIL;
      }
    } else if (!input_mode_manager->GetEffectiveOpenClose()) {
      // The next on/off mode is ON but the state of input mode manager is
      // OFF. Send TURN_ON_IME to update the converter state.
      SessionCommand command;
      command.set_type(commands::SessionCommand::TURN_ON_IME);
      command.set_composition_mode(mozc_mode);
      if (!private_context->GetClient()->SendCommand(command, &output)) {
        return E_FAIL;
      }
    } else {
      // The next on/off mode and the state of input mode manager is
      // consistent. Send SWITCH_COMPOSITION_MODE to update the converter state.
      SessionCommand command;
      command.set_type(SessionCommand::SWITCH_COMPOSITION_MODE);
      command.set_composition_mode(mozc_mode);
      if (!private_context->GetClient()->SendCommand(command, &output)) {
        return E_FAIL;
      }
    }
    return TipEditSessionImpl::UpdateContext(
        text_service_.get(), context_.get(), write_cookie, output);
  }

 private:
  wil::com_ptr_nothrow<TipTextService> text_service_;
  wil::com_ptr_nothrow<ITfContext> context_;
  bool open_;
  uint32_t native_mode_;
};

bool OnSwitchInputModeAsync(TipTextService* text_service, ITfContext* context,
                            bool open, uint32_t native_mode) {
  auto edit_session = MakeComPtr<AsyncSwitchInputModeEditSessionImpl>(
      text_service, context, open, native_mode);

  HRESULT edit_session_result = S_OK;
  const HRESULT hr = context->RequestEditSession(
      text_service->GetClientID(), edit_session.get(),
      TF_ES_ASYNCDONTCARE | TF_ES_READWRITE, &edit_session_result);
  return SUCCEEDED(hr) && SUCCEEDED(edit_session_result);
}

// This class is an implementation class for the ITfEditSession classes, which
// is an observer for exclusively updating the text store of a TSF thread
// manager.
class AsyncSessionCommandEditSessionImpl final
    : public TipComImplements<ITfEditSession> {
 public:
  AsyncSessionCommandEditSessionImpl(
      wil::com_ptr_nothrow<TipTextService> text_service,
      wil::com_ptr_nothrow<ITfContext> context,
      const SessionCommand& session_command)
      : text_service_(std::move(text_service)),
        context_(std::move(context)),
        session_command_(session_command) {}

  // The ITfEditSession interface method.
  // This function is called back by the TSF thread manager when an edit
  // request is granted.
  STDMETHODIMP DoEditSession(TfEditCookie write_cookie) override {
#ifndef GOOGLE_JAPANESE_INPUT_BUILD
    return S_FALSE;
#endif
    Output output;
    TipPrivateContext* private_context =
        text_service_->GetPrivateContext(context_.get());
    if (private_context == nullptr) {
      return E_FAIL;
    }
    if (!private_context->GetClient()->SendCommand(session_command_, &output)) {
      return E_FAIL;
    }
    return TipEditSessionImpl::UpdateContext(
        text_service_.get(), context_.get(), write_cookie, output);
  }

 private:
  wil::com_ptr_nothrow<TipTextService> text_service_;
  wil::com_ptr_nothrow<ITfContext> context_;
  SessionCommand session_command_;
};

bool OnSessionCommandAsync(TipTextService* text_service, ITfContext* context,
                           const SessionCommand& session_command) {
  auto edit_session = MakeComPtr<AsyncSessionCommandEditSessionImpl>(
      text_service, context, session_command);

  HRESULT edit_session_result = S_OK;
  const HRESULT hr = context->RequestEditSession(
      text_service->GetClientID(), edit_session.get(),
      TF_ES_ASYNCDONTCARE | TF_ES_READWRITE, &edit_session_result);
  return SUCCEEDED(hr) && SUCCEEDED(edit_session_result);
}

bool TurnOnImeAndTryToReconvertFromIme(TipTextService* text_service,
                                       ITfContext* context) {
  if (context == nullptr) {
    return false;
  }

  TipSurroundingTextInfo info;
  bool need_async_edit_session = false;
  if (!TipSurroundingText::PrepareForReconversionFromIme(
          text_service, context, &info, &need_async_edit_session)) {
    return false;
  }

  // Currently this is not supported.
  if (info.in_composition) {
    return false;
  }

  std::string text_utf8 = WideToUtf8(info.selected_text);
  if (text_utf8.empty()) {
    const bool open = text_service->GetThreadContext()
                          ->GetInputModeManager()
                          ->GetEffectiveOpenClose();
    if (open) {
      return true;
    }
    // Currently Mozc server will not turn on IME when |text_utf8| is empty but
    // people expect IME will be turned on even when the reconversion does
    // nothing.  b/4225148.
    return OnUpdateOnOffModeAsync(text_service, context, true);
  }

  TipPrivateContext* private_context = text_service->GetPrivateContext(context);
  if (!private_context) {
    // This is an unmanaged context. It's OK. Nothing to do.
    return true;
  }

  Output output;
  {
    SessionCommand command;
    command.set_type(SessionCommand::CONVERT_REVERSE);
    command.set_text(text_utf8);
    if (!private_context->GetClient()->SendCommand(command, &output)) {
      return false;
    }
  }

  if (output.has_callback() && output.callback().has_session_command() &&
      output.callback().session_command().has_type()) {
    // do not allow recursive call.
    return false;
  }

  if (need_async_edit_session) {
    return TipEditSession::OnOutputReceivedAsync(text_service, context,
                                                 std::move(output));
  } else {
    return TipEditSession::OnOutputReceivedSync(text_service, context,
                                                std::move(output));
  }
}

bool UndoCommint(TipTextService* text_service, ITfContext* context) {
  if (context == nullptr) {
    return false;
  }

  TipPrivateContext* private_context = text_service->GetPrivateContext(context);
  if (!private_context) {
    // This is an unmanaged context. It's OK. Nothing to do.
    return true;
  }

  Output output;
  {
    SessionCommand command;
    command.set_type(SessionCommand::UNDO);
    if (!private_context->GetClient()->SendCommand(command, &output)) {
      return false;
    }
  }

  if (!output.has_deletion_range()) {
    return false;
  }

  const DeletionRange& deletion_range = output.deletion_range();
  if (deletion_range.offset() > 0 ||
      -deletion_range.offset() != deletion_range.length()) {
    return false;
  }
  const size_t num_characters_to_be_deleted_codepoint =
      -deletion_range.offset();
  if (!TipSurroundingText::DeletePrecedingText(
          text_service, context, num_characters_to_be_deleted_codepoint)) {
    // If TSF-based delete-preceding-text fails, use backspace forwarding as
    // a fall back.

    // Make sure the pending output does not have |deletion_range|.
    // Otherwise, an infinite loop will be created.
    Output pending_output = output;
    pending_output.clear_deletion_range();

    // actually |next_state| will be ignored in TSF Mozc.
    // So it is OK to pass the default value.
    InputState next_state;
    private_context->GetDeleter()->BeginDeletion(deletion_range.length(),
                                                 pending_output, next_state);
    return true;
  }

  if (output.has_callback() && output.callback().has_session_command() &&
      output.callback().session_command().has_type()) {
    // do not allow recursive call.
    return false;
  }

  // Undo commit should be called from and only from the key event handler.
  return TipEditSession::OnOutputReceivedSync(text_service, context,
                                              std::move(output));
}

bool IsCandidateFocused(const Output& output, uint32_t candidate_id) {
  if (!output.has_candidate_window()) {
    return false;
  }
  const CandidateWindow& candidate_window = output.candidate_window();

  if (!candidate_window.has_focused_index()) {
    return false;
  }
  const uint32_t focused_index = candidate_window.focused_index();
  for (size_t i = 0; i < candidate_window.candidate_size(); ++i) {
    const Candidate& candidate = candidate_window.candidate(i);
    if (candidate.index() != focused_index) {
      continue;
    }
    if (candidate.id() == candidate_id) {
      return true;
    }
  }
  return false;
}

// This class is an implementation class for the ITfEditSession classes, which
// is an observer for exclusively updating the text store of a TSF thread
// manager.
class SyncEditSessionImpl final : public TipComImplements<ITfEditSession> {
 public:
  SyncEditSessionImpl(wil::com_ptr_nothrow<TipTextService> text_service,
                      wil::com_ptr_nothrow<ITfContext> context, Output output)
      : text_service_(std::move(text_service)),
        context_(std::move(context)),
        output_(std::move(output)) {}

  // The ITfEditSession interface method.
  // This function is called back by the TSF thread manager when an edit
  // request is granted.
  STDMETHODIMP DoEditSession(TfEditCookie write_cookie) override {
    return TipEditSessionImpl::UpdateContext(
        text_service_.get(), context_.get(), write_cookie, output_);
  }

 private:
  wil::com_ptr_nothrow<TipTextService> text_service_;
  wil::com_ptr_nothrow<ITfContext> context_;
  Output output_;
};

enum EditSessionMode {
  kDontCare = 0,
  kAsync,
  kSync,
};

bool OnOutputReceivedImpl(TipTextService* text_service, ITfContext* context,
                          Output new_output, EditSessionMode mode) {
  if (new_output.has_callback() &&
      new_output.callback().has_session_command() &&
      new_output.callback().session_command().has_type()) {
    // Callback exists.
    const SessionCommand::CommandType& type =
        new_output.callback().session_command().type();
    switch (type) {
      case SessionCommand::CONVERT_REVERSE:
        return TurnOnImeAndTryToReconvertFromIme(text_service, context);
      case SessionCommand::UNDO:
        return UndoCommint(text_service, context);
      default:
        break;
    }
  }

  auto edit_session = MakeComPtr<SyncEditSessionImpl>(text_service, context,
                                                      std::move(new_output));

  TipThreadContext* thread_context = text_service->GetThreadContext();

  if (mode == kSync && thread_context->use_async_lock_in_key_handler()) {
    // A workaround for MS Word's failure mode.
    // See https://github.com/google/mozc/issues/819 for details.
    // TODO(https://github.com/google/mozc/issues/821): Remove this workaround.
    mode = kAsync;
  }

  DWORD edit_session_flag = TF_ES_READWRITE;
  switch (mode) {
    case kAsync:
      edit_session_flag |= TF_ES_ASYNC;
      break;
    case kSync:
      edit_session_flag |= TF_ES_SYNC;
      break;
    case kDontCare:
      edit_session_flag |= TF_ES_ASYNCDONTCARE;
      break;
    default:
      DCHECK(false) << "unknown mode: " << mode;
      break;
  }

  HRESULT edit_session_result = S_OK;
  const HRESULT hr = context->RequestEditSession(
      text_service->GetClientID(), edit_session.get(), edit_session_flag,
      &edit_session_result);

  if (mode == kSync && edit_session_result == TF_E_SYNCHRONOUS) {
    // A workaround for MS Word's failure mode.
    // See https://github.com/google/mozc/issues/819 for details.
    // TODO(https://github.com/google/mozc/issues/821): Remove this workaround.
    thread_context->set_use_async_lock_in_key_handler(true);
  }

  return SUCCEEDED(hr) && SUCCEEDED(edit_session_result);
}

// This class is an implementation class for the ITfEditSession classes, which
// is an observer for exclusively updating the text store of a TSF thread
// manager.
class SyncGetTextEditSessionImpl final
    : public TipComImplements<ITfEditSession> {
 public:
  SyncGetTextEditSessionImpl(wil::com_ptr_nothrow<TipTextService> text_service,
                             wil::com_ptr_nothrow<ITfRange> range,
                             bool check_composition)
      : text_service_(std::move(text_service)),
        range_(std::move(range)),
        check_composition_(check_composition) {}

  // The ITfEditSession interface method.
  // This function is called back by the TSF thread manager when an edit
  // request is granted.
  STDMETHODIMP DoEditSession(TfEditCookie read_cookie) override {
    HRESULT result = TipRangeUtil::GetText(range_.get(), read_cookie, &text_);
    if (FAILED(result)) {
      return result;
    }
    if (check_composition_) {
      wil::com_ptr_nothrow<ITfCompositionView> composition_view =
          TipCompositionUtil::GetCompositionViewFromRange(range_.get(),
                                                          read_cookie);
      is_composing_ = !!composition_view;
    }
    return S_OK;
  }

  const std::wstring& text() const { return text_; }
  bool is_composing() const { return is_composing_; }

 private:
  wil::com_ptr_nothrow<TipTextService> text_service_;
  wil::com_ptr_nothrow<ITfRange> range_;
  bool check_composition_ = false;
  std::wstring text_;
  bool is_composing_ = false;
};

// This class is an implementation class for the ITfEditSession classes, which
// is an observer for exclusively updating the text store of a TSF thread
// manager.
class AsyncSetTextEditSessionImpl final
    : public TipComImplements<ITfEditSession> {
 public:
  AsyncSetTextEditSessionImpl(wil::com_ptr_nothrow<TipTextService> text_service,
                              const std::wstring_view text,
                              wil::com_ptr_nothrow<ITfRange> range)
      : text_service_(std::move(text_service)),
        text_(text),
        range_(std::move(range)) {}

  // The ITfEditSession interface method.
  // This function is called back by the TSF thread manager when an edit
  // request is granted.
  STDMETHODIMP DoEditSession(TfEditCookie write_cookie) override {
    range_->SetText(write_cookie, 0, text_.data(), text_.size());
    return S_OK;
  }

 private:
  wil::com_ptr_nothrow<TipTextService> text_service_;
  const std::wstring text_;
  wil::com_ptr_nothrow<ITfRange> range_;
};

}  // namespace

bool TipEditSession::IsFocusedContext(TipTextService* service,
                                      ITfContext* context) {
  auto* manager = service->GetThreadManager();
  wil::com_ptr_nothrow<ITfDocumentMgr> document;
  wil::com_ptr_nothrow<ITfContext> top;
  return manager && SUCCEEDED(manager->GetFocus(&document)) && document &&
         SUCCEEDED(document->GetTop(&top)) && top.get() == context;
}

bool TipEditSession::CancelRendererCandidates(TipTextService* service,
                                              WPARAM token, HWND window) {
  auto* manager = service->GetThreadManager();
  wil::com_ptr_nothrow<ITfDocumentMgr> document;
  wil::com_ptr_nothrow<ITfContext> context;
  if (!manager || FAILED(manager->GetFocus(&document)) || !document ||
      FAILED(document->GetTop(&context)) || !context) {
    return false;
  }
  auto* thread = service->GetThreadContext();
  auto state = GetKoreanState(service, context.get());
  if (!thread || !state ||
      !state->CancelRendererCandidates(
          service->renderer_callback_window_handle(), token, window,
          thread->GetFocusRevision())) {
    return false;
  }
  // Match Esc's UI update without entering the renderer synchronously.
  service->PostUIUpdateMessage();
  return true;
}

bool TipEditSession::KoreanModeForNewKey(TipTextService* service,
                                         ITfContext* context) {
  bool open = TipStatus::IsOpen(service->GetThreadManager());
  if (auto state = GetKoreanState(service, context)) {
    for (const auto& key : state->keys) {
      if (key.action == KoreanNativeKey::Action::kSetMode ||
          key.action == KoreanNativeKey::Action::kModeChanged) {
        open = key.open;
      } else if (key.action == KoreanNativeKey::Action::kKey &&
                 key.key.kind == KoreanSession::Key::Kind::kToggle &&
                 !key.key.repeat) {
        open = !key.open;
      }
    }
  }
  return open;
}

HRESULT TipEditSession::OnKoreanKey(TipTextService* service,
                                    ITfContext* context,
                                    const KoreanNativeKey& key, BOOL* eaten) {
  auto state = GetKoreanState(service, context);
  if (!state) {
    return S_OK;
  }
  DropReattachedHeldPreedit(service, context, *state);
  state->keys.push_back(key);
  BOOL applied = FALSE;
  const bool native = key.action == KoreanNativeKey::Action::kKey;
  *eaten = DeliverKoreanKey(
      [&]() -> std::optional<bool> {
        if (state->keys.size() != 1 || state->key_requested ||
            state->replay_pending || state->editing) {
          return std::nullopt;
        }
        auto edit =
            MakeComPtr<KoreanKeyEditSession>(service, context, state, false);
        if (!edit) {
          return std::nullopt;
        }
        state->key_requested = true;
        HRESULT edit_result = E_FAIL;
        context->RequestEditSession(service->GetClientID(), edit.get(),
                                    TF_ES_SYNC | TF_ES_READWRITE, &edit_result);
        applied = edit->eaten();
        if (edit->ran() && edit_result != E_PENDING) {
          // An IMM32 host reached through CUAS treats a key that the TIP
          // accepted in the test phase as processed, even if the key handler
          // then declines it. A commit-only store has already written its
          // held preedit, so give the key back through native replay instead
          // of relying on TSF to deliver it (Tab in a dialog).
          if (!applied && native && !key.consumed &&
              TipEditSessionImpl::UsesCommitOnlyKoreanInput(context) &&
              ReplayHostKey(service, context, state, key)) {
            return true;
          }
          return applied != FALSE;
        }
        state->key_requested = false;
        return std::nullopt;
      },
      [&] {
        // A claimed composition Enter needs no native replay, even when
        // another key already owns the async edit session.
        const bool can_defer =
            key.consumed || !native ||
            (key.keyboard_valid && service->CanDeferKoreanInput(key.window));
        if (can_defer && state->keys.size() > 1) {
          // The queued head owns its callback and retry budget.
          service->PostKoreanWork();
          return true;
        }
        if (can_defer && RequestKoreanKeyAsync(service, context, state)) {
          return true;
        }
        // Deliver untouched host keys if no callback can run. A key already
        // claimed for composition must still be eaten.
        state->keys.pop_back();
        // An open Hanja list owns Enter, Space, digits and the navigation
        // keys. If no edit can run, close the list and keep them from the
        // host; they must neither reach the document nor be replayed.
        const bool hanja_list_key =
            native && state->keys.empty() && state->session.HasHanja() &&
            (key.key.kind == KoreanSession::Key::Kind::kEnter ||
             key.key.kind == KoreanSession::Key::Kind::kSpace ||
             key.key.candidate_action !=
                 KoreanSession::Key::CandidateAction::kNone);
        if (state->keys.empty()) {
          state->AbandonEdit();
          if (!can_defer || key.consumed || hanja_list_key) {
            SubmitKorean(service, context, false);
          }
        }
        return applied != FALSE || key.consumed || hanja_list_key;
      });
  return S_OK;
}

bool TipEditSession::SetKoreanMode(TipTextService* service, bool open) {
  auto* manager = service->GetThreadManager();
  wil::com_ptr_nothrow<ITfDocumentMgr> document;
  wil::com_ptr_nothrow<ITfContext> context;
  if (manager && SUCCEEDED(manager->GetFocus(&document)) && document &&
      SUCCEEDED(document->GetTop(&context)) && context) {
    if (auto state = GetKoreanState(service, context.get())) {
      KoreanNativeKey key;
      key.action = KoreanNativeKey::Action::kSetMode;
      key.open = open;
      key.focus_revision = service->GetThreadContext()->GetFocusRevision();
      key.input_revision = state->input_revision;
      BOOL eaten = FALSE;
      OnKoreanKey(service, context.get(), key, &eaten);
      return eaten;
    }
  }
  return manager &&
         TipStatus::SetIMEOpen(manager, service->GetClientID(), open);
}

void TipEditSession::ContinueKoreanWork(TipTextService* service,
                                        ITfContext* context) {
  auto state = GetKoreanState(service, context);
  if (!state) {
    return;
  }
  if (state->pending_hanja_write_ready &&
      !state->pending_hanja_replacement.empty() && state->keys.empty() &&
      !state->edit && !state->editing && !state->close.pending) {
    if (!RequestPendingUnwrittenHanja(service, context, state)) {
      state->ClearPendingHanjaReplacement();
    }
    return;
  }
  const bool parent_work_idle =
      state->keys.empty() && !state->edit && !state->editing &&
      !state->close.pending && !state->key_requested;
  if (parent_work_idle && state->pending_parent_hanja_write) {
    if (!RequestParentHanja(service, context, state)) {
      state->ClearPendingParentHanja();
    }
    return;
  }
  if (parent_work_idle && state->parent_spacing_probe_pending) {
    if (!RequestParentSpacing(service, context, state, /*write=*/false)) {
      state->ClearPendingParentSpacing();
    }
    return;
  }
  if (parent_work_idle && state->pending_parent_spacing_write) {
    if (!RequestParentSpacing(service, context, state, /*write=*/true)) {
      state->ClearPendingParentSpacing();
    }
    return;
  }
  if (state->abandoned && !state->key_requested && !state->replay_pending &&
      !state->keys.empty() &&
      state->keys.front().action == KoreanNativeKey::Action::kKey) {
    // The host owns this range now. Drain native keys without asking the
    // refusing text store for another lock.
    FinishKoreanKey(service, context, state);
    return;
  }
  if (!RequestKoreanKeyAsync(service, context, state)) {
    FinishKoreanKey(service, context, state);
  }
  if (state->close.pending && state->keys.empty()) {
    SubmitKorean(service, context, false);
  }
}

bool TipEditSession::SubmitKorean(TipTextService* service, ITfContext* context,
                                  bool try_sync) {
  auto state = GetKoreanState(service, context);
  if (!state) {
    return true;
  }
  const bool had_suggestions = state->session.HasSuggestions();
  state->CancelSuggestions();
  if (had_suggestions) service->PostUIUpdateMessage();
  if (!state->keys.empty()) {
    if (state->keys.back().action != KoreanNativeKey::Action::kClose) {
      KoreanNativeKey boundary;
      boundary.action = KoreanNativeKey::Action::kClose;
      state->keys.push_back(boundary);
    }
    service->PostKoreanWork();
    return true;
  }
  if (!state->composition && !state->deferred_no_space && !state->edit &&
      !state->session.candidates() &&
      !(state->session.IsComposing() &&
        TipEditSessionImpl::UsesCommitOnlyKoreanInput(context))) {
    state->ClearRecentHangul();
    return true;
  }
  if (!state->close.pending) {
    state->close.pending = true;
    state->close.retried = false;
  }
  if (state->close.requested || state->editing || state->edit) {
    return true;
  }
  auto edit =
      MakeComPtr<EndKoreanCompositionEditSession>(service, context, state);
  if (!edit) {
    return false;
  }
  state->close.requested = true;
  HRESULT edit_result = E_FAIL;
  const HRESULT request = context->RequestEditSession(
      service->GetClientID(), edit.get(),
      (try_sync ? TF_ES_ASYNCDONTCARE : TF_ES_ASYNC) | TF_ES_READWRITE,
      &edit_result);
  if (request == TF_E_DISCONNECTED || edit_result == TF_E_DISCONNECTED) {
    ++state->revision;
    state->composition.reset();
    state->AbandonEdit();
    return true;
  }
  if (FAILED(request) || FAILED(edit_result)) {
    if (!(state->close.Retry() && service->PostKoreanWork())) {
      state->AbandonEdit();
    }
    return false;
  }
  return true;
}

bool TipEditSession::OnOutputReceivedSync(TipTextService* text_service,
                                          ITfContext* context,
                                          Output new_output) {
  return OnOutputReceivedImpl(text_service, context, std::move(new_output),
                              kSync);
}

bool TipEditSession::OnOutputReceivedAsync(TipTextService* text_service,
                                           ITfContext* context,
                                           Output new_output) {
  return OnOutputReceivedImpl(text_service, context, std::move(new_output),
                              kAsync);
}

bool TipEditSession::OnLayoutChangedAsync(TipTextService* text_service,
                                          ITfContext* context) {
  if (auto state = context ? GetKoreanState(text_service, context) : nullptr) {
    DropReattachedHeldPreedit(text_service, context, *state);
  }
  return OnLayoutChangedAsyncImpl(text_service, context);
}

bool TipEditSession::OnSetFocusAsync(TipTextService* text_service,
                                     ITfDocumentMgr* document_manager) {
  if (document_manager == nullptr) {
    TipUiHandler::OnFocusChange(text_service, nullptr);
    return true;
  }

  wil::com_ptr_nothrow<ITfContext> context;
  if (FAILED(document_manager->GetTop(&context))) {
    return false;
  }

  // When RequestEditSession fails, it does not maintain the reference count.
  // So we need to ensure that AddRef/Release should be called at least once
  // per object.
  auto edit_session =
      MakeComPtr<AsyncSetFocusEditSessionImpl>(text_service, context);

  HRESULT edit_session_result = S_OK;
  const HRESULT hr = context->RequestEditSession(
      text_service->GetClientID(), edit_session.get(),
      TF_ES_ASYNCDONTCARE | TF_ES_READ, &edit_session_result);
  return SUCCEEDED(hr) && SUCCEEDED(edit_session_result);
}

bool TipEditSession::OnModeChangedAsync(TipTextService* text_service) {
  ITfThreadMgr* thread_mgr = text_service->GetThreadManager();
  if (thread_mgr == nullptr) {
    return false;
  }

  wil::com_ptr_nothrow<ITfDocumentMgr> document_manager;
  if (FAILED(thread_mgr->GetFocus(&document_manager))) {
    return false;
  }
  if (document_manager == nullptr) {
    // This is an unmanaged context. It's OK. Nothing to do.
    return true;
  }

  wil::com_ptr_nothrow<ITfContext> context;
  if (FAILED(document_manager->GetBase(&context))) {
    return false;
  }
  DWORD native_mode = false;
  if (!TipStatus::GetInputModeConversion(text_service->GetThreadManager(),
                                         text_service->GetClientID(),
                                         &native_mode)) {
    return false;
  }
  const auto action = text_service->GetThreadContext()
                          ->GetInputModeManager()
                          ->OnChangeConversionMode(native_mode);
  if (action == TipInputModeManager::kUpdateUI) {
    return OnLayoutChangedAsyncImpl(text_service, context.get());
  }
  return true;
}

bool TipEditSession::OnOpenCloseChangedAsync(TipTextService* text_service) {
  wil::com_ptr_nothrow<ITfDocumentMgr> document_manager;
  if (FAILED(text_service->GetThreadManager()->GetFocus(&document_manager))) {
    return false;
  }
  if (document_manager == nullptr) {
    // This is an unmanaged context. It's OK. Nothing to do.
    return true;
  }

  wil::com_ptr_nothrow<ITfContext> context;
  if (FAILED(document_manager->GetTop(&context))) {
    return false;
  }
  const bool open = TipStatus::IsOpen(text_service->GetThreadManager());
#ifndef GOOGLE_JAPANESE_INPUT_BUILD
  if (auto state = GetKoreanState(text_service, context.get());
      state && !open) {
    const bool had_suggestions = state->session.HasSuggestions();
    state->CancelSuggestions();
    if (had_suggestions) text_service->PostUIUpdateMessage();
  }
  if (auto state = GetKoreanState(text_service, context.get());
      state && !state->changing_mode &&
      (!state->keys.empty() || (!open && state->composition))) {
    KoreanNativeKey key;
    key.action = KoreanNativeKey::Action::kModeChanged;
    key.open = open;
    key.focus_revision = text_service->GetThreadContext()->GetFocusRevision();
    key.input_revision = state->input_revision;
    BOOL queued = FALSE;
    OnKoreanKey(text_service, context.get(), key, &queued);
    return queued;
  }
#endif
  return OnUpdateOnOffModeAsync(text_service, context.get(), open);
}

bool TipEditSession::OnRendererCallbackAsync(TipTextService* text_service,
                                             ITfContext* context, WPARAM wparam,
                                             LPARAM lparam) {
  const CommandType type = static_cast<CommandType>(wparam);
  switch (type) {
    case SessionCommand::HIGHLIGHT_CANDIDATE:
    case SessionCommand::SELECT_CANDIDATE: {
      const int32_t candidate_id = static_cast<int32_t>(lparam);
      TipPrivateContext* private_context =
          text_service->GetPrivateContext(context);
      if (private_context == nullptr) {
        return false;
      }
#ifndef GOOGLE_JAPANESE_INPUT_BUILD
      // The Korean session is local to the TIP. The renderer sends the global
      // row index as the candidate id; convert it to the page-relative number
      // used by KoreanSession.
      if (type == SessionCommand::HIGHLIGHT_CANDIDATE) {
        return true;
      }
      auto state = private_context->korean_state();
      const auto* rows = state ? state->session.candidates() : nullptr;
      if (!rows || candidate_id < 0 ||
          static_cast<size_t>(candidate_id) >= rows->size()) {
        return false;
      }
      const size_t index = static_cast<size_t>(candidate_id);
      const size_t page = state->session.candidate_index() /
                          KoreanSession::kHanjaPageSize *
                          KoreanSession::kHanjaPageSize;
      if (index < page || index >= page + KoreanSession::kHanjaPageSize) {
        return false;
      }
      KoreanNativeKey key;
      key.key.kind = KoreanSession::Key::Kind::kPhysical;
      key.key.candidate_action =
          KoreanSession::Key::CandidateAction::kSelectNumber;
      key.key.candidate_number = static_cast<uint8_t>(
          state->session.HasHanja() ? index - page : index);
      key.window = ::GetFocus();
      key.open = TipStatus::IsOpen(text_service->GetThreadManager());
      key.focus_revision =
          text_service->GetThreadContext()->GetFocusRevision();
      key.input_revision = state->input_revision;
      key.suggestion_generation = state->suggestion_generation;
      key.visible_suggestion_token = state->hanja_visibility_token;
      key.consumed = true;
      BOOL eaten = FALSE;
      return SUCCEEDED(OnKoreanKey(text_service, context, key, &eaten)) &&
             eaten != FALSE;
#else
      if ((type == SessionCommand::HIGHLIGHT_CANDIDATE) &&
          IsCandidateFocused(private_context->last_output(), candidate_id)) {
        // Already focused. Nothing to do.
        return true;
      }

      SessionCommand command;
      command.set_type(type);
      command.set_id(candidate_id);
      return OnSessionCommandAsync(text_service, context, command);
#endif
    }
    default:
      return false;
  }
}

bool TipEditSession::SubmitAsync(TipTextService* text_service,
                                 ITfContext* context) {
  TipPrivateContext* private_context = text_service->GetPrivateContext(context);
  if (!private_context) {
    // This is an unmanaged context.
    return false;
  }

#ifndef GOOGLE_JAPANESE_INPUT_BUILD
  return SubmitKorean(text_service, context, false);
#else
  SessionCommand session_command;
  session_command.set_type(SessionCommand::SUBMIT);
  return OnSessionCommandAsync(text_service, context, session_command);
#endif
}

bool TipEditSession::CancelCompositionAsync(TipTextService* text_service,
                                            ITfContext* context) {
  SessionCommand command;
  command.set_type(SessionCommand::REVERT);
  return OnSessionCommandAsync(text_service, context, command);
}

bool TipEditSession::HilightCandidateAsync(TipTextService* text_service,
                                           ITfContext* context,
                                           int candidate_id) {
  TipPrivateContext* private_context = text_service->GetPrivateContext(context);
  if (!private_context) {
    // This is an unmanaged context.
    return false;
  }

  SessionCommand session_command;
  session_command.set_type(SessionCommand::HIGHLIGHT_CANDIDATE);
  session_command.set_id(candidate_id);
  return OnSessionCommandAsync(text_service, context, session_command);
}

bool TipEditSession::SelectCandidateAsync(TipTextService* text_service,
                                          ITfContext* context,
                                          int candidate_id) {
  TipPrivateContext* private_context = text_service->GetPrivateContext(context);
  if (!private_context) {
    // This is an unmanaged context.
    return false;
  }

  SessionCommand session_command;
  session_command.set_type(SessionCommand::SELECT_CANDIDATE);
  session_command.set_id(candidate_id);
  return OnSessionCommandAsync(text_service, context, session_command);
}

bool TipEditSession::ReconvertFromApplicationSync(TipTextService* text_service,
                                                  ITfRange* range) {
  if (range == nullptr) {
    return false;
  }
  wil::com_ptr_nothrow<ITfContext> context;
  if (FAILED(range->GetContext(&context))) {
    return false;
  }
  TipPrivateContext* private_context =
      text_service->GetPrivateContext(context.get());
  if (!private_context) {
    // This is an unmanaged context.
    return false;
  }

  std::wstring selected_text;
  bool is_composing = false;
  if (!GetTextSync(text_service, range, &selected_text, &is_composing)) {
    return false;
  }

  if (selected_text.empty()) {
    // Selected text is empty. Nothing to do.
    return false;
  }

  if (is_composing) {
    // on-going composition is found.
    return false;
  }

  // Stop reconversion when any embedded object is found because we cannot
  // easily restore it. See b/3406434
  if (selected_text.find(static_cast<wchar_t>(TS_CHAR_EMBEDDED)) !=
      std::wstring::npos) {
    // embedded object is found.
    return false;
  }

  SessionCommand command;
  command.set_type(SessionCommand::CONVERT_REVERSE);
  command.set_text(WideToUtf8(selected_text));
  Output output;
  if (!private_context->GetClient()->SendCommand(command, &output)) {
    return false;
  }
  return OnOutputReceivedSync(text_service, context.get(), std::move(output));
}

bool TipEditSession::SwitchInputModeAsync(TipTextService* text_service,
                                          uint32_t mozc_mode) {
  commands::CompositionMode mode =
      static_cast<commands::CompositionMode>(mozc_mode);

  if (text_service == nullptr) {
    return false;
  }
  ITfThreadMgr* thread_mgr = text_service->GetThreadManager();
  if (thread_mgr == nullptr) {
    return false;
  }

#ifndef GOOGLE_JAPANESE_INPUT_BUILD
  return SetKoreanMode(text_service, mode != commands::DIRECT);
#endif

  wil::com_ptr_nothrow<ITfDocumentMgr> document;
  if (FAILED(thread_mgr->GetFocus(&document))) {
    return false;
  }
  if (document == nullptr) {
    // This is an unmanaged context. It's OK. Nothing to do.
    return true;
  }

  wil::com_ptr_nothrow<ITfContext> context;
  if (FAILED(document->GetBase(&context))) {
    return false;
  }

  Output output;
  if (mode == commands::DIRECT) {
    DWORD native_mode = 0;
    if (!TipStatus::GetInputModeConversion(text_service->GetThreadManager(),
                                           text_service->GetClientID(),
                                           &native_mode)) {
      return false;
    }
    return OnSwitchInputModeAsync(text_service, context.get(), false,
                                  native_mode);
  }
  TipPrivateContext* private_context =
      text_service->GetPrivateContext(context.get());
  if (!private_context) {
    // This is an unmanaged context.
    return false;
  }

  uint32_t native_mode = 0;
  if (!ConversionModeUtil::ToNativeMode(
          mode, private_context->input_behavior().prefer_kana_input,
          &native_mode)) {
    return false;
  }

  return OnSwitchInputModeAsync(text_service, context.get(), true, native_mode);
}

bool TipEditSession::GetTextSync(TipTextService* text_service, ITfRange* range,
                                 std::wstring* text, bool* is_composing) {
  wil::com_ptr_nothrow<ITfContext> context;
  if (FAILED(range->GetContext(&context))) {
    return false;
  }
  const bool check_composition = (is_composing != nullptr);
  auto get_text = MakeComPtr<SyncGetTextEditSessionImpl>(text_service, range,
                                                         check_composition);

  HRESULT hr = S_OK;
  HRESULT hr_session = S_OK;
  hr = context->RequestEditSession(text_service->GetClientID(), get_text.get(),
                                   TF_ES_SYNC | TF_ES_READ, &hr_session);
  if (FAILED(hr)) {
    return false;
  }
  *text = get_text->text();
  if (check_composition) {
    *is_composing = get_text->is_composing();
  }
  return true;
}

// static
bool TipEditSession::SetTextAsync(TipTextService* text_service,
                                  const std::wstring_view text,
                                  ITfRange* range) {
  wil::com_ptr_nothrow<ITfContext> context;
  if (FAILED(range->GetContext(&context))) {
    return false;
  }
  auto set_text =
      MakeComPtr<AsyncSetTextEditSessionImpl>(text_service, text, range);

  HRESULT hr = S_OK;
  HRESULT hr_session = S_OK;
  hr = context->RequestEditSession(text_service->GetClientID(), set_text.get(),
                                   TF_ES_ASYNCDONTCARE | TF_ES_READWRITE,
                                   &hr_session);
  return SUCCEEDED(hr);
}

}  // namespace tsf
}  // namespace win32
}  // namespace mozc
