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

#ifndef MOZC_WIN32_TIP_TIP_PRIVATE_CONTEXT_H_
#define MOZC_WIN32_TIP_TIP_PRIVATE_CONTEXT_H_

#include <msctf.h>
#include <wil/com.h>
#include <windows.h>

#include <array>
#include <cstdint>
#include <deque>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "client/client_interface.h"
#include "protocol/commands.pb.h"
#include "protocol/config.pb.h"
#include "session/korean_edit.h"
#include "session/korean_session.h"
#include "win32/base/config_snapshot.h"
#include "win32/base/deleter.h"
#include "win32/base/input_state.h"
#include "win32/base/keyboard.h"
#include "win32/base/surrogate_pair_observer.h"

namespace mozc {
namespace win32 {
namespace tsf {

class TipUiElementManager;
struct KoreanReconversionTarget;

struct KoreanNativeKey {
  enum class Action { kKey, kClose, kSetMode, kModeChanged };
  KoreanSession::Key key{KoreanSession::Key::Kind::kModifier};
  HWND window = nullptr;
  WPARAM wparam = 0;
  LPARAM lparam = 0;
  int32_t focus_revision = 0;
  uint64_t input_revision = 0;
  std::optional<uint64_t> selection_revision;
  uint64_t suggestion_generation = 0;
  uint32_t visible_suggestion_token = 0;
  bool open = false;
  bool forward_composition_enter = false;
  Action action = Action::kKey;
  std::array<BYTE, 256> keyboard{};
  bool keyboard_valid = false;
  KoreanEditAttempts attempts;
  bool consumed = false;
};

struct KoreanContextState {
  explicit KoreanContextState(KoreanLayout layout) : session(layout) {}

  void CancelHanja() {
    session.CancelHanja();
    hanja_range.reset();
    hanja_selection.reset();
    hanja_original.clear();
    hanja_visibility_token = 0;
    hanja_from_host = false;
    hanja_from_composition = false;
    hanja_from_unwritten_preedit = false;
    hanja_committed_units = 0;
    hanja_spacing_from_parent = false;
  }

  bool InvalidateHanjaHistory(bool allowed, const hanja::History* current) {
    if (session.HanjaHistoryIsCurrent(allowed, current)) return false;
    CancelHanja();
    return true;
  }

  void ClearRecentHangul() {
    recent_hangul_range.reset();
    recent_hangul.clear();
  }

  void ClearCommittedPrefix() {
    committed_prefix_range.reset();
    committed_prefix.clear();
    committed_prefix_owned = false;
  }

  void CancelSuggestions() {
    ++suggestion_generation;
    pending_suggestion.reset();
    session.ResetSuggestionContext();
    suggestion_range.reset();
    suggestion_caret.reset();
    suggestion_previous_word.reset();
    suggestion_from_unwritten_preedit = false;
    suggestion_owned_original.clear();
    if (!session.HasHanja()) {
      hanja_visibility_token = 0;
    }
    suggestion_window = nullptr;
  }

  struct PendingSuggestion {
    KoreanSuggestionModel::Query query;
    std::string preedit;
    std::string word;
    uint64_t input_revision;
    int32_t focus_revision;
    wil::com_ptr_nothrow<ITfRange> caret;
  };
  std::optional<PendingSuggestion> pending_suggestion;

  // TSF can receive renderer or composition notifications between testing a
  // key and delivering it.
  struct TestedKey {
    WPARAM wparam;
    LPARAM lparam;
    uint32_t visible_token;
    int32_t focus_revision;
    uint64_t selection_revision;
    bool consume_enter;
    bool forward_composition_enter;
  };
  std::optional<TestedKey> tested_key;

  // Right Alt key-down is not always delivered through ITfKeyEventSink on a
  // 101-key keyboard. Key-up is delivered, so modifier-tap detection tracks
  // whether another key was used while Right Alt was held.
  bool right_alt_used = false;
  bool right_ctrl_used = false;

  // A render receipt grants authority for the current rows and focused row.
  // A hidden or reused renderer window revokes it before processing a key.
  bool CheckSuggestionVisibility(HWND receiver);
  void AcceptRendererReceipt(HWND receiver, WPARAM token, HWND window,
                             int32_t focus_revision);
  bool CancelRendererCandidates(HWND receiver, WPARAM token, HWND window,
                                int32_t focus_revision);

  void ClearPendingParentHanja() {
    pending_parent_hanja_replacement.clear();
    pending_parent_hanja_original.clear();
    pending_parent_hanja_context.reset();
    pending_parent_hanja_write = false;
  }

  void ClearPendingParentSpacing() {
    pending_parent_spacing_replacement.clear();
    pending_parent_spacing_original.clear();
    pending_parent_spacing_range.reset();
    pending_parent_spacing_selection.reset();
    pending_parent_spacing_context.reset();
    pending_parent_spacing_write = false;
    parent_spacing_probe_pending = false;
  }

  void AbandonEdit() {
    ClearPendingParentHanja();
    ClearPendingParentSpacing();
    CancelHanja();
    CancelSuggestions();
    ClearRecentHangul();
    ClearCommittedPrefix();
    edit.reset();
    preedit_start.reset();
    deferred_no_space.reset();
    pending_caret.reset();
    last_caret.reset();
    session.Reset();
    held_window = nullptr;
    // Keep the identity only for a later EndComposition. Its visible text
    // belongs to the host and must never be replaced by a new syllable.
    abandoned = !!composition;
    close = {};
  }

  // A commit-only word exists only in |session| until its boundary. If the
  // boundary write could not run, dropping that session would erase text the
  // host never received. Keep the word and the owned prefix record; conversion
  // is still protected by the normal caret and scope validation.
  void AbandonFailedHeldEdit() {
    ClearPendingParentHanja();
    ClearPendingParentSpacing();
    CancelHanja();
    CancelSuggestions();
    edit.reset();
    preedit_start.reset();
    deferred_no_space.reset();
    pending_caret.reset();
    close = {};
  }

  KoreanSession session;
  // Window attached to the context when the commit-only path last held a
  // preedit inside the session. A transitory context is re-attached to another
  // control without a focus event, so this is how the held preedit is known to
  // belong to a control that is no longer the target.
  HWND held_window = nullptr;
  wil::com_ptr_nothrow<ITfRange> suggestion_range;
  wil::com_ptr_nothrow<ITfRange> suggestion_caret;
  bool suggestion_from_unwritten_preedit = false;
  std::string suggestion_owned_original;
  wil::com_ptr_nothrow<ITfRange> suggestion_previous_word;
  HWND suggestion_window = nullptr;
  uint64_t suggestion_generation = 0;
  int32_t suggestion_focus_revision = 0;
  wil::com_ptr_nothrow<ITfRange> hanja_range;
  wil::com_ptr_nothrow<ITfRange> hanja_selection;
  std::wstring hanja_original;
  uint32_t hanja_visibility_token = 0;
  int32_t hanja_focus_revision = 0;
  bool hanja_from_host = false;
  bool hanja_from_composition = false;
  // The conversion target exists only inside |session| and the TIP-owned
  // committed prefix. It has not been written to a legacy transitory store.
  bool hanja_from_unwritten_preedit = false;
  // UTF-16 units of |hanja_original| already written to a commit-only store.
  size_t hanja_committed_units = 0;
  // A spacing target owned by the transitory-extension parent context. The
  // child cookie must never be used with these ranges; a separate parent edit
  // session validates and writes them. The probe stores the target here rather
  // than in |hanja_range| so no child-context path can touch a parent range.
  bool hanja_spacing_from_parent = false;
  std::wstring pending_parent_spacing_replacement;
  std::wstring pending_parent_spacing_original;
  wil::com_ptr_nothrow<ITfRange> pending_parent_spacing_range;
  wil::com_ptr_nothrow<ITfRange> pending_parent_spacing_selection;
  // The parent context that owns the pending range. The write is suppressed
  // if the child no longer resolves to this exact context.
  wil::com_ptr_nothrow<ITfContext> pending_parent_spacing_context;
  int32_t pending_parent_spacing_focus_revision = 0;
  bool pending_parent_spacing_write = false;
  // A commit-only Hanja choice whose already-written prefix must be replaced
  // through the verified transitory-extension parent. The logical target also
  // includes held preedit, but the parent store physically contains only the
  // first |pending_parent_hanja_units| UTF-16 units of the logical original.
  std::wstring pending_parent_hanja_replacement;
  std::wstring pending_parent_hanja_original;
  wil::com_ptr_nothrow<ITfContext> pending_parent_hanja_context;
  LONG pending_parent_hanja_units = 0;
  int32_t pending_parent_hanja_focus_revision = 0;
  uint64_t pending_parent_hanja_input_revision = 0;
  std::optional<uint64_t> pending_parent_hanja_selection_revision;
  bool pending_parent_hanja_write = false;
  bool parent_spacing_probe_pending = false;
  int32_t parent_spacing_focus_revision = 0;
  uint64_t parent_spacing_input_revision = 0;
  std::optional<uint64_t> parent_spacing_selection_revision;
  std::vector<std::weak_ptr<KoreanReconversionTarget>> reconversion_targets;
  wil::com_ptr_nothrow<ITfRange> recent_hangul_range;
  std::wstring recent_hangul;
  wil::com_ptr_nothrow<ITfRange> committed_prefix_range;
  std::wstring committed_prefix;
  // True when the text is TIP-owned history rather than read-verified store
  // contents. Legacy self-write notifications can arrive after the write lock,
  // so they must not revoke this provenance as if they were external edits.
  bool committed_prefix_owned = false;
  wil::com_ptr_nothrow<ITfComposition> composition;
  wil::com_ptr_nothrow<ITfComposition> ended_during_start;
  wil::com_ptr_nothrow<ITfRange> preedit_start;
  // The host refused to reopen a composition after a partial commit. The
  // remaining text belongs to the session until this caret can be composed.
  wil::com_ptr_nothrow<ITfRange> deferred_no_space;
  wil::com_ptr_nothrow<ITfRange> last_caret;
  wil::com_ptr_nothrow<ITfRange> pending_caret;
  std::shared_ptr<KoreanEdit> edit;
  std::deque<KoreanNativeKey> keys;
  uint64_t revision = 0;
  uint64_t input_revision = 0;
  uint64_t selection_revision = 0;
  bool editing = false;
  bool starting = false;
  bool ending = false;
  KoreanCloseRequest close;
  bool key_requested = false;
  bool replay_pending = false;
  bool retired = false;
  bool changing_mode = false;
  bool abandoned = false;
};

class TipPrivateContext {
 public:
  TipPrivateContext();
  TipPrivateContext(const TipPrivateContext&) = delete;
  TipPrivateContext& operator=(const TipPrivateContext&) = delete;
  // TODO(yuryu): InternalState is incomplete. Embed it into TipPrivateContext.
  ~TipPrivateContext();

  void EnsureInitialized();
  bool RefreshKoreanConfig(const config::KoreanConfig& settings);
  bool SetKoreanCustomLayout(
      std::shared_ptr<const hangul::CompiledLayout> layout);
  void ApplyKoreanInputSettings();
  bool KoreanSuggestionSettingsCurrent() const;
  static bool ClearKoreanHistoryIfRequested();
  client::ClientInterface* GetClient();
  SurrogatePairObserver* GetSurrogatePairObserver();
  TipUiElementManager* GetUiElementManager();
  VKBackBasedDeleter* GetDeleter();

  std::shared_ptr<KoreanContextState> korean_state() const;
  bool right_alt_toggles() const;
  bool hangul_key_toggles() const;
  bool shift_space_toggles() const;
  bool right_ctrl_toggles() const;
  config::KoreanConfig::NoSpaceKeys no_space_keys() const;
  config::KoreanConfig::NoSpaceToggle no_space_toggle() const;
  config::KoreanConfig::RespaceKey respace_key() const;
  bool right_ctrl_converts() const;

  const commands::Output& last_output() const;
  commands::Output* mutable_last_output();
  const VirtualKey& last_down_key() const;
  VirtualKey* mutable_last_down_key();
  const InputBehavior& input_behavior() const;
  InputBehavior* mutable_input_behavior();

 private:
  void ApplyKoreanSuggestionSettings();
  class InternalState;
  std::unique_ptr<InternalState> state_;
};

}  // namespace tsf
}  // namespace win32
}  // namespace mozc

#endif  // MOZC_WIN32_TIP_TIP_PRIVATE_CONTEXT_H_
