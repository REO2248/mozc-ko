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

#ifndef MOZC_WIN32_TIP_TIP_EDIT_SESSION_IMPL_H_
#define MOZC_WIN32_TIP_TIP_EDIT_SESSION_IMPL_H_

#include <msctf.h>
#include <wil/com.h>
#include <windows.h>

#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "protocol/commands.pb.h"
#include "session/korean_session.h"
#include "win32/tip/tip_text_service.h"

namespace mozc {
namespace win32 {
namespace tsf {

struct KoreanContextState;
struct KoreanNativeKey;

#ifndef GOOGLE_JAPANESE_INPUT_BUILD
struct KoreanReconversionTarget {
  wil::com_ptr_nothrow<ITfRange> range;
  wil::com_ptr_nothrow<ITfRange> selection;
  uint64_t selection_revision = 0;
  bool valid = true;
};

struct KoreanReconversion {
  std::shared_ptr<KoreanReconversionTarget> target;
  std::wstring original;
  LONG prefix_units = 0;
  LONG suffix_units = 0;
  bool spacing = false;
  bool expanded_caret = false;
  int32_t focus_revision = 0;
  std::weak_ptr<KoreanContextState> state;
  std::vector<std::wstring> replacements;
};
#endif

// A helper function to update the context based on the response from
// mozc_server.
// TODO(yukawa): Use more descriptive class name.
class TipEditSessionImpl {
 public:
  TipEditSessionImpl() = delete;
  TipEditSessionImpl(const TipEditSessionImpl&) = delete;
  TipEditSessionImpl& operator=(const TipEditSessionImpl&) = delete;

  // A high level logic to handle on-composition-terminated event.
  static HRESULT OnCompositionTerminated(TipTextService* text_service,
                                         ITfContext* context,
                                         ITfComposition* composition,
                                         TfEditCookie write_cookie);

  // Does post-edit status checking for composition (if exists). For example,
  // when the composition is canceled by the application, this method sends
  // REVERT message to the server so that the status is kept to be consistent.
  static HRESULT OnEndEdit(TipTextService* text_service, ITfContext* context,
                           TfEditCookie write_cookie,
                           ITfEditRecord* edit_record);

  // A core logic of response handler. This function does
  // - Updates composition string.
  // - Updates candidate strings.
  // - Updates private context including IME On/Off state and input mode.
  // - Invokes UI update. (by calling UpdateUI)
  static HRESULT UpdateContext(TipTextService* text_service,
                               ITfContext* context, TfEditCookie write_cookie,
                               const commands::Output& output);

  static HRESULT ApplyKoreanKey(TipTextService* text_service,
                                ITfContext* context, TfEditCookie cookie,
                                const KoreanNativeKey& work, BOOL* eaten);

  // Legacy CUAS transitory stores discard composition ranges between edit
  // sessions. Korean preedit stays in the session and only committed text is
  // written to such a store.
  static bool UsesCommitOnlyKoreanInput(ITfContext* context);

  // The window currently attached to |context|, or nullptr if unknown. A
  // transitory context can be re-attached to another window without a focus
  // notification.
  static HWND GetAttachedWindow(ITfContext* context);
#ifndef GOOGLE_JAPANESE_INPUT_BUILD
  // Overrides the host process detection used for the Chromium spacing
  // workaround. std::nullopt restores detection from the process name.
  static void SetKoreanSpacingChromiumForTesting(std::optional<bool> chromium);

  // With a result, prepares a host-owned list. Otherwise opens the IME's UI.
  static HRESULT ReconvertKorean(
      TipTextService* service, ITfContext* context, TfEditCookie cookie,
      ITfRange* input, KoreanReconversion* result, bool spacing_key = false,
      const KoreanReconversionTarget* query = nullptr);
  static HRESULT FinalizeKoreanReconversion(TipTextService* service,
                                            ITfContext* context,
                                            TfEditCookie cookie,
                                            const KoreanReconversion& result,
                                            size_t index);
  // Starts spacing candidates from the verified full parent of a transitory
  // extension. |cookie| belongs to |parent_context|, never to the child.
  static HRESULT StartParentSpacingReconversion(
      TipTextService* service, ITfContext* child_context,
      ITfContext* parent_context, TfEditCookie cookie,
      const std::shared_ptr<KoreanContextState>& state);
  // Validates and applies a spacing choice in the parent context. |cookie|
  // belongs to |parent_context|.
  static HRESULT ApplyParentSpacingReconversion(
      TipTextService* service, ITfContext* child_context,
      ITfContext* parent_context, TfEditCookie cookie,
      const std::shared_ptr<KoreanContextState>& state);
  // Validates and applies a commit-only Hanja choice in the parent context.
  // |cookie| belongs to |parent_context|.
  static HRESULT ApplyParentHanjaReplacement(
      TipTextService* service, ITfContext* child_context,
      ITfContext* parent_context, TfEditCookie cookie,
      const std::shared_ptr<KoreanContextState>& state);
#endif
  static bool CanShowKoreanSuggestion(TipTextService* service,
                                      ITfContext* context, TfEditCookie cookie);
  static void RefreshKoreanSuggestions(TipTextService* service,
                                       ITfContext* context,
                                       TfEditCookie cookie);
  static HRESULT EndKoreanComposition(
      TipTextService* text_service, ITfContext* context, TfEditCookie cookie,
      const std::shared_ptr<KoreanContextState>& state);

  // A core logic of UI handler. This function does
  // - Invokes UI update.
  static void UpdateUI(TipTextService* text_service, ITfContext* context,
                       TfEditCookie read_cookie);
};

}  // namespace tsf
}  // namespace win32
}  // namespace mozc

#endif  // MOZC_WIN32_TIP_TIP_EDIT_SESSION_IMPL_H_
