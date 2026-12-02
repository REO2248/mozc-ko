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
#include <atomic>
#include <cwchar>
#include <memory>

#include "base/const.h"
#include "base/win32/wide_char.h"
#include "client/client.h"
#include "client/client_interface.h"
#include "protocol/commands.pb.h"
#include "session/korean_session.h"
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

DWORD ReadKoreanSetting(const wchar_t* name, DWORD fallback) {
  DWORD value = 0;
  DWORD size = sizeof(value);
  if (::RegGetValueW(HKEY_CURRENT_USER, kMozcRegKey, name, RRF_RT_REG_DWORD,
                     nullptr, &value, &size) != ERROR_SUCCESS) {
    return fallback;
  }
  return value;
}

KoreanLayout ReadKoreanLayout() {
  switch (ReadKoreanSetting(L"KoreanLayout", 0)) {
    case 1:
      return KoreanLayout::kSebeolsik390;
    case 2:
      return KoreanLayout::kSebeolsikFinal;
    default:
      return KoreanLayout::kDubeolsik;
  }
}

KoreanSuggestionOptions ReadKoreanSuggestions() {
  KoreanSuggestionOptions options{
      .completion = ReadKoreanSetting(L"KoreanCompletion", 1) != 0,
      .next_word = ReadKoreanSetting(L"KoreanNextWord", 1) != 0,
      .typo = ReadKoreanSetting(L"KoreanTypo", 0) != 0,
      .number = ReadKoreanSetting(L"KoreanNumber", 1) != 0,
      .date = ReadKoreanSetting(L"KoreanDate", 1) != 0,
      .emoji = ReadKoreanSetting(L"KoreanEmoji", 1) != 0,
      .repair = ReadKoreanSetting(L"KoreanRepair", 1) != 0,
      .spacing = ReadKoreanSetting(L"KoreanSpacing", 1) != 0,
      .learning = ReadKoreanSetting(L"KoreanLearning", 0) != 0,
      .keyboard = ::GetKeyboardType(0) == 0x7
                      ? ko_typo::KeyboardGeometry::kJis
                      : ko_typo::KeyboardGeometry::kAnsi,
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
  static std::atomic<DWORD> applied{0};
  const DWORD generation = ReadKoreanSetting(L"KoreanClearHistory", 0);
  if (applied.load() != generation && KoreanSuggestionModel::ClearHistory()) {
    applied.store(generation);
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
  bool right_alt_toggles_ = true;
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
    state_->korean_state_ =
        std::make_shared<KoreanContextState>(ReadKoreanLayout());
    state_->korean_state_->session.EnableSuggestions(ReadKoreanSuggestions());
    state_->right_alt_toggles_ = ReadKoreanSetting(L"RightAltToggles", 1) != 0;
    state_->right_ctrl_converts_ =
        ReadKoreanSetting(L"RightCtrlConverts", 1) != 0;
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

std::shared_ptr<KoreanContextState> TipPrivateContext::korean_state() const {
  return state_->korean_state_;
}

bool TipPrivateContext::right_alt_toggles() const {
  return state_->right_alt_toggles_;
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
