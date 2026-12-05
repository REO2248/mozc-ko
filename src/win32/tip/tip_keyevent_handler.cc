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

#include "win32/tip/tip_keyevent_handler.h"

#include <msctf.h>
#include <wil/com.h>
#include <windows.h>

#include <algorithm>
#include <cstdint>
#include <iterator>
#include <memory>
#include <optional>
#include <string>
#include <utility>

#include "absl/log/check.h"
#include "absl/log/log.h"
#include "base/win32/wide_char.h"
#include "client/client_interface.h"
#include "config/korean_config.h"
#include "protocol/commands.pb.h"
#include "session/korean_session.h"
#include "win32/base/conversion_mode_util.h"
#include "win32/base/deleter.h"
#include "win32/base/input_state.h"
#include "win32/base/keyboard.h"
#include "win32/base/keyevent_handler.h"
#include "win32/base/surrogate_pair_observer.h"
#include "win32/tip/tip_edit_session.h"
#include "win32/tip/tip_input_mode_manager.h"
#include "win32/tip/tip_private_context.h"
#include "win32/tip/tip_status.h"
#include "win32/tip/tip_surrounding_text.h"
#include "win32/tip/tip_text_service.h"
#include "win32/tip/tip_thread_context.h"

namespace mozc {
namespace win32 {
namespace tsf {
namespace {

using ::mozc::commands::CompositionMode;
using ::mozc::commands::Context;
using ::mozc::commands::SessionCommand;

#ifndef GOOGLE_JAPANESE_INPUT_BUILD
KoreanSession::Key GetKoreanKey(
    WPARAM wparam, LPARAM lparam, const KeyboardStatus& keyboard,
    bool right_ctrl_converts, bool hangul_key_toggles,
    bool shift_space_toggles, bool right_ctrl_toggles, bool down,
    config::KoreanConfig::NoSpaceKeys no_space_keys,
    config::KoreanConfig::NoSpaceToggle no_space_toggle,
    config::KoreanConfig::RespaceKey respace_key) {
  using Kind = KoreanSession::Key::Kind;
  using Action = KoreanSession::Key::CandidateAction;
  using Edit = KoreanSession::Key::SpacingEdit;
  if (!down) {
    return {.kind = Kind::kKeyUp};
  }
  const UINT vk = LOWORD(wparam);
  const auto flags = static_cast<uint32_t>(lparam);
  const auto scan_code = static_cast<uint8_t>(flags >> 16);
  const bool extended = (flags & (1u << 24)) != 0;
  const bool repeat = (flags & (1u << 30)) != 0;
  const bool control = keyboard.IsPressed(VK_CONTROL);
  const bool shift = keyboard.IsPressed(VK_SHIFT);
  if (vk == VK_HANGUL) {
    return {.kind = hangul_key_toggles ? Kind::kToggle : Kind::kModifier,
            .repeat = repeat};
  }
  const bool right_ctrl = vk == VK_RCONTROL || (vk == VK_CONTROL && extended);
  if (vk == VK_HANJA || (right_ctrl_converts && !right_ctrl_toggles &&
                         right_ctrl &&
                         !keyboard.IsPressed(VK_LCONTROL) &&
                         !keyboard.IsPressed(VK_MENU) &&
                         !keyboard.IsPressed(VK_SHIFT) &&
                         !keyboard.IsPressed(VK_LWIN) &&
                         !keyboard.IsPressed(VK_RWIN))) {
    return {.kind = Kind::kHanja, .repeat = repeat};
  }
  switch (vk) {
    case VK_SHIFT:
    case VK_CONTROL:
    case VK_MENU:
    case VK_LSHIFT:
    case VK_RSHIFT:
    case VK_LCONTROL:
    case VK_RCONTROL:
    case VK_LMENU:
    case VK_RMENU:
    case VK_LWIN:
    case VK_RWIN:
    case VK_CAPITAL:
    case VK_NUMLOCK:
    case VK_SCROLL:
      return {.kind = Kind::kModifier};
  }
  const bool alt = keyboard.IsPressed(VK_MENU);
  const bool win =
      keyboard.IsPressed(VK_LWIN) || keyboard.IsPressed(VK_RWIN);
  if (shift_space_toggles && vk == VK_SPACE && shift && !control && !alt &&
      !win) {
    return {.kind = Kind::kToggle, .repeat = repeat};
  }
  const bool alt_or_win = alt || win;
  if (control && shift && alt && !win &&
      !keyboard.IsPressed(VK_RMENU)) {
    using Config = config::KoreanConfig;
    if (vk == VK_F9) {
      return {.kind = Kind::kHostShortcut};  // Excel full recalculation.
    }
    if (vk == VK_F11 &&
        respace_key == Config::RESPACE_CTRL_ALT_SHIFT_F11) {
      return {.kind = Kind::kRespace, .repeat = repeat};
    }
    if (vk == VK_F6 || vk == VK_INSERT) {
      const bool bound =
          (vk == VK_F6 && no_space_toggle == Config::NO_SPACE_TOGGLE_F6) ||
          (vk == VK_INSERT &&
           no_space_toggle == Config::NO_SPACE_TOGGLE_INSERT);
      return {.kind = bound ? Kind::kToggleNoSpace : Kind::kHostShortcut,
              .repeat = repeat};
    }
    constexpr Edit kActions[] = {Edit::kCaretLeft, Edit::kCaretRight,
                                 Edit::kSplit, Edit::kJoin};
    constexpr UINT kFunctionKeys[] = {VK_F7, VK_F8, VK_F10, VK_F12};
    constexpr UINT kNavigationKeys[] = {VK_HOME, VK_END, VK_PRIOR, VK_NEXT};
    for (size_t i = 0; i < std::size(kActions); ++i) {
      if (vk == kFunctionKeys[i] || vk == kNavigationKeys[i]) {
        const bool bound = (vk == kFunctionKeys[i] &&
                            no_space_keys == Config::NO_SPACE_FUNCTION_KEYS) ||
                           (vk == kNavigationKeys[i] &&
                            no_space_keys == Config::NO_SPACE_NAVIGATION_KEYS);
        return {.kind = bound ? Kind::kBoundary : Kind::kHostShortcut,
                .repeat = repeat,
                .spacing_edit = bound ? kActions[i] : Edit::kNone};
      }
    }
  }
  if (!alt_or_win && control && shift &&
      ((vk == VK_F11 && respace_key == config::KoreanConfig::RESPACE_CTRL_SHIFT_F11) ||
       (vk == VK_SPACE && respace_key == config::KoreanConfig::RESPACE_CTRL_SHIFT_SPACE))) {
    return {.kind = Kind::kRespace, .repeat = repeat};
  }
  if (!alt_or_win &&
      ((control && shift && vk == VK_F11) ||
       (control && !shift && (vk == VK_LEFT || vk == VK_RIGHT)) ||
       (!control && !shift && (vk == VK_F8 || vk == VK_F9)))) {
    return {.kind = Kind::kHostShortcut};
  }
  const bool shortcut = control || alt_or_win;
  if (shortcut) {
    if (control && !alt_or_win && shift && vk == VK_F12) {
      return {.kind = Kind::kRepair, .repeat = repeat};
    }
    return {.kind = Kind::kBoundary};
  }
  switch (vk) {
    case VK_BACK:
      return {.kind = Kind::kBackspace};
    case VK_SPACE:
      return {.kind = Kind::kSpace};
    case VK_RETURN:
      return {.kind = Kind::kEnter, .shift = shift};
    case VK_LEFT:
      return {.kind = Kind::kBoundary,
              .shift = shift,
              .horizontal_arrow = true,
              .candidate_action = Action::kPrevious};
    case VK_UP:
      return {.kind = Kind::kBoundary,
              .shift = shift,
              .candidate_action = Action::kPrevious};
    case VK_RIGHT:
      return {.kind = Kind::kBoundary,
              .shift = shift,
              .horizontal_arrow = true,
              .candidate_action = Action::kNext};
    case VK_DOWN:
      return {.kind = Kind::kBoundary,
              .shift = shift,
              .candidate_action = Action::kNext};
    case VK_HOME:
    case VK_END:
    case VK_INSERT:
    case VK_DELETE:
    case VK_PRIOR:
      return {.kind = Kind::kBoundary,
              .candidate_action = Action::kPreviousPage};
    case VK_TAB:
      return {.kind = Kind::kBoundary,
              .shift = shift,
              .candidate_action = Action::kTab};
    case VK_NEXT:
      return {.kind = Kind::kBoundary, .candidate_action = Action::kNextPage};
    case VK_ESCAPE:
      return {.kind = Kind::kBoundary, .candidate_action = Action::kCancel};
    case VK_PACKET:
      return {.kind = Kind::kBoundary};
  }
  if (vk >= VK_F1 && vk <= VK_F24) {
    return {.kind = Kind::kBoundary};
  }
  const bool is_digit = !shift && ((vk >= '1' && vk <= '9') ||
                                   (vk >= VK_NUMPAD1 && vk <= VK_NUMPAD9));
  return {.kind = Kind::kPhysical,
          .scan_code = scan_code,
          .extended = extended,
          .shift = shift,
          .repeat = repeat,
          .candidate_action = is_digit ? Action::kSelectNumber : Action::kNone,
          .candidate_number = static_cast<uint8_t>(
              vk >= VK_NUMPAD1 ? vk - VK_NUMPAD1 : vk - '1')};
}

HRESULT HandleKoreanKey(TipTextService* text_service, ITfContext* context,
                        bool is_key_down, WPARAM wparam, LPARAM lparam,
                        bool test, BOOL* eaten) {
  using Action = KoreanNativeKey::Action;
  using Kind = KoreanSession::Key::Kind;
  *eaten = FALSE;
  // Sample the modifier state when the key is delivered. TSF calls made while
  // handling the key can resynchronize the thread keyboard state with real
  // input, which must not change what the delivered key means.
  BYTE key_state[256] = {};
  const bool key_state_valid = ::GetKeyboardState(key_state) != FALSE;
  const KeyboardStatus keyboard_status(key_state);
  auto* state = text_service->GetPrivateContext(context);
  if (!state || (lparam & TipEditSession::kKoreanReplay)) {
    return S_OK;
  }
  auto korean = state->korean_state();
  if (is_key_down && korean->session.HasHanja()) {
    // The receipt for a just-opened list may still be queued.
    text_service->DrainRendererReceipts();
  }
  const int32_t focus_revision =
      text_service->GetThreadContext()->GetFocusRevision();
  std::optional<KoreanContextState::TestedKey> tested_key;
  if (is_key_down) {
    tested_key = std::exchange(korean->tested_key, std::nullopt);
  } else if (LOWORD(wparam) == VK_RETURN && korean->tested_key &&
             LOWORD(korean->tested_key->wparam) == VK_RETURN) {
    korean->tested_key.reset();
  }
  const bool already_tested = !test && tested_key &&
                              tested_key->focus_revision == focus_revision &&
                              tested_key->wparam == wparam &&
                              tested_key->lparam == lparam;
  if (already_tested && tested_key->consume_enter) {
    *eaten = TRUE;
  }
  if (is_key_down && !already_tested) {
    // Adopt a layout load that finished after the last timer tick before this
    // key starts a new composition. ApplyKoreanInputSettings still defers the
    // switch until the session is at a composition boundary.
    text_service->PollKoreanLayout();
    const bool had_suggestions = korean->session.HasSuggestions();
    state->ApplyKoreanInputSettings();
    if (had_suggestions && !korean->session.HasSuggestions()) {
      text_service->PostUIUpdateMessage();
    }
  }
  const UINT vk = LOWORD(wparam);
  const bool extended = (static_cast<uint32_t>(lparam) & (1u << 24)) != 0;
  const bool right_alt = vk == VK_RMENU || (vk == VK_MENU && extended);
  if (is_key_down && !right_alt && keyboard_status.IsPressed(VK_RMENU)) {
    korean->right_alt_used = true;
  }
  std::optional<KoreanSession::Key> right_alt_tap;
  if (!is_key_down && right_alt) {
    const bool used = std::exchange(korean->right_alt_used, false) ||
                      text_service->GetThreadContext()->FinishRightAltKeyup();
    const bool other_modifier =
        keyboard_status.IsPressed(VK_CONTROL) ||
        keyboard_status.IsPressed(VK_LMENU) ||
        keyboard_status.IsPressed(VK_SHIFT) ||
        keyboard_status.IsPressed(VK_LWIN) ||
        keyboard_status.IsPressed(VK_RWIN);
    if (state->right_alt_toggles() && !used && !other_modifier) {
      right_alt_tap = KoreanSession::Key{.kind = Kind::kToggle};
    }
  }
  const bool right_ctrl = vk == VK_RCONTROL || (vk == VK_CONTROL && extended);
  if (is_key_down && !right_ctrl && keyboard_status.IsPressed(VK_RCONTROL)) {
    korean->right_ctrl_used = true;
  }
  std::optional<KoreanSession::Key> right_ctrl_tap;
  if (!is_key_down && right_ctrl) {
    const bool used = std::exchange(korean->right_ctrl_used, false);
    const bool other_modifier =
        keyboard_status.IsPressed(VK_LCONTROL) ||
        keyboard_status.IsPressed(VK_MENU) ||
        keyboard_status.IsPressed(VK_SHIFT) ||
        keyboard_status.IsPressed(VK_LWIN) ||
        keyboard_status.IsPressed(VK_RWIN);
    if (state->right_ctrl_toggles() && !used && !other_modifier) {
      right_ctrl_tap = KoreanSession::Key{.kind = Kind::kToggle};
    }
  }
  const auto modifier_tap =
      right_alt_tap ? right_alt_tap : right_ctrl_tap;
  const auto key = modifier_tap.value_or(GetKoreanKey(
      wparam, lparam, keyboard_status, state->right_ctrl_converts(),
      state->hangul_key_toggles(), state->shift_space_toggles(),
      state->right_ctrl_toggles(), is_key_down, state->no_space_keys(),
      state->no_space_toggle(), state->respace_key()));
  using Edit = KoreanSession::Key::SpacingEdit;
  const bool committed_spacing =
      key.kind == Kind::kRespace ||
      (!korean->session.HasNoSpacePreedit() &&
       (key.spacing_edit == Edit::kSplit || key.spacing_edit == Edit::kJoin));
  if (key.kind == Kind::kHostShortcut ||
      (committed_spacing && korean->session.IsComposing()) ||
      (!committed_spacing && key.spacing_edit != Edit::kNone &&
       !korean->session.HasNoSpacePreedit())) {
    return S_OK;
  }
  TF_STATUS status = {};
  if (TipStatus::IsDisabledContext(context) ||
      TipStatus::IsEmptyContext(context) ||
      (SUCCEEDED(context->GetStatus(&status)) &&
       (status.dwDynamicFlags & TF_SD_READONLY))) {
    if (korean->session.HasSuggestions()) {
      korean->CancelSuggestions();
      text_service->PostUIUpdateMessage();
    }
    return S_OK;
  }
  if (korean->abandoned && korean->keys.empty() && !korean->replay_pending) {
    if (is_key_down) {
      TipEditSession::SubmitKorean(text_service, context, false);
    }
    return S_OK;
  }
  const bool open = TipEditSession::KoreanModeForNewKey(text_service, context);
  const bool forward_composition_enter =
      already_tested
          ? tested_key->forward_composition_enter
          : key.kind == Kind::kEnter && !key.shift &&
                config::ReadKoreanRegistryDword(L"KoreanEnterPassThrough")
                        .value_or(0) != 0;
  // A composition Enter belongs to TSF even if the composition ends during
  // delivery. An earlier queued boundary can already commit the composition.
  const bool consume_enter =
      *eaten || (key.kind == Kind::kEnter && open &&
                 !forward_composition_enter && korean->session.IsComposing() &&
                 (korean->composition || korean->deferred_no_space) &&
                 !korean->close.pending &&
                 std::ranges::all_of(korean->keys, [](const auto& pending) {
                   return pending.action == Action::kKey &&
                          (pending.key.kind == Kind::kPhysical ||
                           pending.key.kind == Kind::kModifier ||
                           pending.key.kind == Kind::kKeyUp);
                 }));
  uint32_t visible_token = korean->CheckSuggestionVisibility(
                               text_service->renderer_callback_window_handle())
                               ? korean->hanja_visibility_token
                               : 0;
  if (already_tested) {
    visible_token = tested_key->visible_token;
  }
  if (korean->keys.empty() && !korean->close.pending &&
      !korean->replay_pending && !(open && committed_spacing) &&
      !korean->session.NeedsKey(key, open)) {
    if (key.kind != KoreanSession::Key::Kind::kModifier &&
        key.kind != KoreanSession::Key::Kind::kKeyUp &&
        korean->session.HasSuggestions()) {
      korean->CancelSuggestions();
      text_service->PostUIUpdateMessage();
    }
    return S_OK;
  }
  if (test) {
    if (is_key_down) {
      korean->tested_key = {wparam, lparam, visible_token, focus_revision,
                            korean->selection_revision,
                            consume_enter, forward_composition_enter};
    }
    *eaten = TRUE;
    return S_OK;
  }
  KoreanNativeKey work{
      .key = key,
      .window = ::GetFocus(),
      .wparam = wparam,
      .lparam = lparam,
      .focus_revision = focus_revision,
      .input_revision = korean->input_revision,
      .selection_revision =
          committed_spacing
              ? std::optional(already_tested ? tested_key->selection_revision
                                             : korean->selection_revision)
              : std::nullopt,
      .suggestion_generation = korean->suggestion_generation,
      .visible_suggestion_token = visible_token,
      .open = open,
      .forward_composition_enter = forward_composition_enter,
      .consumed = consume_enter};
  std::copy_n(key_state, work.keyboard.size(), work.keyboard.begin());
  work.keyboard_valid = key_state_valid;
  return TipEditSession::OnKoreanKey(text_service, context, work, eaten);
}
#endif

// Defined in the following white paper.
// http://msdn.microsoft.com/en-us/library/windows/apps/hh967425.aspx
constexpr UINT kTouchKeyboardNextPage = 0xf003;
constexpr UINT kTouchKeyboardPreviousPage = 0xf004;

// Unlike IMM32 Mozc which is marked as IME_PROP_ACCEPT_WIDE_VKEY,
// TSF Mozc cannot always receive a VK_PACKET keyevent whose high word consists
// of a Unicode character. To retrieve the underlaying Unicode character,
// use ToUnicode API as documented in the following white paper.
// http://msdn.microsoft.com/en-us/library/windows/apps/hh967425.aspx
VirtualKey GetVK(WPARAM wparam, const KeyboardStatus& keyboad_status) {
  if (LOWORD(wparam) != VK_PACKET) {
    return VirtualKey::FromVirtualKey(wparam);
  }

  const UINT scan_code = ::MapVirtualKey(wparam, MAPVK_VK_TO_VSC);
  wchar_t buffer[4] = {};
  if (::ToUnicode(wparam, scan_code, keyboad_status.status(), buffer,
                  std::size(buffer), 0) != 1) {
    return VirtualKey::FromVirtualKey(wparam);
  }
  const uint32_t ucs2 = buffer[0];
  if (ucs2 == L' ') {
    return VirtualKey::FromVirtualKey(VK_SPACE);
  }
  if (L'0' <= ucs2 && ucs2 <= L'9') {
    return VirtualKey::FromVirtualKey(ucs2);
  }
  if (L'a' <= ucs2 && ucs2 <= L'z') {
    return VirtualKey::FromVirtualKey(L'z' - ucs2 + L'A');
  }
  if (L'A' <= ucs2 && ucs2 <= L'Z') {
    return VirtualKey::FromVirtualKey(ucs2);
  }

  // Emulate IME_PROP_ACCEPT_WIDE_VKEY.
  return VirtualKey::FromCombinedVirtualKey(ucs2 << 16 | VK_PACKET);
}

bool GetOpenAndMode(TipTextService* text_service, ITfContext* context,
                    bool* open, uint32_t* logical_mode,
                    uint32_t* visible_mode) {
  DCHECK(text_service);
  DCHECK(context);
  DCHECK(open);
  DCHECK(logical_mode);
  DCHECK(visible_mode);
  const TipInputModeManager* input_mode_manager =
      text_service->GetThreadContext()->GetInputModeManager();
  const bool is_open = input_mode_manager->GetEffectiveOpenClose();
  *open = (!TipStatus::IsDisabledContext(context) && is_open);

  bool prefer_kana_input = false;
  TipPrivateContext* private_context = text_service->GetPrivateContext(context);
  if (private_context) {
    prefer_kana_input = private_context->input_behavior().prefer_kana_input;
  }
  const CompositionMode tsf_mode = input_mode_manager->GetTsfConversionMode();
  const CompositionMode effective_mode =
      input_mode_manager->GetEffectiveConversionMode();

  const bool has_valid_logical_mode = ConversionModeUtil::ToNativeMode(
      tsf_mode, prefer_kana_input, logical_mode);
  const bool has_valid_visible_mode = ConversionModeUtil::ToNativeMode(
      effective_mode, prefer_kana_input, visible_mode);
  return has_valid_logical_mode && has_valid_visible_mode;
}

void FillMozcContextCommon(TipTextService* text_service, ITfContext* context,
                           Context* mozc_context) {
  if (mozc_context == nullptr) {
    return;
  }
  mozc_context->set_revision(
      text_service->GetThreadContext()->GetFocusRevision());
  wil::com_ptr_nothrow<ITfContextView> context_view;
  if (FAILED(context->GetActiveView(&context_view))) {
    return;
  }
  if (context_view == nullptr) {
    return;
  }
  HWND attached_window = nullptr;
  if (FAILED(context_view->GetWnd(&attached_window))) {
    return;
  }
}

HRESULT OnTestKey(TipTextService* text_service, ITfContext* context,
                  bool is_key_down, WPARAM wparam, LPARAM lparam, BOOL* eaten) {
#ifndef GOOGLE_JAPANESE_INPUT_BUILD
  return HandleKoreanKey(text_service, context, is_key_down, wparam, lparam,
                         /*test=*/true, eaten);
#endif
  DCHECK(text_service);
  DCHECK(eaten);
  TipPrivateContext* private_context = text_service->GetPrivateContext(context);
  if (private_context == nullptr) {
    *eaten = FALSE;
    return S_OK;
  }

  BYTE key_state[256] = {};
  if (!::GetKeyboardState(key_state)) {
    *eaten = FALSE;
    return S_OK;
  }

  bool open = false;
  uint32_t logical_mode = 0;
  uint32_t visible_mode = 0;
  if (!GetOpenAndMode(text_service, context, &open, &logical_mode,
                      &visible_mode)) {
    *eaten = FALSE;
    return S_OK;
  }

  const KeyboardStatus keyboard_status(key_state);
  const LParamKeyInfo key_info(lparam);
  VirtualKey vk = GetVK(wparam, keyboard_status);

  if (open) {
    // Check if this key event is handled by VKBackBasedDeleter to support
    // *deletion_range* rule.
    const ClientAction vk_back_action =
        private_context->GetDeleter()->OnKeyEvent(
            vk.virtual_key(), key_info.IsKeyDownInImeProcessKey(), true);
    switch (vk_back_action) {
      case ClientAction::DO_DEFAULT_ACTION:
        // do nothing.
        break;
      case ClientAction::CALL_END_DELETION_THEN_DO_DEFAULT_ACTION:
        private_context->GetDeleter()->EndDeletion();
        break;
      case ClientAction::SEND_KEY_TO_APPLICATION:
        *eaten = FALSE;  // Do not consume this key.
        return S_OK;
      case ClientAction::CONSUME_KEY_BUT_NEVER_SEND_TO_SERVER:
        *eaten = TRUE;  // Consume this key but do not send this key to server.
        return S_OK;
      case ClientAction::CALL_END_DELETION_BUT_NEVER_SEND_TO_SERVER:
      case ClientAction::APPLY_PENDING_STATUS:
      default:
        DLOG(FATAL) << "this action is not applicable to OnTestKey.";
        *eaten = FALSE;
        return E_UNEXPECTED;
    }

    const SurrogatePairObserver::ClientAction surrogate_action =
        private_context->GetSurrogatePairObserver()->OnTestKeyEvent(
            vk, is_key_down);
    switch (surrogate_action.type) {
      case SurrogatePairObserver::DO_DEFAULT_ACTION:
        break;
      case SurrogatePairObserver::DO_DEFAULT_ACTION_WITH_RETURNED_UCS4:
        vk = VirtualKey::FromUnicode(surrogate_action.codepoint);
        break;
      case SurrogatePairObserver::CONSUME_KEY_BUT_NEVER_SEND_TO_SERVER:
        *eaten = TRUE;
        return S_OK;  // Consume this key but do not send this key to server.
      default:
        DLOG(FATAL) << "this action is not applicable to OnTestKey.";
        break;
    }

    // Handle NextPage/PrevPage button on the on-screen keyboard.
    if (key_info.IsKeyDownInImeProcessKey() &&
        ((vk.wide_char() == kTouchKeyboardNextPage) ||
         (vk.wide_char() == kTouchKeyboardPreviousPage))) {
      *eaten = TRUE;
      return S_OK;
    }
  }

  // Make an immutable snapshot of |private_context->ime_behavior_|, which
  // cannot be substituted for by const reference.
  InputBehavior behavior = private_context->input_behavior();
  Context mozc_context;
  FillMozcContextCommon(text_service, context, &mozc_context);

  // Update On/Off mode and conversion mode.
  InputState input_state;
  input_state.last_down_key = private_context->last_down_key();
  input_state.logical_conversion_mode = logical_mode;
  input_state.visible_conversion_mode = visible_mode;
  input_state.open = open;

  InputState next_state;
  commands::Output temporal_output;
  std::unique_ptr<Win32KeyboardInterface> keyboard(
      Win32KeyboardInterface::CreateDefault());

  const KeyEventHandlerResult result = KeyEventHandler::ImeProcessKey(
      vk, key_info.GetScanCode(), is_key_down, keyboard_status, behavior,
      input_state, mozc_context, private_context->GetClient(), keyboard.get(),
      &next_state, &temporal_output);
  if (!result.succeeded) {
    *eaten = FALSE;
    return S_OK;
  }

  *private_context->mutable_last_down_key() = next_state.last_down_key;

  if (result.should_be_sent_to_server && temporal_output.has_consumed()) {
    *private_context->mutable_last_output() = temporal_output;
  }
  const TipInputModeManager::Action action =
      text_service->GetThreadContext()->GetInputModeManager()->OnTestKey(
          vk, is_key_down, result.should_be_eaten);
  if (action == TipInputModeManager::kUpdateUI) {
    text_service->PostUIUpdateMessage();
  }
  *eaten = result.should_be_eaten ? TRUE : FALSE;
  return S_OK;
}

void FillMozcContextForOnKey(TipTextService* text_service, ITfContext* context,
                             Context* mozc_context) {
  FillMozcContextCommon(text_service, context, mozc_context);
  TipSurroundingTextInfo info;
  if (!TipSurroundingText::Get(text_service, context, &info)) {
    return;
  }
  if (info.has_preceding_text) {
    mozc_context->set_preceding_text(WideToUtf8(info.preceding_text));
  }
  if (info.has_following_text) {
    mozc_context->set_following_text(WideToUtf8(info.following_text));
  }
}

HRESULT OnKey(TipTextService* text_service, ITfContext* context,
              bool is_key_down, WPARAM wparam, LPARAM lparam, BOOL* eaten) {
#ifndef GOOGLE_JAPANESE_INPUT_BUILD
  return HandleKoreanKey(text_service, context, is_key_down, wparam, lparam,
                         /*test=*/false, eaten);
#endif
  DCHECK(text_service);
  DCHECK(eaten);
  TipPrivateContext* private_context = text_service->GetPrivateContext(context);
  if (private_context == nullptr) {
    *eaten = FALSE;
    return S_OK;
  }

  BYTE key_state[256] = {};
  if (!::GetKeyboardState(key_state)) {
    *eaten = FALSE;
    return S_OK;
  }

  bool open = false;
  uint32_t logical_mode = 0;
  uint32_t visible_mode = 0;
  if (!GetOpenAndMode(text_service, context, &open, &logical_mode,
                      &visible_mode)) {
    *eaten = FALSE;
    return S_OK;
  }

  const LParamKeyInfo key_info(lparam);
  const KeyboardStatus keyboard_status(key_state);
  VirtualKey vk = GetVK(wparam, keyboard_status);

  const ClientAction vk_back_action = private_context->GetDeleter()->OnKeyEvent(
      vk.virtual_key(), is_key_down, false);

  // Check if this key event is handled by VKBackBasedDeleter to support
  // *deletion_range* rule.
  bool use_pending_output = false;
  bool ignore_this_keyevent = false;
  if (open) {
    switch (vk_back_action) {
      case ClientAction::DO_DEFAULT_ACTION:
        // do nothing.
        break;
      case ClientAction::CALL_END_DELETION_THEN_DO_DEFAULT_ACTION:
        private_context->GetDeleter()->EndDeletion();
        break;
      case ClientAction::APPLY_PENDING_STATUS:
        use_pending_output = true;
        break;
      case ClientAction::CONSUME_KEY_BUT_NEVER_SEND_TO_SERVER:
        ignore_this_keyevent = true;
        break;
      case ClientAction::CALL_END_DELETION_BUT_NEVER_SEND_TO_SERVER:
        ignore_this_keyevent = true;
        private_context->GetDeleter()->EndDeletion();
        break;
      case ClientAction::SEND_KEY_TO_APPLICATION:
      default:
        DLOG(FATAL) << "this action is not applicable to OnKey.";
        break;
    }
    if (ignore_this_keyevent) {
      *eaten = TRUE;
      return S_OK;
    }

    const SurrogatePairObserver::ClientAction surrogate_action =
        private_context->GetSurrogatePairObserver()->OnKeyEvent(vk,
                                                                is_key_down);
    switch (surrogate_action.type) {
      case SurrogatePairObserver::DO_DEFAULT_ACTION:
        break;
      case SurrogatePairObserver::DO_DEFAULT_ACTION_WITH_RETURNED_UCS4:
        vk = VirtualKey::FromUnicode(surrogate_action.codepoint);
        break;
      case SurrogatePairObserver::CONSUME_KEY_BUT_NEVER_SEND_TO_SERVER:
        ignore_this_keyevent = true;
        break;
      default:
        DLOG(FATAL) << "this action is not applicable to OnKey.";
        ignore_this_keyevent = true;
        break;
    }

    if (ignore_this_keyevent) {
      *eaten = TRUE;
      return S_OK;
    }
  }

  commands::Output temporal_output;
  if (use_pending_output) {
    // In this case, we have a pending output. So no need to call
    // KeyEventHandler::ImeToAsciiEx.
    temporal_output = private_context->GetDeleter()->pending_output();
  } else if (open && is_key_down &&
             (vk.wide_char() == kTouchKeyboardPreviousPage)) {
    // Handle PrevPage button on the on-screen keyboard.
    SessionCommand command;
    command.set_type(SessionCommand::CONVERT_PREV_PAGE);
    if (!private_context->GetClient()->SendCommand(command, &temporal_output)) {
      *eaten = FALSE;
      return E_FAIL;
    }
    ignore_this_keyevent = false;
  } else if (open && is_key_down &&
             (vk.wide_char() == kTouchKeyboardNextPage)) {
    // Handle NextPage button on the on-screen keyboard.
    SessionCommand command;
    command.set_type(SessionCommand::CONVERT_NEXT_PAGE);
    if (!private_context->GetClient()->SendCommand(command, &temporal_output)) {
      *eaten = FALSE;
      return E_FAIL;
    }
    ignore_this_keyevent = false;
  } else {
    InputBehavior behavior = private_context->input_behavior();

    // Update On/Off state a conversion mode.
    InputState ime_state;
    ime_state.logical_conversion_mode = logical_mode;
    ime_state.visible_conversion_mode = visible_mode;
    ime_state.open = open;
    ime_state.last_down_key = private_context->last_down_key();

    // This call is placed in OnKey instead on OnTestKey because VK_DBE_ROMAN
    // and VK_DBE_NOROMAN are handled as preserved keys in TSF Mozc.
    // See b/3118905 for why this is necessary.
    KeyEventHandler::UpdateBehaviorInImeProcessKey(
        vk, is_key_down, ime_state, private_context->mutable_input_behavior());

    std::unique_ptr<Win32KeyboardInterface> keyboard(
        Win32KeyboardInterface::CreateDefault());

    Context mozc_context;
    FillMozcContextForOnKey(text_service, context, &mozc_context);

    InputState next_state;
    const KeyEventHandlerResult result = KeyEventHandler::ImeToAsciiEx(
        vk, key_info.GetScanCode(), is_key_down, keyboard_status, behavior,
        ime_state, mozc_context, private_context->GetClient(), keyboard.get(),
        &next_state, &temporal_output);

    if (!result.succeeded) {
      // no message generated.
      *eaten = FALSE;
      return S_OK;
    }

    *private_context->mutable_last_down_key() = next_state.last_down_key;

    const TipInputModeManager::Action action =
        text_service->GetThreadContext()->GetInputModeManager()->OnKey(
            vk, is_key_down, result.should_be_eaten);
    if (action == TipInputModeManager::Action::kUpdateUI) {
      text_service->PostUIUpdateMessage();
    }

    if (!result.should_be_sent_to_server) {
      // no message generated.
      *eaten = FALSE;
      return S_OK;
    }

    ignore_this_keyevent = !result.should_be_eaten;
  }

  // TSF spec guarantees that key event handling can always be a synchronous
  // operation.
  TipEditSession::OnOutputReceivedSync(text_service, context, temporal_output);
  *eaten = !ignore_this_keyevent ? TRUE : FALSE;

  return S_OK;
}

constexpr bool kKeyDown = true;
constexpr bool kKeyUp = false;

}  // namespace

HRESULT TipKeyeventHandler::OnTestKeyDown(TipTextService* text_service,
                                          ITfContext* context, WPARAM wparam,
                                          LPARAM lparam, BOOL* eaten) {
  return OnTestKey(text_service, context, kKeyDown, wparam, lparam, eaten);
}

HRESULT TipKeyeventHandler::OnTestKeyUp(TipTextService* text_service,
                                        ITfContext* context, WPARAM wparam,
                                        LPARAM lparam, BOOL* eaten) {
  return OnTestKey(text_service, context, kKeyUp, wparam, lparam, eaten);
}

HRESULT TipKeyeventHandler::OnKeyDown(TipTextService* text_service,
                                      ITfContext* context, WPARAM wparam,
                                      LPARAM lparam, BOOL* eaten) {
  return OnKey(text_service, context, kKeyDown, wparam, lparam, eaten);
}

HRESULT TipKeyeventHandler::OnKeyUp(TipTextService* text_service,
                                    ITfContext* context, WPARAM wparam,
                                    LPARAM lparam, BOOL* eaten) {
  return OnKey(text_service, context, kKeyUp, wparam, lparam, eaten);
}

HRESULT TipKeyeventHandler::OnPreservedKey(TipTextService* text_service,
                                           ITfContext* context,
                                           UINT virtual_key, bool repeat,
                                           BOOL* eaten) {
  BOOL dummy_eaten = FALSE;
  if (eaten == nullptr) {
    eaten = &dummy_eaten;
  }
  *eaten = FALSE;
  const UINT alt_down = (::GetKeyState(VK_MENU) & 0x8000) != 0 ? 1 : 0;
  const UINT scan_code = ::MapVirtualKey(virtual_key, 0);
  const UINT lparam = (alt_down << 29) | (scan_code << 16) |
                      (repeat ? 1u << 30 : 0u) | 1;
  const HRESULT result =
      OnKeyDown(text_service, context, virtual_key, lparam, eaten);
  if (*eaten == FALSE && virtual_key == VK_F10) {
    // Special treatment for F10:
    // Setting FALSE to |*eaten| is not enough when F10 key is handled by the
    // application. So here manually compose WM_SYSKEYDOWN message to emulate
    // F10 key.
    // http://msdn.microsoft.com/en-us/library/ms646286.aspx
    ::PostMessage(::GetFocus(), WM_SYSKEYDOWN, VK_F10, lparam);
  }
  return result;
}

}  // namespace tsf
}  // namespace win32
}  // namespace mozc
