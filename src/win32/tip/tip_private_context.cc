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

#include "win32/tip/tip_private_context.h"

#include <msctf.h>

#include <array>
#include <cwchar>
#include <memory>
#include <mutex>
#include <optional>
#include <string>

#include "base/const.h"
#include "base/win32/wide_char.h"
#include "client/client.h"
#include "client/client_interface.h"
#include "config/config_handler.h"
#include "config/korean_config.h"
#include "protocol/commands.pb.h"
#include "protocol/config.pb.h"
#include "session/korean_session.h"
#include "session/korean_user_dictionary.h"
#include "win32/base/config_snapshot.h"
#include "win32/base/deleter.h"
#include "win32/base/input_state.h"
#include "win32/base/keyboard.h"
#include "win32/base/surrogate_pair_observer.h"
#include "win32/tip/tip_text_service.h"
#include "win32/tip/tip_ui_element_manager.h"

namespace mozc {
namespace win32 {
namespace tsf {

using ::mozc::client::ClientFactory;
using ::mozc::client::ClientInterface;
using ::mozc::commands::Capability;
using ::mozc::commands::Output;

namespace {

KoreanLayout ToKoreanLayout(config::KoreanConfig::Layout layout) {
  switch (layout) {
    case config::KoreanConfig::SEBEOLSIK_390:
      return KoreanLayout::kSebeolsik390;
    case config::KoreanConfig::SEBEOLSIK_FINAL:
      return KoreanLayout::kSebeolsikFinal;
    case config::KoreanConfig::SHIN_SEBEOLSIK_P2:
      return KoreanLayout::kShinSebeolsikP2;
    case config::KoreanConfig::SHIN_SEBEOLSIK_2012:
      return KoreanLayout::kShinSebeolsik2012;
    case config::KoreanConfig::SEBEOLSIK_2014:
      return KoreanLayout::kSebeolsik2014;
    case config::KoreanConfig::DUBEOLSIK_KUKGYU:
      return KoreanLayout::kDubeolsikKukgyu;
    case config::KoreanConfig::DUBEOLSIK_OLD:
      return KoreanLayout::kDubeolsikOld;
    case config::KoreanConfig::SEBEOLSIK_OLD:
      return KoreanLayout::kSebeolsikOld;
    default:
      return KoreanLayout::kDubeolsik;
  }
}

KoreanSuggestionOptions ReadKoreanSuggestions(
    const config::KoreanConfig& settings) {
  KoreanSuggestionOptions options{
      .completion = settings.completion(),
      .next_word = settings.next_word(),
      .typo = settings.typo(),
      .number = settings.number(),
      .date = settings.date(),
      .emoji = settings.emoji(),
      .repair = settings.repair(),
      .spacing = settings.spacing(),
      .learning = settings.learning(),
      .keyboard = ::GetKeyboardType(0) == 0x7
                      ? ko_typo::KeyboardGeometry::kJis
                      : ko_typo::KeyboardGeometry::kAnsi,
      .user_dictionary = KoreanUserDictionary::ForCurrentProfile(),
  };
  std::array<wchar_t, 1024> joins{};
  DWORD size = sizeof(joins) - sizeof(wchar_t);
  if (options.spacing &&
      ::RegGetValueW(HKEY_CURRENT_USER, kMozcRegKey, L"KoreanSpacingJoins",
                     RRF_RT_REG_MULTI_SZ, nullptr, joins.data(),
                     &size) == ERROR_SUCCESS) {
    for (const wchar_t* term = joins.data(); *term != L'\0';
         term += std::wcslen(term) + 1) {
      options.joined_terms.push_back(WideToUtf8(term));
    }
  }
  return options;
}

}  // namespace

namespace {
bool RendererWindowMatches(HWND receiver, HWND window, WPARAM token) {
  return token && window && ::IsWindowVisible(window) &&
         ::GetPropW(window, kHanjaVisibleReceiver) == receiver &&
         reinterpret_cast<uintptr_t>(::GetPropW(window, kHanjaVisibleToken)) ==
             token;
}
}  // namespace

bool KoreanContextState::CheckSuggestionVisibility(HWND receiver) {
  if (!session.SuggestionPresented()) return false;
  if (RendererWindowMatches(receiver, suggestion_window,
                            hanja_visibility_token)) {
    return true;
  }
  session.RevokeSuggestionPresentation();
  suggestion_window = nullptr;
  hanja_visibility_token = 0;
  return false;
}

void KoreanContextState::AcceptRendererReceipt(HWND receiver, WPARAM token,
                                               HWND window,
                                               int32_t focus_revision) {
  if (token != hanja_visibility_token ||
      !RendererWindowMatches(receiver, window, token))
    return;
  if (session.HasSuggestions()) {
    if (suggestion_focus_revision != focus_revision || close.pending) return;
    suggestion_window = window;
  }
  session.MarkHanjaPresented();
}

bool KoreanContextState::CancelRendererCandidates(HWND receiver, WPARAM token,
                                                  HWND window,
                                                  int32_t focus_revision) {
  // An outstanding edit may already be writing the selected candidate. Only
  // acknowledge a cancellation while the displayed page still owns input.
  if (token != hanja_visibility_token ||
      !RendererWindowMatches(receiver, window, token) || edit || editing ||
      key_requested || !keys.empty() || close.pending || retired ||
      replay_pending || abandoned) {
    return false;
  }
  if (session.HasHanja() && hanja_focus_revision == focus_revision) {
    CancelHanja();
    return true;
  }
  if (session.HasSuggestions() && suggestion_focus_revision == focus_revision) {
    CancelSuggestions();
    return true;
  }
  return false;
}

class TipPrivateContext::InternalState {
 public:
  InternalState() : client_(ClientFactory::NewClient()) {}
  std::unique_ptr<client::ClientInterface> client_;
  SurrogatePairObserver surrogate_pair_observer_;
  commands::Output last_output_;
  VirtualKey last_down_key_;
  InputBehavior input_behavior_;
  TipUiElementManager ui_element_manager_;
  VKBackBasedDeleter deleter_;
  std::shared_ptr<KoreanContextState> korean_state_;
  std::optional<config::KoreanConfig> korean_settings_;
  std::shared_ptr<const hangul::CompiledLayout> custom_layout_;
  KoreanLayout applied_korean_layout_ = KoreanLayout::kDubeolsik;
  bool korean_input_settings_pending_ = false;
  bool korean_suggestion_settings_pending_ = false;
  bool right_alt_toggles_ = true;
  bool hangul_key_toggles_ = true;
  bool shift_space_toggles_ = false;
  bool right_ctrl_toggles_ = false;
  std::optional<bool> korean_no_space_pending_;
  config::KoreanConfig::NoSpaceKeys no_space_keys_ =
      config::KoreanConfig::NO_SPACE_NAVIGATION_KEYS;
  config::KoreanConfig::NoSpaceToggle no_space_toggle_ =
      config::KoreanConfig::NO_SPACE_TOGGLE_DISABLED;
  config::KoreanConfig::RespaceKey respace_key_ =
      config::KoreanConfig::RESPACE_CTRL_SHIFT_SPACE;
  bool right_ctrl_converts_ = true;
};

TipPrivateContext::TipPrivateContext()
    : state_(std::make_unique<InternalState>()) {
  EnsureInitialized();
}

TipPrivateContext::~TipPrivateContext() = default;

ClientInterface* TipPrivateContext::GetClient() {
  return state_->client_.get();
}

void TipPrivateContext::EnsureInitialized() {
#ifndef GOOGLE_JAPANESE_INPUT_BUILD
  if (!state_->korean_state_) {
    const auto settings =
        config::ReadKoreanConfig(*config::ConfigHandler::GetSharedConfig());
    state_->applied_korean_layout_ = ToKoreanLayout(settings.layout());
    state_->korean_state_ =
        std::make_shared<KoreanContextState>(state_->applied_korean_layout_);
    RefreshKoreanConfig(settings);
    ApplyKoreanInputSettings();
    ClearKoreanHistoryIfRequested();
  }
  return;
#endif
  if (!state_->input_behavior_.initialized) {
    state_->client_->Reset();

    Capability capability;
    capability.set_text_deletion(Capability::DELETE_PRECEDING_TEXT);
    state_->client_->set_client_capability(capability);
  }

  // Try to reflect the current config to the IME behavior.
  ConfigSnapshot::Info snapshot;
  if (ConfigSnapshot::Get(&snapshot)) {
    auto* behavior = &state_->input_behavior_;
    behavior->prefer_kana_input = snapshot.use_kana_input;
    behavior->use_romaji_key_to_toggle_input_style =
        snapshot.use_keyboard_to_change_preedit_method;
    behavior->use_mode_indicator = snapshot.use_mode_indicator;
    behavior->direct_mode_keys = snapshot.direct_mode_keys;
    behavior->initialized = true;
  }
}

bool TipPrivateContext::RefreshKoreanConfig(
    const config::KoreanConfig& settings) {
  if (!state_->korean_state_) return false;
  const auto& old = state_->korean_settings_;
  if (old && old->SerializeAsString() == settings.SerializeAsString()) {
    return false;
  }
  state_->korean_input_settings_pending_ |=
      !old || old->right_alt_toggles() != settings.right_alt_toggles() ||
      old->hangul_key_toggles() != settings.hangul_key_toggles() ||
      old->shift_space_toggles() != settings.shift_space_toggles() ||
      old->right_ctrl_toggles() != settings.right_ctrl_toggles() ||
      old->right_ctrl_converts() != settings.right_ctrl_converts() ||
      old->no_space_keys() != settings.no_space_keys() ||
      old->no_space_toggle() != settings.no_space_toggle() ||
      old->custom_layout_id() != settings.custom_layout_id() ||
      old->respace_key() != settings.respace_key() ||
      old->engine_options().SerializeAsString() !=
          settings.engine_options().SerializeAsString();
  if (!old || old->no_space_mode() != settings.no_space_mode()) {
    state_->korean_no_space_pending_ = settings.no_space_mode();
    state_->korean_input_settings_pending_ = true;
  }
  state_->korean_state_->CancelSuggestions();
  state_->korean_settings_ = settings;
  state_->korean_suggestion_settings_pending_ = true;
  ApplyKoreanSuggestionSettings();
  return true;
}

bool TipPrivateContext::KoreanSuggestionSettingsCurrent() const {
  return !state_->korean_suggestion_settings_pending_;
}

bool TipPrivateContext::SetKoreanCustomLayout(
    std::shared_ptr<const hangul::CompiledLayout> layout) {
  if (layout == state_->custom_layout_) return false;
  state_->custom_layout_ = std::move(layout);
  state_->korean_input_settings_pending_ = true;
  return true;
}

void TipPrivateContext::ApplyKoreanSuggestionSettings() {
  auto& context = *state_->korean_state_;
  // An edit retry may still own a copy of the old session. Let it finish
  // before swapping models, and suppress suggestions while it finishes.
  if (!state_->korean_suggestion_settings_pending_ || context.editing ||
      context.edit) {
    return;
  }
  context.session.EnableSuggestions(
      ReadKoreanSuggestions(*state_->korean_settings_));
  state_->korean_suggestion_settings_pending_ = false;
}

void TipPrivateContext::ApplyKoreanInputSettings() {
  ApplyKoreanSuggestionSettings();
  auto& context = *state_->korean_state_;
  const auto& settings = *state_->korean_settings_;
  if (state_->korean_input_settings_pending_) {
    state_->right_alt_toggles_ = settings.right_alt_toggles();
    state_->hangul_key_toggles_ = settings.hangul_key_toggles();
    state_->shift_space_toggles_ = settings.shift_space_toggles();
    state_->right_ctrl_toggles_ = settings.right_ctrl_toggles();
    state_->right_ctrl_converts_ = settings.right_ctrl_converts();
  }
  if (context.session.IsComposing() ||
      context.session.HasHanja() || context.composition || context.editing ||
      context.edit || context.close.pending || !context.keys.empty() ||
      context.replay_pending) {
    return;
  }
  // The settings dialog and reg.exe both write HKCU. Resolve the layout
  // before starting a new composition, independently of the file watcher.
  const auto shared_config = config::ConfigHandler::GetSharedConfig();
  const KoreanLayout layout =
      ToKoreanLayout(config::ReadKoreanLayout(shared_config->korean_config()));
  if (layout == state_->applied_korean_layout_ &&
      !state_->korean_input_settings_pending_) {
    return;
  }
  if (context.session.HasSuggestions()) context.CancelSuggestions();
  context.session.SetInputMethod(layout, settings.engine_options(),
                                 state_->custom_layout_);
  state_->applied_korean_layout_ = layout;
  state_->no_space_keys_ = settings.no_space_keys();
  state_->no_space_toggle_ = settings.no_space_toggle();
  state_->respace_key_ = settings.respace_key();
  context.session.SetNoSpaceToggleEnabled(
      settings.no_space_toggle() !=
      config::KoreanConfig::NO_SPACE_TOGGLE_DISABLED);
  if (state_->korean_no_space_pending_) {
    context.session.SetNoSpaceMode(*state_->korean_no_space_pending_);
    state_->korean_no_space_pending_.reset();
  }
  state_->korean_input_settings_pending_ = false;
}

bool TipPrivateContext::ClearKoreanHistoryIfRequested() {
  // All TSF threads in this process share the predictor.
  static std::mutex mutex;
  std::lock_guard lock(mutex);
  const auto settings = config::ConfigHandler::GetSharedConfig();
  const auto& token = settings->korean_config().clear_history_token();
  const uint32_t legacy_generation =
      config::ReadKoreanRegistryDword(L"KoreanClearHistory").value_or(0);
  // A fresh process has no in-memory history to clear.
  static std::string applied_token = token;
  static uint32_t applied_legacy_generation = legacy_generation;
  if (applied_token == token && applied_legacy_generation == legacy_generation) {
    return true;
  }
  if (!KoreanSuggestionModel::ClearHistory()) return false;
  applied_token = token;
  applied_legacy_generation = legacy_generation;
  return true;
}

std::shared_ptr<KoreanContextState> TipPrivateContext::korean_state() const {
  return state_->korean_state_;
}

bool TipPrivateContext::right_alt_toggles() const {
  return state_->right_alt_toggles_;
}

bool TipPrivateContext::hangul_key_toggles() const {
  return state_->hangul_key_toggles_;
}

bool TipPrivateContext::shift_space_toggles() const {
  return state_->shift_space_toggles_;
}

bool TipPrivateContext::right_ctrl_toggles() const {
  return state_->right_ctrl_toggles_;
}

config::KoreanConfig::NoSpaceKeys TipPrivateContext::no_space_keys() const {
  return state_->no_space_keys_;
}

config::KoreanConfig::NoSpaceToggle TipPrivateContext::no_space_toggle() const {
  return state_->no_space_toggle_;
}

config::KoreanConfig::RespaceKey TipPrivateContext::respace_key() const {
  return state_->respace_key_;
}

bool TipPrivateContext::right_ctrl_converts() const {
  return state_->right_ctrl_converts_;
}

SurrogatePairObserver* TipPrivateContext::GetSurrogatePairObserver() {
  return &state_->surrogate_pair_observer_;
}

TipUiElementManager* TipPrivateContext::GetUiElementManager() {
  return &state_->ui_element_manager_;
}

VKBackBasedDeleter* TipPrivateContext::GetDeleter() {
  return &state_->deleter_;
}

const Output& TipPrivateContext::last_output() const {
  return state_->last_output_;
}

Output* TipPrivateContext::mutable_last_output() {
  return &state_->last_output_;
}

const VirtualKey& TipPrivateContext::last_down_key() const {
  return state_->last_down_key_;
}

VirtualKey* TipPrivateContext::mutable_last_down_key() {
  return &state_->last_down_key_;
}

const InputBehavior& TipPrivateContext::input_behavior() const {
  return state_->input_behavior_;
}

InputBehavior* TipPrivateContext::mutable_input_behavior() {
  return &state_->input_behavior_;
}

}  // namespace tsf
}  // namespace win32
}  // namespace mozc
