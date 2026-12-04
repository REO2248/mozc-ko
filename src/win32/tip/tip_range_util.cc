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

#include "win32/tip/tip_range_util.h"

#include <inputscope.h>
#include <msctf.h>
#include <wil/com.h>
#include <wil/resource.h>
#include <windows.h>

#include <cstddef>
#include <iterator>
#include <limits>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include "base/win32/com.h"

namespace mozc {
namespace win32 {
namespace tsf {
namespace {

// GUID_PROP_INPUTSCOPE
constexpr GUID kGuidPropInputscope = {
    0x1713dd5a,
    0x68e7,
    0x4a5b,
    {0x9a, 0xf6, 0x59, 0x2a, 0x59, 0x5c, 0x77, 0x8d}};

// TSATTRID_Text_VerticalWriting
constexpr GUID kGuidAttrIdTextVerticalWriting = {
    0x6bba8195,
    0x046f,
    0x4ea9,
    {0xb3, 0x11, 0x97, 0xfd, 0x66, 0xc4, 0x27, 0x4b}};

HRESULT GetReadOnlyAppProperty(ITfRange* range, TfEditCookie read_cookie,
                               const GUID& guid, VARIANT* variant_addr) {
  HRESULT result = S_OK;
  wil::com_ptr_nothrow<ITfContext> context;
  result = range->GetContext(&context);
  if (FAILED(result)) {
    return result;
  }

  wil::com_ptr_nothrow<ITfReadOnlyProperty> readonly_property;
  result = context->GetAppProperty(guid, &readonly_property);
  if (FAILED(result)) {
    return result;
  }
  if (!readonly_property) {
    return S_FALSE;
  }

  result = readonly_property->GetValue(read_cookie, range, variant_addr);
  if (FAILED(result)) {
    return result;
  }
  return S_OK;
}

HRESULT ReadInputScopes(const VARIANT& variant,
                        std::vector<InputScope>* scopes) {
  if (variant.vt == VT_EMPTY) {
    return S_OK;
  }
  if (variant.vt != VT_UNKNOWN) {
    return E_UNEXPECTED;
  }
  auto input_scope = ComQuery<ITfInputScope>(variant.punkVal);
  if (!input_scope) {
    return E_NOINTERFACE;
  }
  InputScope* buffer = nullptr;
  UINT size = 0;
  const HRESULT hr = input_scope->GetInputScopes(&buffer, &size);
  if (SUCCEEDED(hr) && size != 0) {
    scopes->assign(buffer, buffer + size);
  }
  ::CoTaskMemFree(buffer);
  return hr;
}

HRESULT VerifyExplicitInputScopes(ITfReadOnlyProperty* property,
                                  ITfRange* range, TfEditCookie cookie,
                                  LONG max_units,
                                  std::vector<InputScope>* scopes) {
  wil::unique_variant value;
  if (property->GetValue(cookie, range, value.addressof()) != S_OK) {
    return E_FAIL;
  }
  if (value.vt != VT_EMPTY &&
      (FAILED(ReadInputScopes(value, scopes)) || scopes->empty())) {
    return E_FAIL;
  }
  // GetValue on the full range can reflect only its first position. Verify
  // each unit by moving anchors, including in stores that have no ACP ranges.
  wil::com_ptr_nothrow<ITfRange> part;
  if (FAILED(range->Clone(&part)) ||
      FAILED(part->Collapse(cookie, TF_ANCHOR_START))) {
    return E_FAIL;
  }
  const TF_HALTCOND halt{range, TF_ANCHOR_END, 0};
  std::vector<InputScope> unit_scopes;
  for (LONG offset = 0; offset < max_units; ++offset) {
    LONG shifted = 0;
    LONG comparison = 0;
    unit_scopes.clear();
    if (FAILED(part->ShiftEnd(cookie, 1, &shifted, &halt)) || shifted != 1 ||
        FAILED(part->CompareEnd(cookie, range, TF_ANCHOR_END, &comparison)) ||
        comparison > 0 ||
        property->GetValue(cookie, part.get(), value.reset_and_addressof()) !=
            S_OK) {
      return E_FAIL;
    }
    unit_scopes.clear();
    if (value.vt != VT_EMPTY &&
        FAILED(ReadInputScopes(value, &unit_scopes))) {
      return E_FAIL;
    }
    if (unit_scopes != *scopes) {
      return E_FAIL;
    }
    if (comparison == 0) return S_OK;
    if (FAILED(part->Collapse(cookie, TF_ANCHOR_END))) return E_FAIL;
  }
  return E_FAIL;
}

// Collect every scope reported anywhere in |range| without requiring the
// range to be uniform. S_FALSE means the store exposes no scope information at
// all, which callers treat as an unscoped range. E_FAIL means the inspection
// found a scope transition whose values cannot be verified, so a restricted
// run may be present.
HRESULT CollectExplicitInputScopes(ITfReadOnlyProperty* property,
                                   ITfRange* range, TfEditCookie cookie,
                                   LONG max_units,
                                   std::vector<InputScope>* scopes) {
  BOOL empty = FALSE;
  if (FAILED(range->IsEmpty(cookie, &empty))) return S_FALSE;
  if (empty) {
    wil::unique_variant value;
    if (FAILED(property->GetValue(cookie, range, value.addressof()))) {
      return S_FALSE;
    }
    if (value.vt == VT_EMPTY) return S_FALSE;
    std::vector<InputScope> direct_scopes;
    if (FAILED(ReadInputScopes(value, &direct_scopes))) return S_FALSE;
    if (direct_scopes.empty()) return S_FALSE;
    scopes->insert(scopes->end(), direct_scopes.begin(), direct_scopes.end());
    return S_OK;
  }
  // GetValue on a nonempty range can reflect only its first position, so walk
  // the bounded range and collect every reported value.
  wil::com_ptr_nothrow<ITfRange> part;
  if (FAILED(range->Clone(&part)) ||
      FAILED(part->Collapse(cookie, TF_ANCHOR_START))) {
    return S_FALSE;
  }
  const TF_HALTCOND halt{range, TF_ANCHOR_END, 0};
  bool any_value = false;
  for (LONG offset = 0; offset < max_units; ++offset) {
    LONG shifted = 0;
    LONG comparison = 0;
    wil::unique_variant value;
    if (FAILED(part->ShiftEnd(cookie, 1, &shifted, &halt)) || shifted != 1 ||
        FAILED(part->CompareEnd(cookie, range, TF_ANCHOR_END, &comparison)) ||
        comparison > 0) {
      return any_value ? E_FAIL : S_FALSE;
    }
    if (FAILED(property->GetValue(cookie, part.get(), value.addressof()))) {
      return any_value ? E_FAIL : S_FALSE;
    }
    std::vector<InputScope> unit_scopes;
    if (value.vt != VT_EMPTY && FAILED(ReadInputScopes(value, &unit_scopes))) {
      return any_value ? E_FAIL : S_FALSE;
    }
    if (!unit_scopes.empty()) {
      any_value = true;
      scopes->insert(scopes->end(), unit_scopes.begin(), unit_scopes.end());
    }
    if (comparison == 0) return any_value ? S_OK : S_FALSE;
    if (FAILED(part->Collapse(cookie, TF_ANCHOR_END))) {
      return any_value ? E_FAIL : S_FALSE;
    }
  }
  return any_value ? E_FAIL : S_FALSE;
}

}  // namespace

HRESULT TipRangeUtil::SetSelection(ITfContext* context,
                                   TfEditCookie edit_cookie, ITfRange* range,
                                   TfActiveSelEnd active_sel_end) {
  if (context == nullptr) {
    return E_INVALIDARG;
  }
  TF_SELECTION selections[1] = {};
  selections[0].range = range;
  selections[0].style.ase = active_sel_end;
  selections[0].style.fInterimChar = FALSE;
  return context->SetSelection(edit_cookie, std::size(selections), selections);
}

HRESULT TipRangeUtil::GetDefaultSelection(ITfContext* context,
                                          TfEditCookie edit_cookie,
                                          ITfRange** range,
                                          TfActiveSelEnd* active_sel_end) {
  if (context == nullptr) {
    return E_INVALIDARG;
  }
  TF_SELECTION selections[1] = {};
  ULONG fetched = 0;
  const HRESULT result =
      context->GetSelection(edit_cookie, TF_DEFAULT_SELECTION,
                            std::size(selections), selections, &fetched);
  if (FAILED(result)) {
    return result;
  }
  if (fetched != 1 || !selections[0].range) {
    return E_FAIL;
  }
  if (range != nullptr) {
    *range = selections[0].range;
  } else {
    selections[0].range->Release();
  }
  if (active_sel_end != nullptr) {
    *active_sel_end = selections[0].style.ase;
  }

  return S_OK;
}

HRESULT TipRangeUtil::GetText(ITfRange* range, TfEditCookie edit_cookie,
                              std::wstring* text) {
  if (range == nullptr) {
    return E_INVALIDARG;
  }
  if (text == nullptr) {
    return E_INVALIDARG;
  }
  text->clear();

  // Create a clone of |range| so that we can move the start position while
  // reading the text via ITfRange::GetText with TF_TF_MOVESTART flag.
  wil::com_ptr_nothrow<ITfRange> range_view;
  if (FAILED(range->Clone(&range_view))) {
    return E_FAIL;
  }

  // Use a buffer on stack for shorter size case.
  {
    wchar_t buffer[64];
    ULONG fetched = 0;
    const HRESULT result = range_view->GetText(
        edit_cookie, TF_TF_MOVESTART, buffer, std::size(buffer), &fetched);
    if (FAILED(result)) {
      return result;
    }
    if (fetched > std::size(buffer)) {
      return E_UNEXPECTED;
    }
    text->append(buffer, fetched);
    if (fetched < std::size(buffer)) {
      return S_OK;
    }
  }

  // Use a buffer on heap for longer size case.
  {
    constexpr size_t kBufferSize = 1024;
    auto buffer = std::make_unique<wchar_t[]>(kBufferSize);
    while (true) {
      ULONG fetched = 0;
      const HRESULT result = range_view->GetText(
          edit_cookie, TF_TF_MOVESTART, buffer.get(), kBufferSize, &fetched);
      if (FAILED(result)) {
        return result;
      }
      if (fetched > kBufferSize) {
        return E_UNEXPECTED;
      }
      text->append(buffer.get(), fetched);
      if (fetched < kBufferSize) {
        break;
      }
    }
  }
  return S_OK;
}

HRESULT TipRangeUtil::GetInputScopes(ITfRange* range, TfEditCookie read_cookie,
                                     std::vector<InputScope>* input_scopes) {
  if (input_scopes == nullptr) {
    return E_FAIL;
  }
  input_scopes->clear();

  wil::unique_variant variant;
  HRESULT result = GetReadOnlyAppProperty(
      range, read_cookie, kGuidPropInputscope, variant.reset_and_addressof());
  if (FAILED(result)) {
    return result;
  }
  return variant.vt == VT_UNKNOWN ? ReadInputScopes(variant, input_scopes)
                                  : S_OK;
}

HRESULT TipRangeUtil::GetUniformInputScopes(
    ITfRange* range, TfEditCookie cookie,
    std::vector<InputScope>* input_scopes) {
  input_scopes->clear();
  wil::com_ptr_nothrow<ITfContext> context;
  wil::com_ptr_nothrow<ITfReadOnlyProperty> property;
  if (!range || FAILED(range->GetContext(&context)) || !context ||
      FAILED(context->GetAppProperty(kGuidPropInputscope, &property))) {
    return E_FAIL;
  }
  return GetUniformInputScopes(property.get(), range, cookie, input_scopes);
}

HRESULT TipRangeUtil::GetUniformInputScopes(
    ITfReadOnlyProperty* property, ITfRange* range, TfEditCookie cookie,
    std::vector<InputScope>* input_scopes) {
  input_scopes->clear();
  if (!property) {
    return S_OK;
  }
  wil::unique_variant value;
  const HRESULT hr = property->GetValue(cookie, range, value.addressof());
  if (hr == S_OK && value.vt != VT_EMPTY) {
    return ReadInputScopes(value, input_scopes);
  }
  if (FAILED(hr)) {
    return hr;
  }

  // GetValue uses VT_EMPTY for both absent and mixed properties. Only an
  // enumeration with no nonempty value can establish an unscoped range.
  wil::com_ptr_nothrow<IEnumTfRanges> ranges;
  if (FAILED(property->EnumRanges(cookie, &ranges, range)) || !ranges) {
    return E_FAIL;
  }
  for (;;) {
    ULONG fetched = 0;
    wil::com_ptr_nothrow<ITfRange> part;
    const HRESULT next = ranges->Next(1, &part, &fetched);
    if (next == S_FALSE && fetched == 0) {
      return S_OK;
    }
    if (next != S_OK || fetched != 1 || !part ||
        FAILED(property->GetValue(cookie, part.get(),
                                  value.reset_and_addressof())) ||
        value.vt != VT_EMPTY) {
      return E_FAIL;
    }
  }
}

HRESULT TipRangeUtil::VerifySelectionInputScopes(
    ITfRange* range, TfEditCookie cookie, std::vector<InputScope>* input_scopes,
    bool require_single_run, LONG max_fallback_units) {
  input_scopes->clear();
  wil::com_ptr_nothrow<ITfContext> context;
  wil::com_ptr_nothrow<ITfReadOnlyProperty> property;
  if (!range || FAILED(range->GetContext(&context)) || !context ||
      FAILED(context->GetAppProperty(kGuidPropInputscope, &property)) ||
      !property) {
    return E_FAIL;
  }
  return VerifySelectionInputScopes(property.get(), range, cookie, input_scopes,
                                    require_single_run, max_fallback_units);
}

HRESULT TipRangeUtil::VerifySelectionInputScopes(
    ITfReadOnlyProperty* property, ITfRange* range, TfEditCookie cookie,
    std::vector<InputScope>* input_scopes, bool require_single_run,
    LONG max_fallback_units) {
  input_scopes->clear();
  wil::com_ptr_nothrow<IEnumTfRanges> ranges;
  const HRESULT enumerated = property->EnumRanges(cookie, &ranges, range);
  // Some TSF builds report E_OUTOFMEMORY when an ACP store cannot enumerate
  // attribute transitions. The fallback still requires explicit unit scopes.
  if (max_fallback_units > 0 &&
      (enumerated == E_FAIL || enumerated == E_NOTIMPL ||
       enumerated == E_OUTOFMEMORY)) {
    return VerifyExplicitInputScopes(property, range, cookie,
                                     max_fallback_units, input_scopes);
  }
  if (FAILED(enumerated) || !ranges) {
    return E_FAIL;
  }
  wil::com_ptr_nothrow<ITfRange> previous;
  for (;;) {
    wil::com_ptr_nothrow<ITfRange> part;
    ULONG fetched = 0;
    const HRESULT next = ranges->Next(1, &part, &fetched);
    LONG comparison = 0;
    if (next == S_FALSE && fetched == 0) {
      if (!previous) {
        // Stores without input-scope attributes enumerate no ranges. Treat
        // the uniformly absent property as an empty scope list.
        wil::unique_variant direct;
        if (FAILED(property->GetValue(cookie, range, direct.addressof()))) {
          return E_FAIL;
        }
        if (direct.vt != VT_EMPTY &&
            FAILED(ReadInputScopes(direct, input_scopes))) {
          return E_FAIL;
        }
        return S_OK;
      }
      return SUCCEEDED(previous->CompareEnd(
                 cookie, range, TF_ANCHOR_END, &comparison)) &&
                     comparison == 0
                 ? S_OK
                 : E_FAIL;
    }
    BOOL empty = FALSE;
    wil::unique_variant value;
    if (next != S_OK || fetched != 1 || !part ||
        (require_single_run && previous) ||
        FAILED(part->IsEmpty(cookie, &empty)) || empty ||
        FAILED(part->CompareStart(cookie, previous ? previous.get() : range,
                                  previous ? TF_ANCHOR_END : TF_ANCHOR_START,
                                  &comparison)) ||
        comparison != 0 ||
        FAILED(property->GetValue(cookie, part.get(), value.addressof()))) {
      return E_FAIL;
    }
    std::vector<InputScope> scopes;
    if (value.vt != VT_EMPTY && FAILED(ReadInputScopes(value, &scopes))) {
      return E_FAIL;
    }
    if (!previous) {
      *input_scopes = std::move(scopes);
    } else if (*input_scopes != scopes) {
      return E_FAIL;
    }
    previous = std::move(part);
  }
}

HRESULT TipRangeUtil::CollectInputScopes(
    ITfRange* range, TfEditCookie cookie, LONG max_units,
    std::vector<InputScope>* input_scopes) {
  input_scopes->clear();
  wil::com_ptr_nothrow<ITfContext> context;
  wil::com_ptr_nothrow<ITfReadOnlyProperty> property;
  if (!range || FAILED(range->GetContext(&context)) || !context ||
      FAILED(context->GetAppProperty(kGuidPropInputscope, &property)) ||
      !property) {
    // No input-scope property: nothing is restricted.
    return S_FALSE;
  }
  wil::com_ptr_nothrow<IEnumTfRanges> ranges;
  const HRESULT enumerated = property->EnumRanges(cookie, &ranges, range);
  if (SUCCEEDED(enumerated) && ranges) {
    size_t runs = 0;
    bool any_value = false;
    bool any_missing = false;
    for (;;) {
      wil::com_ptr_nothrow<ITfRange> part;
      ULONG fetched = 0;
      const HRESULT next = ranges->Next(1, &part, &fetched);
      if (next == S_FALSE && fetched == 0) break;
      if (next != S_OK || fetched != 1 || !part) {
        return any_value ? E_FAIL : S_FALSE;
      }
      ++runs;
      wil::unique_variant value;
      if (FAILED(property->GetValue(cookie, part.get(), value.addressof()))) {
        return any_value ? E_FAIL : S_FALSE;
      }
      if (value.vt == VT_EMPTY) {
        any_missing = true;
        continue;
      }
      std::vector<InputScope> part_scopes;
      if (FAILED(ReadInputScopes(value, &part_scopes))) {
        return any_value ? E_FAIL : S_FALSE;
      }
      if (part_scopes.empty()) {
        any_missing = true;
        continue;
      }
      any_value = true;
      input_scopes->insert(input_scopes->end(), part_scopes.begin(),
                           part_scopes.end());
    }
    // A transition whose values are unavailable could hide a restricted
    // scope, so it cannot be treated as an unknown (unscoped) store.
    if (runs > 1 && any_missing) return E_FAIL;
    if (!any_value) return S_FALSE;
    return S_OK;
  }
  if (max_units <= 0) return S_FALSE;
  return CollectExplicitInputScopes(property.get(), range, cookie, max_units,
                                    input_scopes);
}

bool TipRangeUtil::IsCaretAtRangeEnd(ITfRange* selection, ITfRange* range,
                                     TfEditCookie cookie) {
  LONG start = 0;
  LONG end = 0;
  return selection && range &&
         SUCCEEDED(
             selection->CompareStart(cookie, range, TF_ANCHOR_END, &start)) &&
         SUCCEEDED(selection->CompareEnd(cookie, range, TF_ANCHOR_END, &end)) &&
         start == 0 && end == 0;
}

bool TipRangeUtil::ExtendToAdjacentPrefix(ITfRange* range, ITfRange* prefix,
                                          TfEditCookie cookie) {
  LONG gap = 0;
  return range && prefix &&
         SUCCEEDED(prefix->CompareEnd(cookie, range, TF_ANCHOR_START, &gap)) &&
         gap == 0 &&
         SUCCEEDED(range->ShiftStartToRange(cookie, prefix, TF_ANCHOR_START));
}

// Even a replacement with identical characters invalidates these anchors.
bool TipRangeUtil::EditTouchesRange(ITfEditRecord* record, TfEditCookie cookie,
                                    ITfRange* target) {
  wil::com_ptr_nothrow<IEnumTfRanges> updates;
  if (FAILED(record->GetTextAndPropertyUpdates(TF_GTP_INCL_TEXT, nullptr, 0,
                                               &updates)) ||
      !updates) {
    return true;
  }
  for (;;) {
    wil::com_ptr_nothrow<ITfRange> changed;
    ULONG fetched = 0;
    const HRESULT next = updates->Next(1, &changed, &fetched);
    if (next == S_FALSE && fetched == 0) {
      return false;
    }
    if (next != S_OK || fetched != 1 || !changed ||
        RangesTouch(changed.get(), target, cookie)) {
      return true;
    }
  }
}

std::optional<std::vector<wil::com_ptr_nothrow<ITfRange>>>
TipRangeUtil::GetTextUpdates(ITfEditRecord* record) {
  wil::com_ptr_nothrow<IEnumTfRanges> updates;
  if (FAILED(record->GetTextAndPropertyUpdates(TF_GTP_INCL_TEXT, nullptr, 0,
                                               &updates)) ||
      !updates) {
    return std::nullopt;
  }
  std::vector<wil::com_ptr_nothrow<ITfRange>> ranges;
  for (;;) {
    wil::com_ptr_nothrow<ITfRange> changed;
    ULONG fetched = 0;
    const HRESULT next = updates->Next(1, &changed, &fetched);
    if (next == S_FALSE && fetched == 0) return ranges;
    if (next != S_OK || fetched != 1 || !changed) return std::nullopt;
    ranges.push_back(std::move(changed));
  }
}

bool TipRangeUtil::RangesTouch(ITfRange* changed, ITfRange* target,
                               TfEditCookie cookie) {
  LONG start_to_end = 0;
  LONG end_to_start = 0;
  return FAILED(changed->CompareStart(cookie, target, TF_ANCHOR_END,
                                      &start_to_end)) ||
         FAILED(changed->CompareEnd(cookie, target, TF_ANCHOR_START,
                                    &end_to_start)) ||
         (start_to_end <= 0 && end_to_start >= 0);
}

HRESULT TipRangeUtil::IsVerticalWriting(ITfRange* range,
                                        TfEditCookie read_cookie,
                                        bool* vertical_writing) {
  if (vertical_writing == nullptr) {
    return E_FAIL;
  }
  *vertical_writing = false;

  wil::unique_variant variant;
  HRESULT result =
      GetReadOnlyAppProperty(range, read_cookie, kGuidAttrIdTextVerticalWriting,
                             variant.reset_and_addressof());
  if (FAILED(result)) {
    return result;
  }
  *vertical_writing = (variant.vt == VT_BOOL && variant.boolVal != 0);
  return S_OK;
}

bool TipRangeUtil::IsRangeCovered(TfEditCookie edit_cookie,
                                  ITfRange* range_test, ITfRange* range_cover) {
  HRESULT result = S_OK;

  // Check if {the start position of |range_cover|) <= {the start position
  // of |range_test|}.
  LONG position = 0;
  result = range_cover->CompareStart(edit_cookie, range_test, TF_ANCHOR_START,
                                     &position);
  if (result != S_OK || position > 0) {
    return false;
  }

  // Check if {the end position of |range_cover|} >= {the end position of
  // |range_test|}.
  result = range_cover->CompareEnd(edit_cookie, range_test, TF_ANCHOR_END,
                                   &position);
  if (result != S_OK || position < 0) {
    return false;
  }

  return true;
}

HRESULT TipRangeUtil::GetTextExt(ITfContextView* context_view,
                                 TfEditCookie read_cookie, ITfRange* range,
                                 RECT* rect, bool* clipped) {
  BOOL clipped_result = FALSE;
  HRESULT hr =
      context_view->GetTextExt(read_cookie, range, rect, &clipped_result);
  if (clipped != nullptr) {
    *clipped = (clipped_result != FALSE);
  }
  // Due to a bug of TSF subsystem, as of Windows 8.1 and prior,
  // ITfContextView::GetTextExt never returns TF_E_NOLAYOUT even when an
  // application returns TS_E_NOLAYOUT in ITextStoreACP::GetTextExt. Since this
  // bug is specific to ITfContextView::GetTextExt, a possible workaround is
  // to also see the returned value of ITfContextView::GetRangeFromPoint.
  // If the attached application implements ITextStoreACP::GetACPFromPoint
  // consistently with ITfContextView::GetTextExt,, we can suspect if E_FAIL
  // returned from ITfContextView::GetTextExt comes from TF_E_NOLAYOUT.
  if (hr == E_FAIL) {
    // Depending on the internal design of an application, the implementation of
    // ITextStoreACP::GetACPFromPoint can easily be computationally expensive.
    // This is why we should carefully choose parameters passed to
    // ITfContextView::GetRangeFromPoint here.
    const POINT dummy_point = {std::numeric_limits<LONG>::min(),
                               std::numeric_limits<LONG>::min()};
    wil::com_ptr_nothrow<ITfRange> dummy_range;
    const HRESULT next_hr = context_view->GetRangeFromPoint(
        read_cookie, &dummy_point, 0, &dummy_range);
    if (next_hr == TF_E_NOLAYOUT) {
      hr = TF_E_NOLAYOUT;
    }
  }
  return hr;
}

}  // namespace tsf
}  // namespace win32
}  // namespace mozc
