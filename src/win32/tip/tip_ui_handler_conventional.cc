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

#include "win32/tip/tip_ui_handler_conventional.h"

#include "config/config_handler.h"
#include "config/korean_config.h"

#include <msctf.h>
#include <wil/com.h>
#include <windows.h>

#include <algorithm>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <string>
#include <utility>
#include <vector>

#include "absl/log/check.h"
#include "base/const.h"
#include "base/win32/com.h"
#include "base/win32/wide_char.h"
#include "base/win32/win_util.h"
#include "protocol/candidate_window.pb.h"
#include "protocol/commands.pb.h"
#include "protocol/renderer_command.pb.h"
#include "renderer/win32/win32_renderer_client.h"
#include "win32/base/input_state.h"
#include "win32/tip/tip_composition_util.h"
#include "win32/tip/tip_dll_module.h"
#include "win32/tip/tip_input_mode_manager.h"
#include "win32/tip/tip_private_context.h"
#include "win32/tip/tip_range_util.h"
#include "win32/tip/tip_text_service.h"
#include "win32/tip/tip_thread_context.h"
#include "win32/tip/tip_ui_element_manager.h"

namespace mozc {
namespace win32 {
namespace tsf {
namespace {

using ::mozc::commands::Preedit;
using ::mozc::renderer::win32::Win32RendererClient;
using Segment = ::mozc::commands::Preedit_Segment;
using Annotation = ::mozc::commands::Preedit_Segment::Annotation;
using IndicatorInfo = ::mozc::commands::RendererCommand_IndicatorInfo;
using RendererCommand = ::mozc::commands::RendererCommand;
using ApplicationInfo = ::mozc::commands::RendererCommand::ApplicationInfo;

size_t GetTargetPos(const commands::Output& output) {
  if (!output.has_candidate_window() ||
      !output.candidate_window().has_category()) {
    return 0;
  }
  switch (output.candidate_window().category()) {
    case commands::PREDICTION:
    case commands::SUGGESTION:
      return 0;
    case commands::CONVERSION: {
      const Preedit& preedit = output.preedit();
      size_t offset = 0;
      for (int i = 0; i < preedit.segment_size(); ++i) {
        const Segment& segment = preedit.segment(i);
        const Annotation& annotation = segment.annotation();
        if (annotation == Segment::HIGHLIGHT) {
          return offset;
        }
        offset += WideCharsLen(segment.value());
      }
      return offset;
    }
    default:
      return 0;
  }
}

bool FillVisibility(ITfUIElementMgr* ui_element_manager,
                    TipPrivateContext* private_context,
                    RendererCommand* command) {
  command->set_visible(false);

  if (private_context == nullptr) {
    return false;
  }

  const bool show_suggest_window =
      private_context->GetUiElementManager()->IsVisible(
          ui_element_manager, TipUiElementManager::kSuggestWindow);
  const bool show_candidate_window =
      private_context->GetUiElementManager()->IsVisible(
          ui_element_manager, TipUiElementManager::kCandidateWindow);

  const commands::Output& output = private_context->last_output();

  bool suggest_window_visible = false;
  bool candidate_window_visible = false;

  // Check if suggest window and candidate window are actually visible.
  if (output.has_candidate_window() &&
      output.candidate_window().has_category()) {
    switch (output.candidate_window().category()) {
      case commands::SUGGESTION:
        suggest_window_visible = show_suggest_window;
        break;
      case commands::CONVERSION:
      case commands::PREDICTION:
        candidate_window_visible = show_candidate_window;
        break;
      default:
        // do nothing.
        break;
    }
  }

  if (candidate_window_visible || suggest_window_visible) {
    command->set_visible(true);
  }

  ApplicationInfo* app_info = command->mutable_application_info();

  int visibility = ApplicationInfo::ShowUIDefault;
  if (show_candidate_window) {
    // Note that |ApplicationInfo::ShowCandidateWindow| represents that the
    // application does not mind the IME showing its own candidate window.
    // This bit does not mean that |command| requires the suggest window.
    visibility |= ApplicationInfo::ShowCandidateWindow;
  }
  if (show_suggest_window) {
    // Note that |ApplicationInfo::ShowCandidateWindow| represents that the
    // application does not mind the IME showing its own candidate window.
    // This bit does not mean that |command| requires the suggest window.
    visibility |= ApplicationInfo::ShowSuggestWindow;
  }
  app_info->set_ui_visibilities(visibility);

  return true;
}

bool FillWindowHandle(ITfContext* context, ApplicationInfo* app_info) {
  HWND window_handle = nullptr;
  wil::com_ptr_nothrow<ITfContextView> context_view;
  if (SUCCEEDED(context->GetActiveView(&context_view)) && context_view) {
    context_view->GetWnd(&window_handle);
  }
  if (!window_handle) {
    // CUAS hosts and console-style stores can expose a view without a window.
    // The keyboard focus window is still the best coordinate conversion root.
    window_handle = ::GetFocus();
  }
  if (!window_handle) {
    return false;
  }
  app_info->set_target_window_handle(
      WinUtil::EncodeWindowHandle(window_handle));
  return true;
}

wil::com_ptr_nothrow<ITfRange> GetCompositionRange(ITfContext* context,
                                                   TfEditCookie read_cookie) {
  wil::com_ptr_nothrow<ITfCompositionView> composition_view =
      TipCompositionUtil::GetCompositionView(context, read_cookie);
  if (!composition_view) {
    return nullptr;
  }

  wil::com_ptr_nothrow<ITfRange> composition_range;
  if (FAILED(composition_view->GetRange(&composition_range))) {
    return nullptr;
  }
  return composition_range;
}

wil::com_ptr_nothrow<ITfRange> GetSelectionRange(ITfContext* context,
                                                 TfEditCookie read_cookie) {
  wil::com_ptr_nothrow<ITfRange> selection_range;
  TfActiveSelEnd sel_end = TF_AE_NONE;
  if (FAILED(TipRangeUtil::GetDefaultSelection(context, read_cookie,
                                               &selection_range, &sel_end))) {
    return nullptr;
  }
  return selection_range;
}

bool HasArea(const RECT& rect) {
  return rect.right > rect.left && rect.bottom > rect.top;
}

RECT MakeFallbackAnchor(const RECT& area) {
  constexpr LONG kFallbackLineHeight = 16;
  const LONG height =
      std::min<LONG>(kFallbackLineHeight, area.bottom - area.top);
  return {area.left, area.top, area.left + 1,
          area.top + std::max<LONG>(1, height)};
}

void ClampAnchorToWorkArea(RECT* rect) {
  POINT point{rect->left, rect->top};
  const HMONITOR monitor = ::MonitorFromPoint(point, MONITOR_DEFAULTTONEAREST);
  MONITORINFO info{sizeof(info)};
  if (!monitor || !::GetMonitorInfoW(monitor, &info)) {
    return;
  }
  const LONG width = std::max<LONG>(1, rect->right - rect->left);
  const LONG height = std::max<LONG>(1, rect->bottom - rect->top);
  const RECT& work = info.rcWork;
  const LONG max_x = std::max(work.left, work.right - width);
  const LONG max_y = std::max(work.top, work.bottom - height);
  rect->left = std::clamp(rect->left, work.left, max_x);
  rect->top = std::clamp(rect->top, work.top, max_y);
  rect->right = rect->left + width;
  rect->bottom = rect->top + height;
}

// This function updates RendererCommand::CharacterPosition to emulate
// IMM32-based client. Ideally we'd better to define new field for TSF Mozc
// into which the result of ITfContextView::GetTextExt is stored.
// TODO(yukawa): Replace FillCharPosition with new one designed for TSF.
bool FillCharPosition(TipPrivateContext* private_context, ITfContext* context,
                      TfEditCookie read_cookie, bool has_composition,
                      ApplicationInfo* app_info, bool* no_layout) {
  if (private_context == nullptr) {
    return false;
  }
  bool dummy_no_layout = false;
  if (no_layout == nullptr) {
    no_layout = &dummy_no_layout;
  }
  *no_layout = false;

  if (!app_info->has_target_window_handle()) {
    return false;
  }

  (void)WinUtil::DecodeWindowHandle(app_info->target_window_handle());

#ifndef GOOGLE_JAPANESE_INPUT_BUILD
  const auto korean = private_context->korean_state();
  // The replacement range can start in committed text. Hosts such as Chrome
  // only expose geometry at the caret or inside the active composition.
  auto range = korean->session.HasHanja() ? korean->hanja_range
                                          : korean->suggestion_caret;
  if (!range && korean->session.HeldWordMode() &&
      korean->session.IsComposing()) {
    range = GetSelectionRange(context, read_cookie);
  }
  const bool indirect_hanja =
      korean->session.HasHanja() &&
      (korean->hanja_from_unwritten_preedit ||
       korean->hanja_spacing_from_parent);
  if ((!range || korean->hanja_spacing_from_parent) && indirect_hanja) {
    range = GetSelectionRange(context, read_cookie);
  }
#else
  wil::com_ptr_nothrow<ITfRange> range =
      has_composition ? GetCompositionRange(context, read_cookie)
                      : GetSelectionRange(context, read_cookie);
#endif
  if (!range) {
    return false;
  }
  wil::com_ptr_nothrow<ITfRange> target_range;
  if (FAILED(range->Clone(&target_range))) {
    return false;
  }
  if (!target_range) {
    return false;
  }

  const commands::Output& output = private_context->last_output();
  LONG shifted = 0;
  if (FAILED(target_range->Collapse(read_cookie, TF_ANCHOR_START))) {
    return false;
  }
#ifndef GOOGLE_JAPANESE_INPUT_BUILD
  const size_t target_pos = 0;
#else
  const size_t target_pos = GetTargetPos(output);
#endif
  if (FAILED(target_range->ShiftStart(read_cookie, target_pos, &shifted,
                                      nullptr))) {
    return false;
  }
  if (
#ifndef GOOGLE_JAPANESE_INPUT_BUILD
      korean->session.HasHanja() && !indirect_hanja &&
#endif
      FAILED(target_range->ShiftEnd(read_cookie, target_pos + 1, &shifted,
                                    nullptr))) {
    return false;
  }

  wil::com_ptr_nothrow<ITfContextView> context_view;
  const bool have_view = SUCCEEDED(context->GetActiveView(&context_view)) &&
                         context_view;

  RECT document_rect = {};
  bool have_document_area = false;
  if (have_view && SUCCEEDED(context_view->GetScreenExt(&document_rect)) &&
      HasArea(document_rect)) {
    have_document_area = true;
  }

  RECT text_rect = {};
  bool clipped = false;
  HRESULT hr = E_FAIL;
  if (have_view) {
    hr = TipRangeUtil::GetTextExt(context_view.get(), read_cookie,
                                  target_range.get(), &text_rect, &clipped);
  }
  bool use_fallback_anchor = false;
  const auto usable_text_rect = [](const RECT& rect) {
    // A caret can legitimately have zero width, but it must have a line height.
    return rect.right >= rect.left && rect.bottom > rect.top;
  };
  if (have_view && (FAILED(hr) || !usable_text_rect(text_rect))) {
    // Geometry for a replacement range can be unavailable even when the caret
    // itself is laid out. Caret geometry is always preferable to a view-level
    // approximation.
    auto caret = GetSelectionRange(context, read_cookie);
    if (caret && SUCCEEDED(caret->Collapse(read_cookie, TF_ANCHOR_END))) {
      hr = TipRangeUtil::GetTextExt(context_view.get(), read_cookie,
                                    caret.get(), &text_rect, &clipped);
    }
  }

  if (!SUCCEEDED(hr) || !usable_text_rect(text_rect)) {
    RECT focus_rect = {};
    const HWND focus = ::GetFocus();
    const bool have_focus_area =
        focus && ::GetWindowRect(focus, &focus_rect) && HasArea(focus_rect);
    if (have_document_area) {
      text_rect = MakeFallbackAnchor(document_rect);
      use_fallback_anchor = true;
    } else if (have_focus_area) {
      document_rect = focus_rect;
      have_document_area = true;
      text_rect = MakeFallbackAnchor(focus_rect);
      use_fallback_anchor = true;
    } else if (hr == TF_E_NOLAYOUT) {
      // This is not a critical error but the layout information is not
      // available.
      *no_layout = true;
      return true;
    } else {
      return false;
    }
  }
  ClampAnchorToWorkArea(&text_rect);

  RendererCommand::CharacterPosition* composition_target =
      app_info->mutable_composition_target();
  composition_target->set_position(0);

  bool vertical_writing = false;
  if (!use_fallback_anchor &&
      SUCCEEDED(TipRangeUtil::IsVerticalWriting(target_range.get(), read_cookie,
                                                &vertical_writing))) {
    composition_target->set_vertical_writing(vertical_writing);
  }

  RendererCommand::Point* point = composition_target->mutable_top_left();
  if (vertical_writing) {
    // [Vertical Writing]
    //    |
    //    +-----< (pt)
    //    |     |
    //    |-----+
    //    | (cLineHeight)
    //    |
    //    |
    //    v
    //   (Base Line)
    point->set_x(text_rect.right);
    point->set_y(text_rect.top);
    composition_target->set_line_height(text_rect.right - text_rect.left);
  } else {
    // [Horizontal Writing]
    //    (pt)
    //     v_____
    //     |     |
    //     |     | (cLineHeight)
    //     |     |
    //   --+-----+---------->  (Base Line)
    point->set_x(text_rect.left);
    point->set_y(text_rect.top);
    composition_target->set_line_height(text_rect.bottom - text_rect.top);
  }

  RendererCommand::Rectangle* area =
      composition_target->mutable_document_area();
  area->set_left(document_rect.left);
  area->set_top(document_rect.top);
  area->set_right(document_rect.right);
  area->set_bottom(document_rect.bottom);

  return true;
}

void UpdateCommand(TipTextService* text_service, ITfContext* context,
                   TfEditCookie read_cookie, RendererCommand* command,
                   bool* no_layout) {
  command->Clear();
  command->set_type(RendererCommand::UPDATE);

  TipPrivateContext* private_context = text_service->GetPrivateContext(context);
#ifndef GOOGLE_JAPANESE_INPUT_BUILD
  if (!private_context) {
    return;
  }
  const auto korean = private_context->korean_state();
  const auto invalidate_hanja = [&] {
    return korean->InvalidateHanjaHistory(
        text_service->KoreanSuggestionPolicyCurrent() &&
            config::KoreanHanjaHistoryLevel(
                *config::ConfigHandler::GetSharedConfig()) !=
                config::Config::NO_HISTORY,
        text_service->GetKoreanHanjaHistory().get());
  };
  if (invalidate_hanja()) {
    return;
  }
  korean->hanja_visibility_token = 0;
  korean->session.RevokeSuggestionPresentation();
  korean->suggestion_window = nullptr;
  if (korean->session.HasSuggestions() &&
      !text_service->CanShowKoreanSuggestion(context, read_cookie)) {
    korean->CancelSuggestions();
    return;
  }
  wil::com_ptr_nothrow<ITfRange> selection;
  std::vector<InputScope> scopes;
  if (SUCCEEDED(TipRangeUtil::GetDefaultSelection(context, read_cookie,
                                                  &selection, nullptr)) &&
      selection &&
      SUCCEEDED(TipRangeUtil::GetInputScopes(selection.get(), read_cookie,
                                             &scopes)) &&
      !scopes.empty() &&
      (!TipInputModeManager::AllowsKoreanInput(scopes) ||
       std::ranges::find(scopes, IS_PRIVATE) != scopes.end())) {
    return;
  }
  const auto* rows = korean->session.candidates();
  const std::string held_preedit =
      korean->session.HeldWordMode() && korean->session.IsComposing()
          ? korean->session.Preedit()
          : std::string();
  const bool show_held_preedit = !rows && !held_preedit.empty();
  if ((!rows && !show_held_preedit) || korean->retired ||
      korean->close.pending) {
    return;
  }
  wil::com_ptr_nothrow<ITfDocumentMgr> manager;
  wil::com_ptr_nothrow<ITfContext> top;
  if (FAILED(text_service->GetThreadManager()->GetFocus(&manager)) ||
      !manager || FAILED(manager->GetTop(&top)) || top.get() != context ||
      text_service->GetPrivateContext(context) != private_context ||
      korean->session.candidates() != rows) {
    return;
  }

  auto* window = command->mutable_output()->mutable_candidate_window();
  const bool suggestion = korean->session.HasSuggestions();
  const bool armed = korean->session.SuggestionArmed();
  window->set_category(!suggestion ? commands::CONVERSION
                       : armed     ? commands::PREDICTION
                                   : commands::SUGGESTION);
  if (show_held_preedit) {
    window->set_size(1);
    window->set_position(0);
    window->set_page_size(1);
    auto* footer = window->mutable_footer();
    footer->set_index_visible(false);
    footer->set_label(held_preedit);
    auto* candidate = window->add_candidate();
    candidate->set_index(0);
    candidate->set_id(0);
    candidate->set_value(held_preedit);
  } else {
    window->set_size(rows->size());
    window->set_position(0);
    window->set_page_size(KoreanSession::kHanjaPageSize);
    const size_t focus = korean->session.candidate_index();
    if (!suggestion || armed) {
      window->set_focused_index(focus);
    }
    auto* footer = window->mutable_footer();
    footer->set_index_visible(!suggestion || armed);
    footer->set_label(std::string(korean->session.candidate_reading()));
    const size_t start =
        focus / KoreanSession::kHanjaPageSize * KoreanSession::kHanjaPageSize;
    const size_t end =
        std::min(rows->size(), start + KoreanSession::kHanjaPageSize);
    for (size_t i = start; i < end; ++i) {
      auto* candidate = window->add_candidate();
      candidate->set_index(i);
      candidate->set_id(i);
      candidate->set_value((*rows)[i].text);
      auto* annotation = candidate->mutable_annotation();
      if (!suggestion || armed) {
        annotation->set_shortcut(std::to_string(i - start + 1));
      }
      annotation->set_description((*rows)[i].annotation);
    }
  }
  command->set_visible(true);
#else
  if (private_context != nullptr) {
    *command->mutable_output() = private_context->last_output();
    private_context->GetUiElementManager()->OnUpdate(text_service, context);
  }

#endif

  ApplicationInfo* app_info = command->mutable_application_info();
  app_info->set_input_framework(ApplicationInfo::TSF);
  app_info->set_process_id(::GetCurrentProcessId());
  app_info->set_thread_id(::GetCurrentThreadId());
#ifndef GOOGLE_JAPANESE_INPUT_BUILD
  app_info->set_ui_visibilities(ApplicationInfo::ShowCandidateWindow |
                                ApplicationInfo::ShowSuggestWindow);
  const HWND receiver = text_service->renderer_callback_window_handle();
  if (!receiver || !FillWindowHandle(context, app_info) ||
      text_service->GetPrivateContext(context) != private_context ||
      !FillCharPosition(private_context, context, read_cookie, false, app_info,
                        no_layout)) {
    command->set_visible(false);
  }
  if (*no_layout) {
    command->set_visible(false);
  }
  if (invalidate_hanja()) {
    command->set_visible(false);
  }
  if (command->visible()) {
    static std::atomic<uint32_t> sequence = 0;
    uint32_t token = ++sequence;
    if (token == 0) {
      token = ++sequence;
    }
    korean->hanja_visibility_token = token;
    app_info->set_candidate_visibility_token(token);
    app_info->set_receiver_handle(WinUtil::EncodeWindowHandle(receiver));
  }
#else
  app_info->set_receiver_handle(WinUtil::EncodeWindowHandle(
      text_service->renderer_callback_window_handle()));

  auto ui_element_manager =
      ComQuery<ITfUIElementMgr>(text_service->GetThreadManager());
  DCHECK(ui_element_manager);
  FillVisibility(ui_element_manager.get(), private_context, command);
  FillWindowHandle(context, app_info);
  FillCharPosition(private_context, context, read_cookie,
                   command->output().has_preedit(), app_info, no_layout);

  if (private_context != nullptr) {
    const TipInputModeManager* input_mode_manager =
        text_service->GetThreadContext()->GetInputModeManager();
    if (private_context->input_behavior().use_mode_indicator &&
        input_mode_manager->IsIndicatorVisible()) {
      command->set_visible(true);
      IndicatorInfo* info = app_info->mutable_indicator_info();
      info->mutable_status()->set_activated(
          input_mode_manager->GetEffectiveOpenClose());
      info->mutable_status()->set_mode(
          input_mode_manager->GetEffectiveConversionMode());
    }
  }

#endif

  // Regardless of the value of |command->visible()| here, we should hide
  // all the UI elements whenever the current threads is not focused.
  BOOL thread_focus = FALSE;
  const HRESULT hr =
      text_service->GetThreadManager()->IsThreadFocus(&thread_focus);
  if (SUCCEEDED(hr) && (thread_focus == FALSE)) {
    command->set_visible(false);
  }
}

// This class is an implementation class for the ITfEditSession classes, which
// is an observer for exclusively read the date from the text store.
class UpdateUiEditSessionImpl final : public TipComImplements<ITfEditSession> {
 public:
  // The ITfEditSession interface method.
  // This function is called back by the TSF thread manager when an edit
  // request is granted.
  STDMETHODIMP DoEditSession(TfEditCookie edit_cookie) override {
    RendererCommand command;
    bool no_layout = false;
    UpdateCommand(text_service_.get(), context_.get(), edit_cookie, &command,
                  &no_layout);
    if ((!no_layout || !command.visible()) &&
        !text_service_->DispatchRendererCommand(command)) {
      Win32RendererClient::OnUpdated(command);
    }
    return S_OK;
  }

  static bool BeginRequest(TipTextService* text_service, ITfContext* context) {
    // When RequestEditSession fails, it does not maintain the reference count.
    // So we need to ensure that AddRef/Release should be called at least once
    // per object.
    wil::com_ptr_nothrow<ITfEditSession> edit_session(
        new UpdateUiEditSessionImpl(text_service, context));

    HRESULT edit_session_result = S_OK;
    const HRESULT result = context->RequestEditSession(
        text_service->GetClientID(), edit_session.get(),
        TF_ES_ASYNCDONTCARE | TF_ES_READ, &edit_session_result);
    return SUCCEEDED(result);
  }

 private:
  UpdateUiEditSessionImpl(wil::com_ptr_nothrow<TipTextService> text_service,
                          wil::com_ptr_nothrow<ITfContext> context)
      : text_service_(std::move(text_service)), context_(std::move(context)) {}

  wil::com_ptr_nothrow<TipTextService> text_service_;
  wil::com_ptr_nothrow<ITfContext> context_;
};

}  // namespace

void TipUiHandlerConventional::OnActivate(TipTextService* text_service) {
  ITfThreadMgr* thread_mgr = text_service->GetThreadManager();
  wil::com_ptr_nothrow<ITfDocumentMgr> document;
  if (FAILED(thread_mgr->GetFocus(&document))) {
    return;
  }
  OnFocusChange(text_service, document.get());
}

void TipUiHandlerConventional::OnDeactivate() {
  Win32RendererClient::OnUIThreadUninitialized();
}

void TipUiHandlerConventional::OnFocusChange(
    TipTextService* text_service, ITfDocumentMgr* focused_document_manager) {
  if (!focused_document_manager) {
    // Empty document. Hide the renderer.
    RendererCommand command;
    command.set_type(RendererCommand::UPDATE);
    command.set_visible(false);
    Win32RendererClient::OnUpdated(command);
    return;
  }

  wil::com_ptr_nothrow<ITfContext> context;
#ifndef GOOGLE_JAPANESE_INPUT_BUILD
  if (FAILED(focused_document_manager->GetTop(&context))) {
#else
  if (FAILED(focused_document_manager->GetBase(&context))) {
#endif
    return;
  }
  if (!context) {
    return;
  }
  UpdateUiEditSessionImpl::BeginRequest(text_service, context.get());
}

bool TipUiHandlerConventional::Update(TipTextService* text_service,
                                      ITfContext* context,
                                      TfEditCookie read_cookie) {
  RendererCommand command;
  bool no_layout = false;
  UpdateCommand(text_service, context, read_cookie, &command, &no_layout);
  if ((!no_layout || !command.visible()) &&
      !text_service->DispatchRendererCommand(command)) {
    Win32RendererClient::OnUpdated(command);
  }
  return true;
}

bool TipUiHandlerConventional::OnDllProcessAttach(HINSTANCE module_handle,
                                                  bool static_loading) {
  Win32RendererClient::OnModuleLoaded(module_handle);
  return true;
}

void TipUiHandlerConventional::OnDllProcessDetach(HINSTANCE module_handle,
                                                  bool process_shutdown) {
  Win32RendererClient::OnModuleUnloaded();
}

}  // namespace tsf
}  // namespace win32
}  // namespace mozc
