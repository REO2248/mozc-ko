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

#include "win32/tip/tip_reconvert_function.h"

#include <ctffunc.h>
#include <msctf.h>
#include <textstor.h>
#include <wil/com.h>
#include <windows.h>

#include <cstddef>
#include <memory>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/base/nullability.h"
#include "base/win32/com.h"
#include "win32/tip/tip_candidate_list.h"
#include "win32/tip/tip_edit_session.h"
#include "win32/tip/tip_edit_session_impl.h"
#include "win32/tip/tip_query_provider.h"
#include "win32/tip/tip_thread_context.h"

namespace mozc {
namespace win32 {
namespace tsf {
namespace {

#ifdef GOOGLE_JAPANESE_INPUT_BUILD
constexpr std::wstring_view kReconvertFunctionDisplayName =
    L"Google Japanese Input: Reconversion Function";
#else   // GOOGLE_JAPANESE_INPUT_BUILD
constexpr std::wstring_view kReconvertFunctionDisplayName =
    L"mozc-ko: Korean Reconversion";

template <typename Callback>
class ReconversionEditSession : public TipComImplements<ITfEditSession> {
 public:
  explicit ReconversionEditSession(Callback callback)
      : callback_(std::move(callback)) {}

  STDMETHODIMP DoEditSession(TfEditCookie cookie) override {
    return callback_(cookie);
  }

 private:
  Callback callback_;
};

template <typename Callback>
HRESULT RequestReconversionEdit(TipTextService* service, ITfContext* context,
                                DWORD flags, Callback callback) {
  auto edit =
      MakeComPtr<ReconversionEditSession<Callback> >(std::move(callback));
  HRESULT session_result = E_FAIL;
  const HRESULT request = context->RequestEditSession(
      service->GetClientID(), edit.get(), flags, &session_result);
  return FAILED(request) ? request : session_result;
}

HRESULT ReconvertKorean(TipTextService* service, ITfRange* range,
                        KoreanReconversion* result,
                        const KoreanReconversionTarget* query = nullptr) {
  wil::com_ptr_nothrow<ITfContext> context;
  if (FAILED(range->GetContext(&context)) || !context) return E_FAIL;
  return RequestReconversionEdit(
      service, context.get(), TF_ES_SYNC | TF_ES_READ,
      [&](TfEditCookie cookie) {
        return TipEditSessionImpl::ReconvertKorean(service, context.get(),
                                                   cookie, range, result,
                                                   /*spacing_key=*/false,
                                                   query);
      });
}
#endif  // GOOGLE_JAPANESE_INPUT_BUILD

}  // namespace

STDMETHODIMP TipReconvertFunction::GetDisplayName(BSTR* absl_nullable name) {
  return SaveToOutParam(MakeUniqueBSTR(kReconvertFunctionDisplayName), name);
}

STDMETHODIMP TipReconvertFunction::QueryRange(
    ITfRange* absl_nullable range, ITfRange** absl_nullable new_range,
    BOOL* absl_nullable opt_convertible) {
  if (range == nullptr) {
    return E_INVALIDARG;
  }
#ifdef GOOGLE_JAPANESE_INPUT_BUILD
  if (new_range == nullptr) {
    return E_INVALIDARG;
  }
#endif
  if (new_range) *new_range = nullptr;
  SaveToOptionalOutParam(FALSE, opt_convertible);

#ifndef GOOGLE_JAPANESE_INPUT_BUILD
  KoreanReconversion result;
  const HRESULT hr = ReconvertKorean(text_service_.get(), range, &result);
  if (FAILED(hr)) return hr;
  if (hr == S_OK) {
    if (new_range) {
      result.target->range.copy_to(new_range);
      if (result.expanded_caret && result.target->selection) {
        expanded_query_ = result.target;
      } else {
        expanded_query_.reset();
      }
    }
    SaveToOptionalOutParam(TRUE, opt_convertible);
  }
  return S_OK;
#else
  wil::com_ptr_nothrow<ITfContext> context;
  if (FAILED(range->GetContext(&context))) {
    return E_FAIL;
  }

  std::wstring selected_text;
  bool is_composing = false;
  if (!TipEditSession::GetTextSync(text_service_.get(), range, &selected_text,
                                   &is_composing)) {
    return E_FAIL;
  }

  if (is_composing) {
    // on-going composition is found.
    SaveToOptionalOutParam(FALSE, opt_convertible);
    return S_OK;
  }

  if (selected_text.find(static_cast<wchar_t>(TS_CHAR_EMBEDDED)) !=
      std::wstring::npos) {
    // embedded object is found.
    SaveToOptionalOutParam(FALSE, opt_convertible);
    return S_OK;
  }

  if (FAILED(range->Clone(new_range))) {
    return E_FAIL;
  }
  SaveToOptionalOutParam(TRUE, opt_convertible);
  return S_OK;
#endif
}

STDMETHODIMP
TipReconvertFunction::GetReconversion(
    ITfRange* absl_nullable range,
    ITfCandidateList** absl_nullable candidate_list) {
  if (candidate_list == nullptr) {
    return E_INVALIDARG;
  }
  *candidate_list = nullptr;
  if (range == nullptr) return E_INVALIDARG;
#ifndef GOOGLE_JAPANESE_INPUT_BUILD
  KoreanReconversion result;
  const auto query = expanded_query_;
  const HRESULT hr =
      ReconvertKorean(text_service_.get(), range, &result, query.get());
  if (hr != S_OK) return FAILED(hr) ? hr : E_FAIL;
  std::vector<std::wstring> candidates;
  candidates.reserve(result.replacements.size());
  for (const auto& replacement : result.replacements) {
    candidates.push_back(
        result.original.substr(0, result.prefix_units) + replacement +
        result.original.substr(result.original.size() - result.suffix_units));
  }
  TipCandidateOnFinalize finalize =
      [service = text_service_, result = std::move(result)](
          size_t index, std::wstring_view) mutable {
        wil::com_ptr_nothrow<ITfContext> context;
        if (FAILED(result.target->range->GetContext(&context)) || !context) {
          return;
        }
        RequestReconversionEdit(
            service.get(), context.get(), TF_ES_ASYNCDONTCARE | TF_ES_READWRITE,
            [service, context, result = std::move(result),
             index](TfEditCookie cookie) {
              return TipEditSessionImpl::FinalizeKoreanReconversion(
                  service.get(), context.get(), cookie, result, index);
            });
      };
  return SaveToOutParam(
      MakeComPtr<TipCandidateList>(std::move(candidates), std::move(finalize)),
      candidate_list);
#else
  std::unique_ptr<TipQueryProvider> provider(TipQueryProvider::Create());
  if (!provider) {
    return E_FAIL;
  }
  std::wstring query;
  if (!TipEditSession::GetTextSync(text_service_.get(), range, &query,
                                   nullptr)) {
    return E_FAIL;
  }
  std::vector<std::wstring> candidates;
  if (!provider->Query(query, TipQueryProvider::kReconversion, &candidates)) {
    return E_FAIL;
  }
  return SaveToOutParam(MakeComPtr<TipCandidateList>(
                            std::move(candidates), OnCandidateFinalize(range)),
                        candidate_list);
#endif
}

#ifdef GOOGLE_JAPANESE_INPUT_BUILD
TipCandidateOnFinalize TipReconvertFunction::OnCandidateFinalize(
    wil::com_ptr_nothrow<ITfRange> range) const {
  return [service = text_service_, range = std::move(range)](
             size_t, std::wstring_view candidate) {
    TipEditSession::SetTextAsync(service.get(), candidate, range.get());
  };
}
#endif

STDMETHODIMP TipReconvertFunction::Reconvert(ITfRange* absl_nullable range) {
  if (range == nullptr) {
    return E_INVALIDARG;
  }

#ifndef GOOGLE_JAPANESE_INPUT_BUILD
  wil::com_ptr_nothrow<ITfContext> context;
  if (FAILED(range->GetContext(&context)) || !context) return E_FAIL;
  const auto* thread = text_service_->GetThreadContext();
  if (!thread) return E_FAIL;
  const auto focus_revision = thread->GetFocusRevision();
  wil::com_ptr_nothrow<ITfRange> target;
  const HRESULT cloned = range->Clone(&target);
  if (FAILED(cloned) || !target) return FAILED(cloned) ? cloned : E_FAIL;
  const auto show =
      [service = text_service_, context, target = std::move(target),
       focus_revision](TfEditCookie cookie) {
        const auto* current = service->GetThreadContext();
        if (!current || current->GetFocusRevision() != focus_revision) {
          return S_FALSE;
        }
        return TipEditSessionImpl::ReconvertKorean(
            service.get(), context.get(), cookie, target.get(), nullptr);
      };
  HRESULT hr = RequestReconversionEdit(text_service_.get(), context.get(),
                                       TF_ES_SYNC | TF_ES_READ, show);
  if (hr == TF_E_SYNCHRONOUS || hr == TS_E_SYNCHRONOUS) {
    hr = RequestReconversionEdit(text_service_.get(), context.get(),
                                 TF_ES_ASYNC | TF_ES_READ, show);
  }
  if (hr != S_OK && hr != TF_S_ASYNC) return FAILED(hr) ? hr : E_FAIL;
#else
  if (!TipEditSession::ReconvertFromApplicationSync(text_service_.get(),
                                                    range)) {
    return E_FAIL;
  }
#endif
  return S_OK;
}

}  // namespace tsf
}  // namespace win32
}  // namespace mozc
