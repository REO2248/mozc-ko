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

#include "win32/tip/tip_edit_session_impl.h"

#include <inputscope.h>
#include <msctf.h>
#include <wil/com.h>
#include <wil/resource.h>
#include <windows.h>

#include <algorithm>
#include <cstdint>
#include <iterator>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/log/check.h"
#include "absl/log/log.h"
#include "base/util.h"
#include "base/win32/com.h"
#include "base/win32/wide_char.h"
#include "client/client_interface.h"
#include "config/config_handler.h"
#include "config/korean_config.h"
#include "hanja/history.h"
#include "protocol/commands.pb.h"
#include "protocol/config.pb.h"
#include "session/korean_session.h"
#include "win32/base/conversion_mode_util.h"
#include "win32/base/input_state.h"
#include "win32/base/string_util.h"
#include "win32/tip/tip_composition_util.h"
#include "win32/tip/tip_dll_module.h"
#include "win32/tip/tip_edit_session.h"
#include "win32/tip/tip_hanja_boundary.h"
#include "win32/tip/tip_input_mode_manager.h"
#include "win32/tip/tip_private_context.h"
#include "win32/tip/tip_range_util.h"
#include "win32/tip/tip_status.h"
#include "win32/tip/tip_text_service.h"
#include "win32/tip/tip_thread_context.h"
#include "win32/tip/tip_transitory_extension.h"
#include "win32/tip/tip_ui_handler.h"

namespace mozc {
namespace win32 {
namespace tsf {
namespace {

using ::mozc::commands::Output;
using ::mozc::commands::Preedit;
using ::mozc::commands::SessionCommand;
using ::mozc::commands::Status;
using CompositionMode = ::mozc::commands::CompositionMode;
using Segment = ::mozc::commands::Preedit::Segment;
using Annotation = ::mozc::commands::Preedit::Segment::Annotation;

std::shared_ptr<KoreanContextState> GetKoreanState(TipTextService* service,
                                                   ITfContext* context) {
  auto* private_context = service->GetPrivateContext(context);
  return private_context ? private_context->korean_state() : nullptr;
}

bool SameComposition(ITfComposition* first, ITfComposition* second) {
  if (first == second || !first || !second) {
    return first == second;
  }
  const auto identity = ComQuery<IUnknown>(first);
  return identity && identity.get() == ComQuery<IUnknown>(second).get();
}

void UnderlineKoreanRange(TipTextService* service, ITfContext* context,
                          TfEditCookie cookie, ITfRange* range) {
  wil::com_ptr_nothrow<ITfProperty> attribute;
  if (SUCCEEDED(context->GetProperty(GUID_PROP_ATTRIBUTE, &attribute)) &&
      attribute) {
    wil::unique_variant value;
    value.vt = VT_I4;
    value.lVal = service->input_attribute();
    attribute->SetValue(cookie, range, value.addressof());
  }
}

bool PlaceKoreanCaret(ITfContext* context, TfEditCookie cookie,
                      ITfRange* caret) {
  if (TipRangeUtil::SetSelection(context, cookie, caret, TF_AE_END) == S_OK) {
    return true;
  }
  wil::com_ptr_nothrow<ITfRange> selection;
  TfActiveSelEnd active_end = TF_AE_NONE;
  return SUCCEEDED(TipRangeUtil::GetDefaultSelection(
             context, cookie, &selection, &active_end)) &&
         TipRangeUtil::IsRangeCovered(cookie, selection.get(), caret);
}

#ifndef GOOGLE_JAPANESE_INPUT_BUILD
constexpr LONG kMaxHanjaUnits = 3 * KoreanSession::kMaxHanjaReading;

bool AllowsHanjaAt(ITfRange* range, TfEditCookie cookie) {
  std::vector<InputScope> scopes;
  return range &&
         SUCCEEDED(
             TipRangeUtil::GetUniformInputScopes(range, cookie, &scopes)) &&
         TipInputModeManager::AllowsKoreanInput(scopes) &&
         std::ranges::find(scopes, IS_PRIVATE) == scopes.end();
}

bool AllowsHanjaCompositionAt(ITfRange* range, TfEditCookie cookie) {
  // A live composition proves that Korean input was accepted here. Some
  // stores (notably WordPad) do not expose input scopes on or next to that
  // composition even though they accept the composition itself, so absent
  // scope information is unrestricted. An explicit password/private scope or
  // an unverifiable transition is still evidence of a protected range and
  // must be rejected before any neighbouring text is read.
  std::vector<InputScope> scopes;
  const HRESULT hr = TipRangeUtil::CollectInputScopes(range, cookie,
                                                      kMaxHanjaUnits, &scopes);
  if (hr == S_FALSE) return true;
  if (FAILED(hr)) return false;
  return TipInputModeManager::AllowsKoreanInput(scopes) &&
         std::ranges::find(scopes, IS_PRIVATE) == scopes.end();
}

bool AllowsHostHanjaAt(ITfRange* range, TfEditCookie cookie) {
  BOOL empty = FALSE;
  if (!range || FAILED(range->IsEmpty(cookie, &empty))) return false;
  if (empty) return AllowsHanjaAt(range, cookie);

  // The app property may return an empty value even when the text store
  // enumerates different scopes at positions inside the range.
  std::vector<InputScope> scopes;
  return SUCCEEDED(TipRangeUtil::VerifySelectionInputScopes(
             range, cookie, &scopes, /*require_single_run=*/true,
             kMaxHanjaUnits)) &&
         TipInputModeManager::AllowsKoreanInput(scopes) &&
         std::ranges::find(scopes, IS_PRIVATE) == scopes.end();
}

using HanjaScopeCheck = bool (*)(ITfRange*, TfEditCookie);

config::Config::HistoryLearningLevel HanjaHistoryLevel(
    TipTextService* service) {
  if (!service->KoreanSuggestionPolicyCurrent())
    return config::Config::NO_HISTORY;
  return config::KoreanHanjaHistoryLevel(*config::ConfigHandler::GetSharedConfig());
}

bool SameRange(ITfRange* range, ITfRange* other, TfEditCookie cookie) {
  LONG start = 0;
  LONG end = 0;
  return range && other &&
         SUCCEEDED(
             range->CompareStart(cookie, other, TF_ANCHOR_START, &start)) &&
         SUCCEEDED(range->CompareEnd(cookie, other, TF_ANCHOR_END, &end)) &&
         start == 0 && end == 0;
}

bool AllowsNoSpaceScopes(const std::vector<InputScope>& scopes) {
  return std::ranges::all_of(scopes, [](InputScope scope) {
    return scope == IS_DEFAULT || scope == IS_TEXT || scope == IS_CHAT ||
           scope == IS_CHAT_WITHOUT_EMOJI;
  });
}

constexpr LONG kMaxSpacingUnits = 2 * KoreanSession::kMaxNoSpaceSyllables;

bool AllowsNoSpaceAt(ITfRange* range, TfEditCookie cookie,
                     bool /*is_selection*/ = false) {
  if (!range) return false;
  std::vector<InputScope> scopes;
  const HRESULT hr = TipRangeUtil::CollectInputScopes(
      range, cookie, kMaxSpacingUnits, &scopes);
  if (hr == S_FALSE) return true;
  if (FAILED(hr)) return false;
  return AllowsNoSpaceScopes(scopes);
}

bool AllowsSpacingReconversionAt(ITfRange* range, TfEditCookie cookie) {
  BOOL empty = FALSE;
  if (!range || FAILED(range->IsEmpty(cookie, &empty))) return false;
  return AllowsNoSpaceAt(range, cookie);
}

constexpr bool IsHangulSyllable(wchar_t c) {
  return c >= 0xac00 && c <= 0xd7a3;
}
constexpr bool IsCompatibilityConsonant(wchar_t c) {
  return c >= 0x3131 && c <= 0x314e;
}

constexpr bool IsHangulReadingUnit(wchar_t c) {
  return IsHangulSyllable(c) || (c >= 0x1100 && c <= 0x11ff);
}

template <size_t Limit = kMaxHanjaUnits>
bool ReadHanjaRange(ITfRange* range, TfEditCookie cookie, std::wstring* text) {
  // Read one extra unit so arbitrary selections cannot turn a key event into
  // an unbounded text-store read, or match just a prefix of the selection.
  wchar_t buffer[Limit + 1];
  wil::com_ptr_nothrow<ITfRange> view;
  if (!range || FAILED(range->Clone(&view))) {
    return false;
  }
  text->clear();
  while (text->size() < std::size(buffer)) {
    ULONG read = 0;
    const ULONG remaining = std::size(buffer) - text->size();
    if (FAILED(
            view->GetText(cookie, TF_TF_MOVESTART, buffer, remaining, &read)) ||
        read > remaining) {
      return false;
    }
    if (read == 0) {
      BOOL empty = FALSE;
      return SUCCEEDED(view->IsEmpty(cookie, &empty)) && empty;
    }
    text->append(buffer, read);
  }
  return false;
}

bool FindNoSpaceHanjaRange(const KoreanContextState& state, ITfRange* selection,
                           TfEditCookie cookie, ITfRange** target,
                           std::wstring* original) {
  wil::com_ptr_nothrow<ITfRange> range;
  if (!state.composition ||
      !SameRange(selection, state.last_caret.get(), cookie) ||
      FAILED(state.composition->GetRange(&range)) ||
      !AllowsNoSpaceAt(range.get(), cookie) ||
      !ReadHanjaRange<2 * KoreanSession::kMaxNoSpaceSyllables>(
          range.get(), cookie, original) ||
      *original != Utf8ToWide(state.session.Preedit())) {
    return false;
  }
  *target = range.detach();
  return true;
}

// Read a small, scoped neighbor without splitting a surrogate pair in
// the classification. At a protected neighbor conservatively reject.
bool ReadHanjaNeighbor(ITfRange* range, TfEditCookie cookie, TfAnchor anchor,
                       std::wstring* text,
                       HanjaScopeCheck allows = AllowsHanjaAt) {
  wil::com_ptr_nothrow<ITfRange> adjacent;
  LONG shifted = 0;
  if (FAILED(range->Clone(&adjacent)) ||
      FAILED(adjacent->Collapse(cookie, anchor))) {
    return false;
  }
  const auto range_acp = ComQuery<ITfRangeACP>(range);
  const auto adjacent_acp = ComQuery<ITfRangeACP>(adjacent.get());
  if (range_acp && adjacent_acp) {
    LONG start = 0;
    LONG length = 0;
    wil::com_ptr_nothrow<ITfContext> context;
    wil::com_ptr_nothrow<ITfRange> start_edge;
    wil::com_ptr_nothrow<ITfRange> end_edge;
    LONG document_start = 0;
    LONG edge_position = 0;
    LONG edge_length = 0;
    if (SUCCEEDED(range_acp->GetExtent(&start, &length)) &&
        SUCCEEDED(range->GetContext(&context)) && context &&
        SUCCEEDED(context->GetStart(cookie, &start_edge)) && start_edge &&
        SUCCEEDED(context->GetEnd(cookie, &end_edge)) && end_edge) {
      const auto start_acp = ComQuery<ITfRangeACP>(start_edge.get());
      const auto end_acp = ComQuery<ITfRangeACP>(end_edge.get());
      if (start_acp && end_acp &&
          SUCCEEDED(start_acp->GetExtent(&document_start, &edge_length)) &&
          SUCCEEDED(end_acp->GetExtent(&edge_position, &edge_length))) {
        const LONG document_end = edge_position;
        LONG neighbor_start = 0;
        LONG neighbor_length = 0;
        if (anchor == TF_ANCHOR_START) {
          neighbor_start = std::max(document_start, start - 2);
          neighbor_length = start - neighbor_start;
        } else {
          neighbor_start = start + length;
          neighbor_length = std::min<LONG>(2, document_end - neighbor_start);
        }
        if (neighbor_length < 0) return false;
        if (neighbor_length == 0) {
          text->clear();
          return true;
        }
        if (FAILED(adjacent_acp->SetExtent(neighbor_start, neighbor_length))) {
          return false;
        }
        return allows(adjacent.get(), cookie) &&
               ReadHanjaRange(adjacent.get(), cookie, text);
      }
    }
  }
  const HRESULT move = anchor == TF_ANCHOR_START
                           ? adjacent->ShiftStart(cookie, -2, &shifted, nullptr)
                           : adjacent->ShiftEnd(cookie, 2, &shifted, nullptr);
  if (FAILED(move)) {
    return false;
  }
  if (shifted != 0) {
    return allows(adjacent.get(), cookie) &&
           ReadHanjaRange(adjacent.get(), cookie, text);
  }
  // A region boundary can also stop a shift. Only accept zero movement at
  // an actual document edge, where there is no neighbor to classify.
  wil::com_ptr_nothrow<ITfContext> context;
  wil::com_ptr_nothrow<ITfRange> edge;
  return SUCCEEDED(range->GetContext(&context)) && context &&
         SUCCEEDED(anchor == TF_ANCHOR_START
                       ? context->GetStart(cookie, &edge)
                       : context->GetEnd(cookie, &edge)) &&
         SameRange(adjacent.get(), edge.get(), cookie);
}

std::string ReadHanjaContext(ITfRange* target, TfEditCookie cookie,
                             TfAnchor anchor) {
  constexpr LONG kContextUnits = 40;
  wil::com_ptr_nothrow<ITfRange> range;
  if (FAILED(target->Clone(&range)) ||
      FAILED(range->Collapse(cookie, anchor))) {
    return {};
  }
  const bool left = anchor == TF_ANCHOR_START;
  LONG shifted = 0;
  const HRESULT moved =
      left ? range->ShiftStart(cookie, -kContextUnits, &shifted, nullptr)
           : range->ShiftEnd(cookie, kContextUnits, &shifted, nullptr);
  if (FAILED(moved) || shifted == 0 || !AllowsHanjaAt(range.get(), cookie)) {
    return {};
  }
  std::wstring text;
  if (!ReadHanjaRange(range.get(), cookie, &text)) return {};

  // At the read cap, trim a potentially clipped outer word. For a short
  // range, keep that word when the outer edge is also the document edge.
  constexpr std::wstring_view kSeparators = L" \t\r\n\u3000";
  const size_t outer = left ? text.find_first_of(kSeparators)
                            : text.find_last_of(kSeparators);
  const size_t near_word = left ? text.find_last_not_of(kSeparators)
                                : text.find_first_not_of(kSeparators);
  if (near_word == text.npos) return {};
  const bool observed_boundary =
      outer != text.npos && (left ? outer < near_word : outer > near_word);
  const auto trim_outer_word = [&]() {
    if (!observed_boundary) return std::string();
    if (left) {
      text.erase(0, outer);
    } else {
      text.resize(outer + 1);
    }
    return WideToUtf8(text);
  };
  if (observed_boundary && shifted == (left ? -kContextUnits : kContextUnits)) {
    return trim_outer_word();
  }
  wil::com_ptr_nothrow<ITfContext> context;
  wil::com_ptr_nothrow<ITfRange> edge;
  LONG comparison = 1;
  if (SUCCEEDED(target->GetContext(&context)) && context &&
      SUCCEEDED(left ? context->GetStart(cookie, &edge)
                     : context->GetEnd(cookie, &edge)) &&
      edge) {
    const HRESULT compared =
        left
            ? range->CompareStart(cookie, edge.get(), TF_ANCHOR_START,
                                  &comparison)
            : range->CompareEnd(cookie, edge.get(), TF_ANCHOR_END, &comparison);
    if (FAILED(compared)) comparison = 1;
  }
  return comparison == 0 ? WideToUtf8(text) : trim_outer_word();
}

bool HasTextBoundaries(ITfRange* range, TfEditCookie cookie,
                       std::wstring_view text, HanjaScopeCheck allows) {
  std::wstring left, right;
  if (!ReadHanjaNeighbor(range, cookie, TF_ANCHOR_START, &left, allows) ||
      !ReadHanjaNeighbor(range, cookie, TF_ANCHOR_END, &right, allows)) {
    return false;
  }
  const auto high = [](wchar_t c) { return c >= 0xd800 && c <= 0xdbff; };
  const auto low = [](wchar_t c) { return c >= 0xdc00 && c <= 0xdfff; };
  if (!left.empty() && low(left.back()) &&
      (left.size() < 2 || !high(left[left.size() - 2]))) {
    return false;
  }
  // A partial surrogate at the far end of the right context is immaterial
  // if a complete neighboring scalar was already read.
  if (!right.empty() && high(right.back())) {
    if (right.size() == 1) {
      return false;
    }
    right.pop_back();
  }
  return HasGraphemeBoundaries(left, text, right);
}

bool HasHanjaBoundaries(ITfRange* range, TfEditCookie cookie,
                        std::wstring_view text,
                        HanjaScopeCheck allows = AllowsHanjaAt) {
  // With Hangul at both edges, contextual grapheme rules for Indic,
  // pictographs and regional indicators cannot span either edge.
  const auto is_hangul_edge = [](wchar_t c) {
    return IsHangulReadingUnit(c) || IsCompatibilityConsonant(c);
  };
  return !text.empty() && is_hangul_edge(text.front()) &&
         is_hangul_edge(text.back()) &&
         HasTextBoundaries(range, cookie, text, allows);
}

bool ReadHanjaTarget(ITfRange* range, TfEditCookie cookie, std::wstring* text,
                     HanjaScopeCheck allows = AllowsHanjaAt) {
  return allows(range, cookie) && ReadHanjaRange(range, cookie, text) &&
         !text->empty() && HasHanjaBoundaries(range, cookie, *text, allows);
}

bool ReadSpacingTarget(ITfRange* range, TfEditCookie cookie,
                       std::wstring* text) {
  if (!range) return false;
  if (const auto acp = ComQuery<ITfRangeACP>(range)) {
    LONG start = 0;
    LONG length = 0;
    if (FAILED(acp->GetExtent(&start, &length)) || length > kMaxSpacingUnits) {
      return false;
    }
  }
  return AllowsSpacingReconversionAt(range, cookie) &&
         ReadHanjaRange<kMaxSpacingUnits>(range, cookie, text) &&
         !text->empty() &&
         HasTextBoundaries(range, cookie, *text, AllowsSpacingReconversionAt);
}

wil::com_ptr_nothrow<ITfRange> FindSpacingGap(ITfRange* caret,
                                              TfEditCookie cookie, bool join) {
  BOOL empty = FALSE;
  std::wstring left, right;
  if (!AllowsSpacingReconversionAt(caret, cookie) ||
      FAILED(caret->IsEmpty(cookie, &empty)) || !empty ||
      !ReadHanjaNeighbor(caret, cookie, TF_ANCHOR_START, &left,
                         AllowsSpacingReconversionAt) ||
      !ReadHanjaNeighbor(caret, cookie, TF_ANCHOR_END, &right,
                         AllowsSpacingReconversionAt) ||
      left.empty() || right.empty()) {
    return nullptr;
  }
  wil::com_ptr_nothrow<ITfRange> gap;
  if (FAILED(caret->Clone(&gap))) return nullptr;
  if (!join) {
    if (IsHangulSyllable(left.back()) && IsHangulSyllable(right.front())) {
      return gap;
    }
    return nullptr;
  }
  LONG shifted = 0;
  if (left.ends_with(L' ') && left.size() == 2 &&
      IsHangulSyllable(left.front()) && IsHangulSyllable(right.front())) {
    if (FAILED(gap->ShiftStart(cookie, -1, &shifted, nullptr)) || shifted != -1)
      return nullptr;
  } else if (right.starts_with(L' ') && right.size() == 2 &&
             IsHangulSyllable(right.back()) && IsHangulSyllable(left.back())) {
    if (FAILED(gap->ShiftEnd(cookie, 1, &shifted, nullptr)) || shifted != 1)
      return nullptr;
  } else {
    return nullptr;
  }
  return gap;
}

// Reject unknown composition state as well as an active composition.
bool HasNoComposition(ITfContext* context, TfEditCookie cookie) {
  auto compositions = ComQuery<ITfContextComposition>(context);
  wil::com_ptr_nothrow<IEnumITfCompositionView> views;
  wil::com_ptr_nothrow<ITfCompositionView> view;
  ULONG fetched = 0;
  return compositions &&
         SUCCEEDED(compositions->FindComposition(cookie, nullptr, &views)) &&
         views && views->Next(1, &view, &fetched) == S_FALSE && fetched == 0;
}

bool CanReconvertKorean(TipTextService* service, ITfContext* context,
                        TfEditCookie cookie, const KoreanContextState& state,
                        bool from_key = false) {
  auto* manager = service->GetThreadManager();
  BOOL focused = FALSE;
  TF_STATUS status{};
  if (state.retired || state.abandoned || state.edit || state.close.pending ||
      state.pending_caret ||
      (!from_key && (state.editing || !state.keys.empty())) ||
      state.composition || state.session.IsComposing() ||
      state.session.HasHanja() || !manager || !TipStatus::IsOpen(manager) ||
      FAILED(manager->IsThreadFocus(&focused)) || !focused ||
      !TipEditSession::IsFocusedContext(service, context) ||
      TipStatus::IsDisabledContext(context) ||
      TipStatus::IsEmptyContext(context) ||
      FAILED(context->GetStatus(&status)) ||
      (status.dwDynamicFlags & TF_SD_READONLY)) {
    return false;
  }
  return HasNoComposition(context, cookie);
}

// Accepts text in a store that exposes no input-scope information, but rejects
// explicit password/private scopes and unverifiable transitions.
bool AllowsUnscopedKoreanTextAt(ITfRange* range, TfEditCookie cookie) {
  if (!range) return false;
  std::vector<InputScope> scopes;
  // The completion target and its neighbors may be unknown to the IME.
  // Absent scope information is unrestricted; unverifiable transitions are not.
  const HRESULT hr =
      TipRangeUtil::CollectInputScopes(range, cookie, kMaxHanjaUnits, &scopes);
  if (hr == S_FALSE) return true;
  if (FAILED(hr)) return false;
  return TipInputModeManager::AllowsKoreanInput(scopes) &&
         std::ranges::find(scopes, IS_PRIVATE) == scopes.end();
}

wil::com_ptr_nothrow<ITfRange> HanjaReplacementRange(ITfRange* range,
                                                     TfEditCookie cookie,
                                                     LONG prefix, LONG suffix) {
  wil::com_ptr_nothrow<ITfRange> target;
  LONG shifted = 0;
  if (FAILED(range->Clone(&target)) ||
      FAILED(target->ShiftStart(cookie, prefix, &shifted, nullptr)) ||
      shifted != prefix ||
      FAILED(target->ShiftEnd(cookie, -suffix, &shifted, nullptr)) ||
      shifted != -suffix || !AllowsHanjaAt(target.get(), cookie)) {
    return nullptr;
  }
  return target;
}

// Check the input scope before reading each adjacent unit.
bool ExtendHanjaWordAcp(ITfRange* range, TfEditCookie cookie, TfAnchor edge,
                        size_t known_units, HanjaScopeCheck allows,
                        bool spacing, size_t* out_units) {
  const auto range_acp = ComQuery<ITfRangeACP>(range);
  if (!range_acp) return false;
  LONG start = 0;
  LONG length = 0;
  if (FAILED(range_acp->GetExtent(&start, &length))) return false;
  const bool before = edge == TF_ANCHOR_START;
  const LONG original_end = start + length;
  LONG edge_position = before ? start : original_end;
  const size_t limit = spacing ? kMaxSpacingUnits : kMaxHanjaUnits;
  if (known_units > limit) return false;
  // ACP coordinates can be offset from the start of the document, and
  // SetExtent may clamp a position past the context end. Bound the walk with
  // the context edges so the window check never sees a partially valid range.
  LONG document_start = 0;
  LONG document_end = 0;
  bool bounded = false;
  {
    wil::com_ptr_nothrow<ITfContext> context;
    wil::com_ptr_nothrow<ITfRange> start_edge;
    wil::com_ptr_nothrow<ITfRange> end_edge;
    LONG unused = 0;
    if (SUCCEEDED(range->GetContext(&context)) && context &&
        SUCCEEDED(context->GetStart(cookie, &start_edge)) && start_edge &&
        SUCCEEDED(context->GetEnd(cookie, &end_edge)) && end_edge) {
      const auto start_acp = ComQuery<ITfRangeACP>(start_edge.get());
      const auto end_acp = ComQuery<ITfRangeACP>(end_edge.get());
      if (start_acp && end_acp &&
          SUCCEEDED(start_acp->GetExtent(&document_start, &unused)) &&
          SUCCEEDED(end_acp->GetExtent(&document_end, &unused))) {
        bounded = true;
      }
    }
  }
  size_t units = known_units;
  for (;;) {
    const LONG unit_start = before ? edge_position - 1 : edge_position;
    if (before ? (bounded ? unit_start < document_start : unit_start < 0)
               : (bounded && unit_start >= document_end)) {
      break;
    }
    wil::com_ptr_nothrow<ITfRange> adjacent;
    if (FAILED(range->Clone(&adjacent))) return false;
    const auto adjacent_acp = ComQuery<ITfRangeACP>(adjacent.get());
    if (!adjacent_acp) return false;
    const HRESULT positioned = adjacent_acp->SetExtent(unit_start, 1);
    if (positioned == TS_E_INVALIDPOS) break;
    if (FAILED(positioned)) return false;
    // Check the scope of the new unit plus one already accepted unit before
    // reading it. A one-unit query can report an unknown scope in stores that
    // only expose attribute transitions, so the window makes a transition at
    // this boundary visible without reading the character first.
    const LONG window_start =
        before ? unit_start
               : (edge_position > start ? edge_position - 1 : edge_position);
    const LONG window_end =
        before
            ? (edge_position < original_end ? edge_position + 1 : original_end)
            : unit_start + 1;
    wil::com_ptr_nothrow<ITfRange> window;
    if (FAILED(range->Clone(&window))) return false;
    const auto window_acp = ComQuery<ITfRangeACP>(window.get());
    if (!window_acp ||
        FAILED(
            window_acp->SetExtent(window_start, window_end - window_start)) ||
        !allows(window.get(), cookie)) {
      return false;
    }
    wchar_t character = 0;
    ULONG read = 0;
    const HRESULT read_hr = adjacent->GetText(cookie, 0, &character, 1, &read);
    if (FAILED(read_hr)) return false;
    if (read == 0) break;
    const bool symbol =
        !spacing && before && units == 0 && IsCompatibilityConsonant(character);
    const bool accepted = spacing
                              ? IsHangulSyllable(character) || character == L' '
                              : IsHangulReadingUnit(character);
    if (!symbol && !accepted) break;
    if (units == limit) return false;
    ++units;
    edge_position = unit_start + (before ? 0 : 1);
    if (symbol) break;
  }
  const LONG new_start = before ? edge_position : start;
  const LONG new_end = before ? original_end : edge_position;
  const HRESULT final_positioned =
      range_acp->SetExtent(new_start, new_end - new_start);
  if (new_end < new_start || FAILED(final_positioned)) {
    return false;
  }
  if (out_units) *out_units = units;
  return true;
}

// Check the input scope before reading each adjacent unit.
bool ExtendHanjaWord(ITfRange* range, TfEditCookie cookie, TfAnchor edge,
                     size_t known_units, HanjaScopeCheck allows = AllowsHanjaAt,
                     bool spacing = false, size_t* out_units = nullptr) {
  if (ComQuery<ITfRangeACP>(range)) {
    return ExtendHanjaWordAcp(range, cookie, edge, known_units, allows,
                              spacing, out_units);
  }
  const bool before = edge == TF_ANCHOR_START;
  const LONG direction = before ? -1 : 1;
  wil::com_ptr_nothrow<ITfRange> adjacent;
  if (FAILED(range->Clone(&adjacent)) ||
      FAILED(adjacent->Collapse(cookie, edge))) {
    return false;
  }
  const size_t limit = spacing ? kMaxSpacingUnits : kMaxHanjaUnits;
  if (known_units > limit) return false;
  size_t units = known_units;
  for (;;) {
    LONG shifted = 0;
    const HRESULT move =
        before ? adjacent->ShiftStart(cookie, direction, &shifted, nullptr)
               : adjacent->ShiftEnd(cookie, direction, &shifted, nullptr);
    if (FAILED(move)) return false;
    if (shifted == 0) break;
    wchar_t character = 0;
    ULONG read = 0;
    if (shifted != direction || !allows(adjacent.get(), cookie) ||
        FAILED(adjacent->GetText(cookie, 0, &character, 1, &read)) ||
        read != 1) {
      return false;
    }
    const bool symbol =
        !spacing && before && units == 0 && IsCompatibilityConsonant(character);
    const bool accepted = spacing
                              ? IsHangulSyllable(character) || character == L' '
                              : IsHangulReadingUnit(character);
    if (!symbol && !accepted) break;
    if (units == limit || FAILED(adjacent->Collapse(cookie, edge))) {
      return false;
    }
    ++units;
    if (symbol) break;
  }
  if (out_units) *out_units = units;
  return SUCCEEDED(
      before ? range->ShiftStartToRange(cookie, adjacent.get(), TF_ANCHOR_END)
             : range->ShiftEndToRange(cookie, adjacent.get(), TF_ANCHOR_START));
}

bool ExtendHanjaWordRight(ITfRange* range, TfEditCookie cookie,
                          HanjaScopeCheck allows = AllowsHanjaAt) {
  std::wstring left;
  return allows(range, cookie) && ReadHanjaRange(range, cookie, &left) &&
         ((left.size() == 1 && IsCompatibilityConsonant(left.front())) ||
          ExtendHanjaWord(range, cookie, TF_ANCHOR_END, left.size(), allows));
}

// Record the exact range when the store accepts a commit. An external edit
// can then revoke its provenance even while this key awaits caret or end work.
void TrackCommittedPrefix(KoreanContextState& state, ITfRange* committed,
                          TfEditCookie cookie, std::wstring_view text,
                          bool trust_write = false) {
  const auto prefix = state.committed_prefix_range;
  auto expected = std::move(state.committed_prefix);
  state.ClearCommittedPrefix();
  expected += text;
  if (trust_write) {
    // A legacy transitory store cannot be read back, but every character here
    // was written by this TIP at the caret. Keep only the recent tail: it is
    // enough for the current eojeol and prevents unbounded growth.
    constexpr size_t kOwnedCommitLimit = 128;
    if (expected.size() > kOwnedCommitLimit) {
      expected.erase(0, expected.size() - kOwnedCommitLimit);
    }
    state.committed_prefix = expected;
    state.committed_prefix_owned = true;
    if (committed &&
        SUCCEEDED(committed->Clone(&state.committed_prefix_range))) {
      state.committed_prefix_range->SetGravity(cookie, TF_GRAVITY_FORWARD,
                                               TF_GRAVITY_BACKWARD);
    }
    return;
  }
  wil::com_ptr_nothrow<ITfRange> range;
  if (FAILED(committed->Clone(&range))) {
    return;
  }
  if (prefix) {
    if (!TipRangeUtil::ExtendToAdjacentPrefix(range.get(), prefix.get(),
                                              cookie)) {
      return;
    }
  }
  std::wstring actual;
  // Stores such as WordPad expose no scopes at all, so tracking must still
  // work there. An explicit password/private range is rejected before its text
  // is read.
  if (!AllowsUnscopedKoreanTextAt(range.get(), cookie) ||
      !ReadHanjaRange(range.get(), cookie, &actual) || actual != expected ||
      FAILED(
          range->SetGravity(cookie, TF_GRAVITY_FORWARD, TF_GRAVITY_BACKWARD))) {
    return;
  }
  state.committed_prefix = std::move(expected);
  state.committed_prefix_range = std::move(range);
  state.committed_prefix_owned = false;
}

// Record the text a TIP-owned commit-only replacement just put in the store.
// |replaced_units| of the previous owned prefix were overwritten, so drop them
// before appending the replacement; the owned prefix must describe the store's
// trailing text exactly or the next eojeol miscounts it.
void TrackOwnedReplacement(KoreanContextState& state, ITfRange* written,
                           TfEditCookie cookie, std::wstring_view text,
                           size_t replaced_units) {
  if (replaced_units >= state.committed_prefix.size()) {
    state.committed_prefix.clear();
  } else if (replaced_units) {
    state.committed_prefix.resize(state.committed_prefix.size() -
                                  replaced_units);
  }
  state.committed_prefix.append(text);
  constexpr size_t kOwnedCommitLimit = 128;
  if (state.committed_prefix.size() > kOwnedCommitLimit) {
    state.committed_prefix.erase(0, state.committed_prefix.size() -
                                        kOwnedCommitLimit);
  }
  state.committed_prefix_owned = true;
  if (written && SUCCEEDED(written->Clone(&state.committed_prefix_range))) {
    state.committed_prefix_range->SetGravity(cookie, TF_GRAVITY_FORWARD,
                                             TF_GRAVITY_BACKWARD);
  }
}

bool CaptureRecentHangul(KoreanContextState& state, ITfRange* committed_range,
                         TfEditCookie cookie, std::wstring_view committed) {
  const bool space = committed.ends_with(L" ");
  const auto reading = committed.substr(0, committed.size() - space);
  if (reading.empty() || reading.size() > kMaxHanjaUnits ||
      (!std::ranges::all_of(reading, IsHangulSyllable) &&
       !(reading.size() == 1 && IsCompatibilityConsonant(reading.front())))) {
    return false;
  }
  wil::com_ptr_nothrow<ITfRange> range;
  std::wstring actual;
  LONG shifted = 0;
  if (!TipRangeUtil::IsCaretAtRangeEnd(state.last_caret.get(), committed_range,
                                       cookie) ||
      FAILED(committed_range->Clone(&range)) ||
      !AllowsHanjaAt(range.get(), cookie) ||
      !ReadHanjaRange(range.get(), cookie, &actual) ||
      JustCommittedReading(committed, actual).empty() ||
      (space && (FAILED(range->ShiftEnd(cookie, -1, &shifted, nullptr)) ||
                 shifted != -1)) ||
      !HasHanjaBoundaries(range.get(), cookie, reading)) {
    return false;
  }
  state.recent_hangul_range = std::move(range);
  state.recent_hangul = reading;
  return true;
}

size_t OwnedCommitOnlyHanjaPrefixUnits(const KoreanContextState& state) {
  const std::wstring& prefix = state.committed_prefix;
  size_t begin = prefix.size();
  while (begin > 0 && IsHangulReadingUnit(prefix[begin - 1])) {
    --begin;
  }
  return prefix.size() - begin;
}

std::wstring OwnedCommitOnlyHanjaOriginal(const KoreanContextState& state) {
  const size_t units = OwnedCommitOnlyHanjaPrefixUnits(state);
  return state.committed_prefix.substr(state.committed_prefix.size() - units) +
         Utf8ToWide(state.session.Preedit());
}

bool FindHanjaRange(KoreanContextState& state, ITfRange* selection,
                    TfEditCookie cookie, ITfRange** target,
                    std::wstring* original) {
  if (state.session.HasNoSpacePreedit()) {
    return FindNoSpaceHanjaRange(state, selection, cookie, target, original);
  }
  wil::com_ptr_nothrow<ITfRange> range;
  BOOL empty = FALSE;
  if (FAILED(selection->IsEmpty(cookie, &empty))) return false;
  if (!empty) {
    if (FAILED(selection->Clone(&range)) ||
        !ReadHanjaTarget(range.get(), cookie, original)) {
      return false;
    }
  } else if (auto active_composition = state.composition) {
    wil::com_ptr_nothrow<ITfRange> composition;
    std::wstring preedit;
    if (FAILED(active_composition->GetRange(&composition)) ||
        !TipRangeUtil::IsCaretAtRangeEnd(selection, composition.get(),
                                         cookie) ||
        !AllowsHanjaCompositionAt(composition.get(), cookie) ||
        !ReadHanjaRange(composition.get(), cookie, &preedit) ||
        preedit.empty() || preedit != Utf8ToWide(state.session.Preedit()) ||
        FAILED(composition->Clone(&range))) {
      return false;
    }
    if ((!IsCompatibilityConsonant(preedit.front()) &&
         !ExtendHanjaWord(range.get(), cookie, TF_ANCHOR_START,
                          preedit.size(), AllowsHanjaCompositionAt)) ||
        !ReadHanjaTarget(range.get(), cookie, original,
                         AllowsHanjaCompositionAt) ||
        !original->ends_with(preedit)) {
      return false;
    }
  } else {
    const auto recent = state.recent_hangul_range;
    const auto last_caret = state.last_caret;
    const std::wstring expected = state.recent_hangul;
    std::wstring known;
    if (recent && SameRange(selection, last_caret.get(), cookie) &&
        ReadHanjaTarget(recent.get(), cookie, &known) && known == expected) {
      if (FAILED(recent->Clone(&range))) return false;
    } else {
      known.clear();
      if (FAILED(selection->Clone(&range))) return false;
    }
    if (!(known.size() == 1 && IsCompatibilityConsonant(known.front())) &&
        !ExtendHanjaWord(range.get(), cookie, TF_ANCHOR_START, known.size())) {
      return false;
    }
    // A recent commit already defines the right edge, including after Space.
    if (known.empty() && !ExtendHanjaWordRight(range.get(), cookie)) {
      return false;
    }
    if (!ReadHanjaTarget(range.get(), cookie, original)) {
      return false;
    }
  }
  *target = range.detach();
  return true;
}

bool IsHanjaTargetCurrent(const KoreanContextState& state, ITfRange* selection,
                          TfEditCookie cookie) {
  const auto range = state.hanja_range;
  const auto previous_selection = state.hanja_selection;
  const std::wstring expected = state.hanja_original;
  std::wstring text;
  if (state.session.HasSpacingCandidates()) {
    return SameRange(selection, previous_selection.get(), cookie) &&
           AllowsSpacingReconversionAt(selection, cookie) &&
           ReadSpacingTarget(range.get(), cookie, &text) && text == expected;
  }
  if (state.hanja_from_unwritten_preedit) {
    // The original was never written to the store. The caret snapshot is the
    // only meaningful check; the conversion itself owns the original text.
    return SameRange(selection, previous_selection.get(), cookie);
  }
  if (state.session.HasNoSpacePreedit()) {
    if (!SameRange(selection, previous_selection.get(), cookie)) return false;
    if (state.composition) {
      wil::com_ptr_nothrow<ITfRange> current;
      return FindNoSpaceHanjaRange(state, selection, cookie, &current, &text) &&
             SameRange(range.get(), current.get(), cookie) && text == expected;
    }
    // The replacing edit ends the composition before writing and can retry
    // with only the saved preedit range still live.
    return AllowsNoSpaceAt(range.get(), cookie) &&
           ReadHanjaRange<2 * KoreanSession::kMaxNoSpaceSyllables>(
               range.get(), cookie, &text) &&
           text == expected;
  }
  const HanjaScopeCheck allows =
      state.hanja_from_host          ? AllowsHostHanjaAt
      : state.hanja_from_composition ? AllowsHanjaCompositionAt
                                     : AllowsHanjaAt;
  return range && SameRange(selection, previous_selection.get(), cookie) &&
         ReadHanjaTarget(range.get(), cookie, &text, allows) &&
         text == expected;
}

// Read a bounded token immediately before a collapsed selection. The extra
// character distinguishes a whole token from one clipped by the search limit.
wil::com_ptr_nothrow<ITfRange> ReadSuggestionToken(ITfRange* caret,
                                                   TfEditCookie cookie,
                                                   std::wstring* word) {
  BOOL empty = FALSE;
  wil::com_ptr_nothrow<ITfRange> range;
  LONG shifted = 0;
  if (!caret || FAILED(caret->IsEmpty(cookie, &empty)) || !empty ||
      FAILED(caret->Clone(&range)) ||
      FAILED(range->ShiftStart(cookie, -kMaxHanjaUnits, &shifted, nullptr))) {
    return nullptr;
  }
  std::wstring full;
  if (!AllowsHanjaAt(range.get(), cookie) ||
      !ReadHanjaRange(range.get(), cookie, &full)) {
    return nullptr;
  }
  const auto separator = full.find_last_of(L" \t\r\n\u3000");
  const size_t start = separator == full.npos ? 0 : separator + 1;
  if (start == full.size() || (start == 0 && shifted == -kMaxHanjaUnits)) {
    return nullptr;
  }
  if (start != 0) {
    LONG moved = 0;
    if (FAILED(range->ShiftStart(cookie, static_cast<LONG>(start), &moved,
                                 nullptr)) ||
        moved != static_cast<LONG>(start)) {
      return nullptr;
    }
  }
  *word = full.substr(start);
  return range;
}

bool IsSuggestionTargetCurrent(const KoreanContextState& state,
                               ITfRange* selection, TfEditCookie cookie,
                               std::string_view original) {
  const auto target = state.suggestion_range;
  std::wstring text;
  if (!target || !SameRange(selection, state.suggestion_caret.get(), cookie) ||
      !TipRangeUtil::IsCaretAtRangeEnd(selection, target.get(), cookie) ||
      !AllowsUnscopedKoreanTextAt(target.get(), cookie) ||
      !ReadHanjaRange(target.get(), cookie, &text) ||
      text != Utf8ToWide(original)) {
    return false;
  }
  std::wstring left;
  std::wstring right;
  const auto boundary = [](wchar_t c) {
    return std::wstring_view(L" \t\r\n\u3000").find(c) !=
           std::wstring_view::npos;
  };
  return ReadHanjaNeighbor(target.get(), cookie, TF_ANCHOR_START, &left,
                           AllowsUnscopedKoreanTextAt) &&
         (original.empty() ? left.ends_with(L' ')
                           : left.empty() || boundary(left.back())) &&
         ReadHanjaNeighbor(target.get(), cookie, TF_ANCHOR_END, &right,
                           AllowsUnscopedKoreanTextAt) &&
         (right.empty() || boundary(right.front()));
}

bool OwnedCommitOnlySuggestionCurrent(const KoreanContextState& state,
                                      ITfRange* selection, TfEditCookie cookie,
                                      std::string_view original) {
  if (!selection || !state.suggestion_from_unwritten_preedit ||
      state.suggestion_owned_original != original ||
      !SameRange(selection, state.suggestion_caret.get(), cookie) ||
      !(state.committed_prefix.empty() || state.committed_prefix_owned)) {
    return false;
  }
  const size_t units = OwnedCommitOnlyHanjaPrefixUnits(state);
  const std::wstring owned =
      state.committed_prefix.substr(state.committed_prefix.size() - units);
  return Utf8ToWide(state.suggestion_owned_original).starts_with(owned);
}

bool IsSuggestionTargetOrOwnedCurrent(const KoreanContextState& state,
                                      ITfRange* selection,
                                      TfEditCookie cookie,
                                      std::string_view original) {
  return IsSuggestionTargetCurrent(state, selection, cookie, original) ||
         OwnedCommitOnlySuggestionCurrent(state, selection, cookie, original);
}

bool SetSuggestionTarget(KoreanContextState& state, ITfRange* caret,
                         ITfRange* target, TfEditCookie cookie) {
  state.suggestion_range.reset();
  state.suggestion_caret.reset();
  return target && caret && SUCCEEDED(target->Clone(&state.suggestion_range)) &&
         SUCCEEDED(caret->Clone(&state.suggestion_caret)) &&
         IsSuggestionTargetCurrent(state, caret, cookie,
                                   state.session.candidate_reading());
}

bool PublishCompositionSuggestion(ITfContext* context,
                                  KoreanContextState& state,
                                  TfEditCookie cookie,
                                  ITfRange* current_caret) {
  if (!state.session.HasSuggestions()) {
    state.suggestion_range.reset();
    state.suggestion_caret.reset();
    return false;
  }
  wil::com_ptr_nothrow<ITfRange> owned_caret;
  if (!state.last_caret && current_caret) {
    current_caret->Clone(&owned_caret);
  }
  const auto caret = state.last_caret ? state.last_caret : owned_caret;
  wil::com_ptr_nothrow<ITfRange> target;
  if (state.session.candidate_reading().empty()) {
    target = caret;
  } else if (!state.composition) {
    target = state.committed_prefix_range;
  } else if (SUCCEEDED(state.composition->GetRange(&target)) &&
             state.committed_prefix_range &&
             !TipRangeUtil::ExtendToAdjacentPrefix(
                 target.get(), state.committed_prefix_range.get(), cookie)) {
    target.reset();
  }
  if (SetSuggestionTarget(state, caret.get(), target.get(), cookie)) {
    state.suggestion_from_unwritten_preedit = false;
    return true;
  }
  const bool fallback_ready =
      TipEditSessionImpl::UsesCommitOnlyKoreanInput(context) &&
      !state.composition && state.session.IsComposing() &&
      (state.committed_prefix.empty() || state.committed_prefix_owned) &&
      caret != nullptr;
  const bool fallback_clone =
      fallback_ready && SUCCEEDED(caret->Clone(&state.suggestion_caret));
  if (fallback_clone) {
    state.suggestion_range.reset();
    state.suggestion_from_unwritten_preedit = true;
    state.suggestion_owned_original = state.session.candidate_original();
    return true;
  }
  state.CancelSuggestions();
  return false;
}

bool AllowsSuggestionPolicy(TipTextService* service, ITfContext* context) {
  TF_STATUS status{};
  const auto settings = config::ConfigHandler::GetSharedConfig();
  const auto* private_context = service->GetPrivateContext(context);
  return private_context && private_context->KoreanSuggestionSettingsCurrent() &&
         service->KoreanSuggestionPolicyCurrent() &&
         SUCCEEDED(context->GetStatus(&status)) &&
         (status.dwDynamicFlags & TF_SD_READONLY) == 0 &&
         !settings->incognito_mode() &&
         settings->history_learning_level() == config::Config::DEFAULT_HISTORY;
}

bool AllowsSuggestionsAt(TipTextService* service, ITfContext* context,
                         ITfRange* selection, TfEditCookie cookie) {
  return AllowsSuggestionPolicy(service, context) &&
         AllowsUnscopedKoreanTextAt(selection, cookie);
}

bool MatchesLearningWord(ITfRange* range, TfEditCookie cookie,
                         std::string_view expected, bool needs_space) {
  if (!AllowsHanjaAt(range, cookie)) return false;
  std::wstring actual;
  if (!ReadHanjaRange(range, cookie, &actual)) return false;
  const bool space = actual.ends_with(L' ');
  if (space) actual.pop_back();
  return (!needs_space || space) && !actual.empty() &&
         std::ranges::all_of(actual, IsHangulSyllable) &&
         actual == Utf8ToWide(expected);
}
#endif  // !GOOGLE_JAPANESE_INPUT_BUILD

HRESULT SetReadingProperties(ITfContext* context, ITfRange* range,
                             const std::string& reading_string_utf8,
                             TfEditCookie write_cookie) {
  HRESULT result = S_OK;

  // Get out the reading property
  wil::com_ptr_nothrow<ITfProperty> reading_property;
  result = context->GetProperty(GUID_PROP_READING, &reading_property);
  if (FAILED(result)) {
    return result;
  }

  const std::wstring& canonical_reading_string =
      StringUtil::KeyToReading(reading_string_utf8);
  wil::unique_variant reading =
      wil::make_variant_bstr_nothrow(canonical_reading_string.c_str());
  return reading_property->SetValue(write_cookie, range, reading.addressof());
}

HRESULT ClearReadingProperties(ITfContext* context, ITfRange* range,
                               TfEditCookie write_cookie) {
  HRESULT result = S_OK;

  // Get out the reading property
  wil::com_ptr_nothrow<ITfProperty> reading_property;
  result = context->GetProperty(GUID_PROP_READING, &reading_property);
  if (FAILED(result)) {
    return result;
  }
  // Clear existing attributes.
  result = reading_property->Clear(write_cookie, range);
  if (FAILED(result)) {
    return result;
  }
  return result;
}

wil::com_ptr_nothrow<ITfComposition> StartCompositionAt(TipTextService* service,
                                                        ITfContext* context,
                                                        TfEditCookie cookie,
                                                        ITfRange* range) {
  auto composition_context = ComQuery<ITfContextComposition>(context);
  if (!composition_context) {
    return nullptr;
  }
  wil::com_ptr_nothrow<ITfComposition> composition;
  if (FAILED(composition_context->StartComposition(
          cookie, range, service->CreateCompositionSink(context).get(),
          &composition))) {
    return nullptr;
  }
  return composition;
}

wil::com_ptr_nothrow<ITfComposition> CreateComposition(
    TipTextService* text_service, ITfContext* context,
    TfEditCookie write_cookie) {
  auto insert_selection = ComQuery<ITfInsertAtSelection>(context);
  if (!insert_selection) {
    return nullptr;
  }
  wil::com_ptr_nothrow<ITfRange> insertion_pos;
  if (FAILED(insert_selection->InsertTextAtSelection(
          write_cookie, TF_IAS_QUERYONLY, nullptr, 0, &insertion_pos))) {
    return nullptr;
  }
  return StartCompositionAt(text_service, context, write_cookie,
                            insertion_pos.get());
}

// Note: Committing a text is a tricky part in TSF/CUAS. Basically it should be
// done as following steps.
//   1. Create a composition (if not exists).
//   2. Replace the text stored in the composition range with the text to be
//      committed. Note that CUAS updates GCS_RESULTCLAUSE and
//      GCS_RESULTREADCLAUSE by using the segment structure of GUID_PROP_READING
//      property. For example, CUAS generates two segments for the following
//      reading text structure.
//        "今日は(きょうは)/晴天(せいてん)"
//   3. Call ITfComposition::ShiftStart to shrink the composition range. Note
//      that the text that is pushed out from the composition range is
//      interpreted as the "committed text".
//   4. Update the caret position explicitly. Note that some applications
//      such as WPF's TextBox do not update the caret position automatically
//      when a composition is committed.
// See also b/8406545 and b/9747361.
wil::com_ptr_nothrow<ITfComposition> CommitText(
    TipTextService* text_service, ITfContext* context,
    TfEditCookie write_cookie, wil::com_ptr_nothrow<ITfComposition> composition,
    const Output& output) {
  if (!composition) {
    composition = CreateComposition(text_service, context, write_cookie);
    if (!composition) {
      return nullptr;
    }
  }

  HRESULT result = S_OK;

  wil::com_ptr_nothrow<ITfRange> composition_range;
  result = composition->GetRange(&composition_range);
  if (FAILED(result)) {
    return nullptr;
  }

  std::wstring composition_text;
  TipRangeUtil::GetText(composition_range.get(), write_cookie,
                        &composition_text);

  // Make sure that |composition_text| begins with |result_text| so that
  // CUAS can generate an appropriate GCS_RESULTREADCLAUSE information.
  // See b/8406545
  const std::wstring result_text = Utf8ToWide(output.result().value());
  if (composition_text.find(result_text) != 0) {
    result = composition_range->SetText(write_cookie, 0, result_text.c_str(),
                                        result_text.size());
    if (FAILED(result)) {
      return nullptr;
    }
    result = SetReadingProperties(context, composition_range.get(),
                                  output.result().key(), write_cookie);
    if (FAILED(result)) {
      return nullptr;
    }
  }

  wil::com_ptr_nothrow<ITfRange> new_composition_start;
  result = composition_range->Clone(&new_composition_start);
  if (FAILED(result)) {
    return nullptr;
  }
  LONG moved = 0;
  result = new_composition_start->ShiftStart(write_cookie, result_text.size(),
                                             &moved, nullptr);
  if (FAILED(result)) {
    return nullptr;
  }
  result = new_composition_start->Collapse(write_cookie, TF_ANCHOR_START);
  if (FAILED(result)) {
    return nullptr;
  }
  result = composition->ShiftStart(write_cookie, new_composition_start.get());
  if (FAILED(result)) {
    return nullptr;
  }
  // We need to update the caret position manually for WPF's TextBox, where
  // caret position is not updated automatically when a composition text is
  // committed by ITfComposition::ShiftStart.
  result = TipRangeUtil::SetSelection(context, write_cookie,
                                      new_composition_start.get(), TF_AE_END);
  if (FAILED(result)) {
    return nullptr;
  }
  return composition;
}

HRESULT SetPreeditSegmentAttributes(TipTextService* text_service,
                                    ITfContext* context,
                                    TfEditCookie write_cookie,
                                    ITfRange* composition_range,
                                    const Preedit& preedit, bool with_reading) {
  // Get out the display attribute property
  wil::com_ptr_nothrow<ITfProperty> display_attribute;
  HRESULT result =
      context->GetProperty(GUID_PROP_ATTRIBUTE, &display_attribute);
  if (FAILED(result)) {
    return result;
  }

  // Get out the reading property
  wil::com_ptr_nothrow<ITfProperty> reading_property;
  if (with_reading) {
    result = context->GetProperty(GUID_PROP_READING, &reading_property);
    if (FAILED(result)) return result;
  }

  // Set each segment's display attribute
  int start = 0;
  int end = 0;
  for (int i = 0; i < preedit.segment_size(); ++i) {
    const Preedit::Segment& segment = preedit.segment(i);
    end = start + WideCharsLen(segment.value());
    const Preedit::Segment::Annotation& annotation = segment.annotation();
    // Korean spacing has no per-segment reading properties. Apply contiguous
    // segments with the same annotation in one TSF property write.
    while (!with_reading && i + 1 < preedit.segment_size() &&
           preedit.segment(i + 1).annotation() == annotation) {
      end += WideCharsLen(preedit.segment(++i).value());
    }
    TfGuidAtom attribute = TF_INVALID_GUIDATOM;
    if (annotation == Preedit::Segment::UNDERLINE) {
      attribute = text_service->input_attribute();
    } else if (annotation == Preedit::Segment::HIGHLIGHT) {
      attribute = text_service->converted_attribute();
    } else {  // mozc::commands::Preedit::Segment::NONE or unknown value
      continue;
    }

    wil::com_ptr_nothrow<ITfRange> segment_range;
    result = composition_range->Clone(&segment_range);
    if (FAILED(result)) {
      return result;
    }
    result = segment_range->Collapse(write_cookie, TF_ANCHOR_START);
    if (FAILED(result)) {
      return result;
    }
    LONG shift = 0;
    result = segment_range->ShiftEnd(write_cookie, end, &shift, nullptr);
    if (FAILED(result)) {
      return result;
    }
    result = segment_range->ShiftStart(write_cookie, start, &shift, nullptr);
    if (FAILED(result)) {
      return result;
    }
    wil::unique_variant var;
    // set the value over the range
    var.vt = VT_I4;
    var.lVal = attribute;
    result = display_attribute->SetValue(write_cookie, segment_range.get(),
                                         var.addressof());
    if (reading_property && segment.has_key()) {
      const std::wstring& reading_string =
          StringUtil::KeyToReading(segment.key());
      wil::unique_variant reading =
          wil::make_variant_bstr_nothrow(reading_string.c_str());
      result = reading_property->SetValue(write_cookie, segment_range.get(),
                                          reading.addressof());
    }
    start = end;
  }

  return S_OK;
}

HRESULT GetPreeditCaret(ITfRange* composition_range, TfEditCookie cookie,
                        std::string_view text, uint32_t cursor,
                        ITfRange** caret) {
  wil::com_ptr_nothrow<ITfRange> range;
  HRESULT result = composition_range->Clone(&range);
  if (FAILED(result)) return result;
  // Preedit cursor offsets are in UTF-32 and TSF shifts in UTF-16.
  const LONG offset = WideCharsLen(Util::Utf8SubString(text, 0, cursor));
  result = range->Collapse(cookie, TF_ANCHOR_START);
  if (FAILED(result)) return result;
  LONG shifted = 0;
  result = range->ShiftEnd(cookie, offset, &shifted, nullptr);
  if (FAILED(result)) return result;
  result = range->ShiftStart(cookie, offset, &shifted, nullptr);
  if (FAILED(result)) return result;
  *caret = range.detach();
  return S_OK;
}

HRESULT UpdateComposition(TipTextService* text_service, ITfContext* context,
                          wil::com_ptr_nothrow<ITfComposition> composition,
                          TfEditCookie write_cookie, const Output& output) {
  HRESULT result = S_OK;

  if (!output.has_preedit()) {
    if (composition) {
      wil::com_ptr_nothrow<ITfRange> composition_range;
      result = composition->GetRange(&composition_range);
      if (FAILED(result)) {
        return result;
      }
      BOOL is_empty = FALSE;
      result = composition_range->IsEmpty(write_cookie, &is_empty);
      if (FAILED(result)) {
        return result;
      }
      if (is_empty != TRUE) {
        std::wstring str;
        TipRangeUtil::GetText(composition_range.get(), write_cookie, &str);
        result = composition_range->SetText(write_cookie, 0, L"", 0);
        if (FAILED(result)) {
          return result;
        }
        result = ClearReadingProperties(context, composition_range.get(),
                                        write_cookie);
        if (FAILED(result)) {
          return result;
        }
      }
      result = composition->EndComposition(write_cookie);
      if (FAILED(result)) {
        return result;
      }
    }
    return S_OK;
  }

  DCHECK(output.has_preedit());

  if (!composition) {
    auto insert_selection = ComQuery<ITfInsertAtSelection>(context);
    if (!insert_selection) {
      return E_FAIL;
    }
    wil::com_ptr_nothrow<ITfRange> insertion_pos;
    result = insert_selection->InsertTextAtSelection(
        write_cookie, TF_IAS_QUERYONLY, nullptr, 0, &insertion_pos);
    if (FAILED(result)) {
      return result;
    }
    composition = CreateComposition(text_service, context, write_cookie);
    if (!composition) {
      return E_FAIL;
    }
  }
  wil::com_ptr_nothrow<ITfRange> composition_range;
  result = composition->GetRange(&composition_range);
  if (FAILED(result)) {
    return result;
  }

  const Preedit& preedit = output.preedit();
  const std::wstring& preedit_text = StringUtil::ComposePreeditText(preedit);
  result = composition_range->SetText(write_cookie, 0, preedit_text.c_str(),
                                      preedit_text.size());
  if (FAILED(result)) {
    return result;
  }

  result = SetPreeditSegmentAttributes(text_service, context, write_cookie,
                                       composition_range.get(), preedit,
                                       /*with_reading=*/true);
  if (FAILED(result)) return result;

  std::string text;
  for (const auto& segment : preedit.segment()) {
    text += segment.value();
  }
  wil::com_ptr_nothrow<ITfRange> caret;
  result = GetPreeditCaret(composition_range.get(), write_cookie, text,
                           preedit.cursor(), &caret);
  if (FAILED(result)) return result;
  return TipRangeUtil::SetSelection(context, write_cookie, caret.get(),
                                    TF_AE_END);
}

HRESULT UpdatePrivateContext(TipTextService* text_service, ITfContext* context,
                             TfEditCookie write_cookie, const Output& output) {
  TipPrivateContext* private_context = text_service->GetPrivateContext(context);
  if (private_context == nullptr) {
    return S_FALSE;
  }
  *private_context->mutable_last_output() = output;
  if (!output.has_status()) {
    return S_FALSE;
  }

  const Status& status = output.status();
  TipInputModeManager* input_mode_manager =
      text_service->GetThreadContext()->GetInputModeManager();
  const TipInputModeManager::NotifyActionSet action_set =
      input_mode_manager->OnReceiveCommand(
          status.activated(), status.comeback_mode(), status.mode());
  if ((action_set & TipInputModeManager::kNotifySystemOpenClose) ==
      TipInputModeManager::kNotifySystemOpenClose) {
    TipStatus::SetIMEOpen(text_service->GetThreadManager(),
                          text_service->GetClientID(),
                          input_mode_manager->GetEffectiveOpenClose());
  }

  if ((action_set & TipInputModeManager::kNotifySystemConversionMode) ==
      TipInputModeManager::kNotifySystemConversionMode) {
    const CompositionMode mozc_mode =
        input_mode_manager->GetEffectiveConversionMode();
    uint32_t native_mode = 0;
    if (ConversionModeUtil::ToNativeMode(
            mozc_mode, private_context->input_behavior().prefer_kana_input,
            &native_mode)) {
      TipStatus::SetInputModeConversion(text_service->GetThreadManager(),
                                        text_service->GetClientID(),
                                        native_mode);
    }
  }
  return S_OK;
}

HRESULT UpdatePreeditAndComposition(TipTextService* text_service,
                                    ITfContext* context,
                                    TfEditCookie write_cookie,
                                    const Output& output) {
  wil::com_ptr_nothrow<ITfComposition> composition =
      TipCompositionUtil::GetComposition(context, write_cookie);

  // Clear the display attributes first.
  // TODO(https://github.com/google/mozc/discussions/1388): Revisit here.
  if (composition) {
    const HRESULT result = TipCompositionUtil::ClearDisplayAttributes(
        context, composition.get(), write_cookie);
    if (FAILED(result)) {
      return result;
    }
  }

  if (output.has_result()) {
    composition = CommitText(text_service, context, write_cookie,
                             std::move(composition), output);
    if (!composition) {
      return E_FAIL;
    }
  }

  return UpdateComposition(text_service, context, std::move(composition),
                           write_cookie, output);
}

HRESULT DoEditSessionInComposition(TipTextService* text_service,
                                   ITfContext* context,
                                   TfEditCookie write_cookie,
                                   const Output& output) {
  const HRESULT result =
      UpdatePrivateContext(text_service, context, write_cookie, output);
  if (FAILED(result)) {
    return result;
  }
  return UpdatePreeditAndComposition(text_service, context, write_cookie,
                                     output);
}

HRESULT DoEditSessionAfterComposition(TipTextService* text_service,
                                      ITfContext* context,
                                      TfEditCookie write_cookie,
                                      const Output& output) {
  return UpdatePrivateContext(text_service, context, write_cookie, output);
}

HRESULT OnEndEditImpl(TipTextService* text_service, ITfContext* context,
                      TfEditCookie write_cookie, ITfEditRecord* edit_record,
                      bool* update_ui) {
  bool dummy_bool = false;
  if (update_ui == nullptr) {
    update_ui = &dummy_bool;
  }
  *update_ui = false;

  HRESULT result = S_OK;

#ifndef GOOGLE_JAPANESE_INPUT_BUILD
  const auto current = GetKoreanState(text_service, context);
  if (current && !current->reconversion_targets.empty()) {
    const auto targets = current->reconversion_targets;
    const auto updates = TipRangeUtil::GetTextUpdates(edit_record);
    for (const auto& weak_target : targets) {
      const auto target = weak_target.lock();
      if (target && target->range &&
          (!updates || std::ranges::any_of(*updates, [&](const auto& changed) {
            return TipRangeUtil::RangesTouch(changed.get(), target->range.get(),
                                             write_cookie);
          }))) {
        target->valid = false;
      }
    }
    std::erase_if(current->reconversion_targets, [](const auto& weak_target) {
      const auto target = weak_target.lock();
      return !target || !target->valid;
    });
  }
  BOOL own_write = FALSE;
  const bool external_edit = current && !current->editing &&
                             (FAILED(context->InWriteSession(
                                  text_service->GetClientID(), &own_write)) ||
                              !own_write);
  if (external_edit) {
    if (current->suggestion_previous_word &&
        TipRangeUtil::EditTouchesRange(
            edit_record, write_cookie,
            current->suggestion_previous_word.get())) {
      current->suggestion_previous_word.reset();
    }
    if (const auto prefix = current->committed_prefix_range;
        prefix && !current->committed_prefix_owned &&
        TipRangeUtil::EditTouchesRange(edit_record, write_cookie,
                                       prefix.get())) {
      current->ClearCommittedPrefix();
      current->CancelSuggestions();
      *update_ui = true;
    }
    if (const auto recent = current->recent_hangul_range;
        recent && TipRangeUtil::EditTouchesRange(edit_record, write_cookie,
                                                 recent.get())) {
      current->ClearRecentHangul();
    }
    if (const auto target = current->hanja_range;
        target && TipRangeUtil::EditTouchesRange(edit_record, write_cookie,
                                                 target.get())) {
      ++current->input_revision;
      current->CancelHanja();
      *update_ui = true;
    }
    BOOL selection_changed = FALSE;
    // A selection notification can follow the text notification for the
    // same edit. The focused-context checks below compare the actual caret.
    if (current->session.HasSuggestions() &&
        (FAILED(edit_record->GetSelectionStatus(&selection_changed)) ||
         (current->suggestion_range &&
          TipRangeUtil::EditTouchesRange(edit_record, write_cookie,
                                         current->suggestion_range.get())))) {
      current->CancelSuggestions();
      *update_ui = true;
    }
    if ((current->hanja_range ||
         (current->edit && current->edit->output.hanja_commit)) &&
        (FAILED(edit_record->GetSelectionStatus(&selection_changed)) ||
         selection_changed)) {
      ++current->input_revision;
      current->CancelHanja();
      *update_ui = true;
    }
  }
  if (TipEditSession::IsFocusedContext(text_service, context))
#endif
  {
    wil::com_ptr_nothrow<ITfRange> selection_range;
    TfActiveSelEnd active_sel_end = TF_AE_NONE;
    result = TipRangeUtil::GetDefaultSelection(
        context, write_cookie, &selection_range, &active_sel_end);
    if (FAILED(result)) {
#ifndef GOOGLE_JAPANESE_INPUT_BUILD
      if (current) {
        ++current->selection_revision;
        if (current->session.suggestion_model()) {
          *update_ui |= current->session.HasSuggestions();
          current->CancelSuggestions();
        }
      }
#endif
      return result;
    }
    std::vector<InputScope> input_scopes;
    result = TipRangeUtil::GetInputScopes(selection_range.get(), write_cookie,
                                          &input_scopes);
    TipInputModeManager* input_mode_manager =
        text_service->GetThreadContext()->GetInputModeManager();
    const auto actions = input_mode_manager->OnChangeInputScope(input_scopes);
    if (actions == TipInputModeManager::kUpdateUI) {
      *update_ui = true;
    }
#ifndef GOOGLE_JAPANESE_INPUT_BUILD
    bool open = TipStatus::IsOpen(text_service->GetThreadManager());
    if (const auto state = GetKoreanState(text_service, context)) {
      if (state->session.HasSuggestions() &&
          (FAILED(result) ||
           !AllowsSuggestionsAt(text_service, context, selection_range.get(),
                                write_cookie) ||
           !IsSuggestionTargetOrOwnedCurrent(*state, selection_range.get(),
                                             write_cookie,
                                             state->session.candidate_reading()))) {
        state->CancelSuggestions();
        *update_ui = true;
      }
      for (const auto& work : state->keys) {
        if (work.action == KoreanNativeKey::Action::kSetMode ||
            work.action == KoreanNativeKey::Action::kModeChanged) {
          open = input_mode_manager->GetTsfOpenClose();
          break;
        }
      }
    }
    if (input_mode_manager->OnChangeKoreanOpenClose(open) ==
        TipInputModeManager::kUpdateUI) {
      *update_ui = true;
    }
#endif
    // If the indicator is visible, update UI just in case.
    if (input_mode_manager->IsIndicatorVisible()) {
      *update_ui = true;
    }
  }

#ifndef GOOGLE_JAPANESE_INPUT_BUILD
  auto state = GetKoreanState(text_service, context);
  auto composition = state ? state->composition : nullptr;
  if (state && state->abandoned) {
    return S_OK;
  }
  if (state && !state->editing && !state->pending_caret) {
    if (state->session.HasHanja() && !state->edit) {
      wil::com_ptr_nothrow<ITfRange> selection;
      TfActiveSelEnd end = TF_AE_NONE;
      if (FAILED(TipRangeUtil::GetDefaultSelection(context, write_cookie,
                                                   &selection, &end)) ||
          !AllowsHanjaAt(selection.get(), write_cookie) ||
          !IsHanjaTargetCurrent(*state, selection.get(), write_cookie)) {
        state->CancelHanja();
        ++state->input_revision;
        *update_ui = true;
      }
    }
    BOOL moved = FALSE;
    const HRESULT selection_status = edit_record->GetSelectionStatus(&moved);
    if (FAILED(selection_status) || moved) {
      // Queued spacing edits and selection-bound host candidates must use the
      // selection they started with, even if this notification is unreadable.
      ++state->selection_revision;
    }
    if (SUCCEEDED(selection_status) && moved) {
      wil::com_ptr_nothrow<ITfRange> selection;
      TfActiveSelEnd active_end = TF_AE_NONE;
      if (SUCCEEDED(TipRangeUtil::GetDefaultSelection(
              context, write_cookie, &selection, &active_end)) &&
          (!state->last_caret ||
           !TipRangeUtil::IsRangeCovered(write_cookie, selection.get(),
                                         state->last_caret.get()))) {
        ++state->input_revision;
        state->ClearRecentHangul();
        if (external_edit) {
          state->CancelSuggestions();
        }
        // The host moved the caret while a retry was pending. Retain the
        // text already visible in the original range and discard stale work.
        if (state->edit) {
          if (TipEditSessionImpl::UsesCommitOnlyKoreanInput(context) &&
              state->session.HeldWordMode() && state->session.IsComposing() &&
              !state->edit->applied_text()) {
            // The write never reached the store. Keep the unwritten word, but
            // cancel the boundary key instead of applying it again at the new
            // caret or replaying it ahead of the word.
            state->AbandonFailedHeldEdit();
            if (!state->keys.empty()) {
              state->keys.pop_front();
            }
            if (!state->keys.empty()) text_service->PostKoreanWork();
            return S_OK;
          }
          state->edit.reset();
          state->preedit_start.reset();
          state->session.Reset();
          return TipEditSession::SubmitAsync(text_service, context) ? S_OK
                                                                    : E_FAIL;
        }
      }
    }
  }
  if (external_edit && state && !composition && !state->edit &&
      !state->close.pending && !state->session.HasHanja() &&
      TipStatus::IsOpen(text_service->GetThreadManager()) &&
      TipEditSession::IsFocusedContext(text_service, context)) {
    const auto* model = state->session.suggestion_model();
    if (model && (model->options().number || model->options().date)) {
      wil::com_ptr_nothrow<ITfRange> caret;
      TfActiveSelEnd end = TF_AE_NONE;
      std::wstring word;
      if (SUCCEEDED(TipRangeUtil::GetDefaultSelection(context, write_cookie,
                                                      &caret, &end)) &&
          AllowsSuggestionsAt(text_service, context, caret.get(),
                              write_cookie)) {
        std::wstring tail;
        if (!ReadHanjaNeighbor(caret.get(), write_cookie, TF_ANCHOR_START,
                               &tail) ||
            tail.empty() || tail.back() < L'0' || tail.back() > L'9') {
          return S_OK;
        }
        const auto target =
            ReadSuggestionToken(caret.get(), write_cookie, &word);
        if (target &&
            TipRangeUtil::EditTouchesRange(edit_record, write_cookie,
                                           target.get()) &&
            state->session.SuggestNumberOrDate(WideToUtf8(word))) {
          state->suggestion_focus_revision =
              text_service->GetThreadContext()->GetFocusRevision();
          if (!SetSuggestionTarget(*state, caret.get(), target.get(),
                                   write_cookie)) {
            state->CancelSuggestions();
          } else {
            // Text stores can report the caret separately after the text
            // edit. The follow-up notification can describe the same caret.
            state->last_caret = std::move(caret);
          }
          *update_ui = true;
        }
      }
    }
  }
  if (state && (state->editing || state->edit)) {
    return S_OK;
  }
  if (composition && TipEditSession::IsFocusedContext(text_service, context) &&
      !text_service->GetThreadContext()
           ->GetInputModeManager()
           ->GetEffectiveOpenClose()) {
    return TipEditSession::SubmitAsync(text_service, context) ? S_OK : E_FAIL;
  }
#else
  wil::com_ptr_nothrow<ITfComposition> composition =
      TipCompositionUtil::GetComposition(context, write_cookie);
#endif
  if (!composition) {
    // Nothing to do.
    return S_OK;
  }

  wil::com_ptr_nothrow<ITfRange> composition_range;
  result = composition->GetRange(&composition_range);
  if (FAILED(result)) {
    return result;
  }

  BOOL selection_changed = FALSE;
  result = edit_record->GetSelectionStatus(&selection_changed);
  if (FAILED(result)) {
    return result;
  }
  if (selection_changed) {
    // When the selection is changed, make sure the new selection range is
    // covered by the composition range. Otherwise, terminate the composition.
    wil::com_ptr_nothrow<ITfRange> selected_range;
    TfActiveSelEnd active_sel_end = TF_AE_NONE;
    result = TipRangeUtil::GetDefaultSelection(
        context, write_cookie, &selected_range, &active_sel_end);
    if (FAILED(result)) {
      return result;
    }
#ifndef GOOGLE_JAPANESE_INPUT_BUILD
    wil::com_ptr_nothrow<ITfRange> caret =
        state && state->session.HasNoSpacePreedit() ? state->last_caret
                                                    : nullptr;
    if (!caret) {
      result = composition_range->Clone(&caret);
      if (FAILED(result)) {
        return result;
      }
      result = caret->Collapse(write_cookie, TF_ANCHOR_END);
      if (FAILED(result)) {
        return result;
      }
    }
    ITfRange* allowed_selection = caret.get();
#else
    ITfRange* allowed_selection = composition_range.get();
#endif
    if (!TipRangeUtil::IsRangeCovered(write_cookie, selected_range.get(),
                                      allowed_selection)) {
      // We enqueue another edit session to sync the composition state between
      // the application and Mozc server because we are already in
      // ITfTextEditSink::OnEndEdit and some operations (e.g.,
      // ITfComposition::EndComposition) result in failure in this edit
      // session.
      if (!TipEditSession::SubmitAsync(text_service, context)) {
        return E_FAIL;
      }
      // Cancels further operations.
      return S_OK;
    }
  }

#ifndef GOOGLE_JAPANESE_INPUT_BUILD
  if (state) {
    std::wstring displayed;
    if (SUCCEEDED(TipRangeUtil::GetText(composition_range.get(), write_cookie,
                                        &displayed)) &&
        displayed != Utf8ToWide(state->session.Preedit())) {
      return TipEditSession::SubmitAsync(text_service, context) ? S_OK : E_FAIL;
    }
  }
#endif

  BOOL is_empty = FALSE;
  result = composition_range->IsEmpty(write_cookie, &is_empty);
  if (FAILED(result)) {
    return result;
  }
  if (is_empty) {
    // When the composition range is empty, we assume the composition is
    // canceled by the application or something. Actually CUAS does this when
    // it receives NI_COMPOSITIONSTR/CPS_CANCEL. You can see this as Excel's
    // auto-completion. If this happens, send REVERT command to the server to
    // keep the state consistent. See b/1793331 for details.

    // We enqueue another edit session to sync the composition state between
    // the application and Mozc server because we are already in
    // ITfTextEditSink::OnEndEdit and some operations (e.g.,
    // ITfComposition::EndComposition) result in failure in this edit session.
#ifndef GOOGLE_JAPANESE_INPUT_BUILD
    return TipEditSession::SubmitAsync(text_service, context) ? S_OK : E_FAIL;
#else
    return TipEditSession::CancelCompositionAsync(text_service, context)
               ? S_OK
               : E_FAIL;
#endif
  }
  return S_OK;
}

}  // namespace

bool TipEditSessionImpl::UsesCommitOnlyKoreanInput(ITfContext* context) {
  // Transitory-extension and CUAS-emulated contexts lose composition ranges
  // between edit sessions even when a full virtual document exists. A native
  // transitory store with no parent compartment or CUAS marker, like Chromium,
  // can keep live composition.
  const auto kind = TipTransitoryExtension::Classify(context);
  return kind == TipTransitoryExtension::Kind::kTransitoryExtension ||
         kind == TipTransitoryExtension::Kind::kLegacyEmulated;
}

HWND TipEditSessionImpl::GetAttachedWindow(ITfContext* context) {
  wil::com_ptr_nothrow<ITfContextView> view;
  HWND window = nullptr;
  if (!context || FAILED(context->GetActiveView(&view)) || !view ||
      FAILED(view->GetWnd(&window))) {
    return nullptr;
  }
  return window;
}

HRESULT TipEditSessionImpl::OnEndEdit(TipTextService* text_service,
                                      ITfContext* context,
                                      TfEditCookie write_cookie,
                                      ITfEditRecord* edit_record) {
  bool update_ui = false;
  const HRESULT result = OnEndEditImpl(text_service, context, write_cookie,
                                       edit_record, &update_ui);
  if (update_ui) {
#ifndef GOOGLE_JAPANESE_INPUT_BUILD
    text_service->PostUIUpdateMessage();
#else
    TipEditSessionImpl::UpdateUI(text_service, context, write_cookie);
#endif
  }
  return result;
}

HRESULT TipEditSessionImpl::OnCompositionTerminated(
    TipTextService* text_service, ITfContext* context,
    ITfComposition* composition, TfEditCookie write_cookie) {
  if (text_service == nullptr) {
    return E_FAIL;
  }
  if (context == nullptr) {
    return E_FAIL;
  }

#ifndef GOOGLE_JAPANESE_INPUT_BUILD
  auto state = GetKoreanState(text_service, context);
  if (!state) {
    return S_OK;
  }
  if (!SameComposition(composition, state->composition.get())) {
    if (state->starting && !state->composition) {
      state->ended_during_start = composition;
    }
    return S_OK;
  }
  if (!state->ending) {
    // An external end keeps the text already delivered to the store.
    ++state->revision;
    state->composition.reset();
    state->preedit_start.reset();
    state->pending_caret.reset();
    state->edit.reset();
    const bool had_candidates = state->session.candidates() != nullptr;
    state->CancelHanja();
    state->CancelSuggestions();
    state->ClearRecentHangul();
    state->ClearCommittedPrefix();
    state->session.Reset();
    if (had_candidates) {
      text_service->PostUIUpdateMessage();
    }
    state->abandoned = false;
    state->close = {};
  }
  return composition ? TipCompositionUtil::ClearDisplayAttributes(
                           context, composition, write_cookie)
                     : S_OK;
#endif

  // Clear the display attributes first.
  // TODO(https://github.com/google/mozc/discussions/1388): Revisit here.
  if (composition) {
    const HRESULT result = TipCompositionUtil::ClearDisplayAttributes(
        context, composition, write_cookie);
    if (FAILED(result)) {
      return result;
    }
  }

  SessionCommand command;
  command.set_type(SessionCommand::SUBMIT);
  Output output;
  TipPrivateContext* private_context = text_service->GetPrivateContext(context);
  if (private_context == nullptr) {
    return E_FAIL;
  }
  if (!private_context->GetClient()->SendCommand(command, &output)) {
    return E_FAIL;
  }
  const HRESULT result = DoEditSessionAfterComposition(text_service, context,
                                                       write_cookie, output);
  UpdateUI(text_service, context, write_cookie);
  return result;
}

HRESULT TipEditSessionImpl::UpdateContext(TipTextService* text_service,
                                          ITfContext* context,
                                          TfEditCookie write_cookie,
                                          const commands::Output& output) {
#ifndef GOOGLE_JAPANESE_INPUT_BUILD
  return S_FALSE;
#endif
  const HRESULT result =
      DoEditSessionInComposition(text_service, context, write_cookie, output);
  UpdateUI(text_service, context, write_cookie);
  return result;
}

bool TipEditSessionImpl::CanShowKoreanSuggestion(TipTextService* service,
                                                 ITfContext* context,
                                                 TfEditCookie cookie) {
#ifndef GOOGLE_JAPANESE_INPUT_BUILD
  auto state = GetKoreanState(service, context);
  if (!state || !state->session.HasSuggestions() || state->close.pending ||
      state->retired ||
      state->suggestion_focus_revision !=
          service->GetThreadContext()->GetFocusRevision() ||
      (TipStatus::IsOpen(service->GetThreadManager()) ==
       state->session.SuggestionIsRepair())) {
    return false;
  }
  wil::com_ptr_nothrow<ITfRange> caret;
  TfActiveSelEnd end = TF_AE_NONE;
  return SUCCEEDED(TipRangeUtil::GetDefaultSelection(context, cookie, &caret,
                                                     &end)) &&
         AllowsSuggestionsAt(service, context, caret.get(), cookie) &&
         IsSuggestionTargetOrOwnedCurrent(*state, caret.get(), cookie,
                                          state->session.candidate_reading());
#else
  return false;
#endif
}

void TipEditSessionImpl::RefreshKoreanSuggestions(TipTextService* service,
                                                  ITfContext* context,
                                                  TfEditCookie cookie) {
#ifndef GOOGLE_JAPANESE_INPUT_BUILD
  auto state = GetKoreanState(service, context);
  if (!state || !state->pending_suggestion) return;
  const auto pending = std::exchange(state->pending_suggestion, std::nullopt);
  wil::com_ptr_nothrow<ITfRange> caret;
  TfActiveSelEnd end = TF_AE_NONE;
  const bool got_caret = SUCCEEDED(
      TipRangeUtil::GetDefaultSelection(context, cookie, &caret, &end));
  const bool use_owned_caret =
      TipEditSessionImpl::UsesCommitOnlyKoreanInput(context) &&
      !state->composition && pending->caret && !state->last_caret;
  const auto& expected_caret =
      use_owned_caret ? pending->caret : state->last_caret;
  const bool same_caret =
      got_caret && SameRange(caret.get(), expected_caret.get(), cookie);
  const bool allows_caret =
      same_caret && AllowsSuggestionsAt(service, context, caret.get(), cookie);
  if (state->close.pending || state->retired || state->edit ||
      state->input_revision != pending->input_revision ||
      pending->focus_revision !=
          service->GetThreadContext()->GetFocusRevision() ||
      !TipStatus::IsOpen(service->GetThreadManager()) ||
      !TipEditSession::IsFocusedContext(service, context) ||
      !got_caret || !same_caret || !allows_caret) {
    state->CancelSuggestions();
    return;
  }
  state->session.RefreshSuggestions(pending->query, pending->preedit,
                                    pending->word);
  state->suggestion_focus_revision = pending->focus_revision;
  PublishCompositionSuggestion(context, *state, cookie, caret.get());
#endif
}

#ifndef GOOGLE_JAPANESE_INPUT_BUILD
struct SpacingDiff {
  LONG start;
  LONG before;
  LONG after;
};

// shortcut: Chrome replaces through the target end for partial TSF writes;
// use one whole-range write there until other affected embedders are known.
std::optional<bool> g_chromium_process_for_testing;

bool IsChromiumProcess() {
  if (g_chromium_process_for_testing) return *g_chromium_process_for_testing;
  wchar_t path[MAX_PATH] = {};
  const DWORD length = GetModuleFileNameW(nullptr, path, std::size(path));
  if (!length || length >= std::size(path)) return false;
  const wchar_t* name = wcsrchr(path, L'\\');
  name = name ? name + 1 : path;
  return _wcsicmp(name, L"chrome.exe") == 0;
}

HRESULT ReplaceSpacingDifferences(ITfRange* target, TfEditCookie cookie,
                                  std::wstring_view original,
                                  std::wstring_view replacement,
                                  bool whole_range) {
  std::vector<SpacingDiff> diffs;
  size_t i = 0;
  size_t j = 0;
  while (i < original.size() || j < replacement.size()) {
    if (i < original.size() && j < replacement.size() &&
        original[i] == replacement[j]) {
      ++i;
      ++j;
    } else if (j < replacement.size() && replacement[j] == L' ') {
      const size_t end = std::min(replacement.find_first_not_of(L' ', j),
                                  replacement.size());
      diffs.push_back(
          {static_cast<LONG>(i), 0, static_cast<LONG>(end - j)});
      j = end;
    } else if (i < original.size() && original[i] == L' ') {
      const size_t end =
          std::min(original.find_first_not_of(L' ', i), original.size());
      diffs.push_back(
          {static_cast<LONG>(i), static_cast<LONG>(end - i), 0});
      i = end;
    } else {
      return E_INVALIDARG;
    }
  }
  if (diffs.empty()) return S_OK;
  if (whole_range) {
    // Build the result from the original text so characters other than spaces
    // are never replaced, then make one correction write.
    std::wstring text(original);
    for (auto it = diffs.rbegin(); it != diffs.rend(); ++it) {
      if (it->before < 0 || it->start < 0 ||
          static_cast<size_t>(it->start) + it->before > text.size()) {
        return E_INVALIDARG;
      }
      text.replace(it->start, it->before,
                   static_cast<size_t>(it->after), L' ');
    }
    return target->SetText(cookie, TF_ST_CORRECTION, text.data(),
                           text.size());
  }
  const auto apply = [&](LONG start, LONG length, LONG spaces) -> HRESULT {
    wil::com_ptr_nothrow<ITfRange> range;
    if (FAILED(target->Clone(&range))) return E_FAIL;
    bool positioned = false;
    if (const auto target_acp = ComQuery<ITfRangeACP>(target)) {
      LONG base = 0;
      LONG target_length = 0;
      const auto range_acp = ComQuery<ITfRangeACP>(range.get());
      if (range_acp &&
          SUCCEEDED(target_acp->GetExtent(&base, &target_length))) {
        positioned = SUCCEEDED(range_acp->SetExtent(base + start, length));
      }
    }
    if (!positioned) {
      LONG shifted = 0;
      if (FAILED(range->Collapse(cookie, TF_ANCHOR_START)) ||
          FAILED(range->ShiftEnd(cookie, start + length, &shifted, nullptr)) ||
          shifted != start + length ||
          FAILED(range->ShiftStart(cookie, start, &shifted, nullptr)) ||
          shifted != start) {
        return E_FAIL;
      }
    }
    const std::wstring text(spaces, L' ');
    return range->SetText(cookie, TF_ST_CORRECTION, text.data(), text.size());
  };
  // Apply from back to front so earlier UTF-16 offsets stay invariant.
  // Keep the applied diffs so a failure can unwind them LIFO: undoing the
  // most recently applied diff first restores the coordinates of the ones
  // still applied.
  std::vector<const SpacingDiff*> applied;
  for (auto it = diffs.rbegin(); it != diffs.rend(); ++it) {
    const HRESULT hr = apply(it->start, it->before, it->after);
    if (FAILED(hr)) {
      for (auto undo = applied.rbegin(); undo != applied.rend(); ++undo) {
        if (FAILED(apply((*undo)->start, (*undo)->after, (*undo)->before))) {
          break;
        }
      }
      return hr;
    }
    applied.push_back(&*it);
  }
  return S_OK;
}

void TipEditSessionImpl::SetKoreanSpacingChromiumForTesting(
    std::optional<bool> chromium) {
  g_chromium_process_for_testing = chromium;
}

HRESULT TipEditSessionImpl::ReconvertKorean(
    TipTextService* service, ITfContext* context, TfEditCookie cookie,
    ITfRange* input, KoreanReconversion* result, bool spacing_key,
    const KoreanReconversionTarget* query) {
  auto state = GetKoreanState(service, context);
  if (!input || !state ||
      !CanReconvertKorean(service, context, cookie, *state, spacing_key)) {
    return S_FALSE;
  }
  const int32_t focus = service->GetThreadContext()->GetFocusRevision();
  const uint64_t revision = state->revision;
  const uint64_t input_revision = state->input_revision;
  const uint64_t selection_revision = state->selection_revision;
  wil::com_ptr_nothrow<ITfRange> target;
  std::wstring original;
  BOOL empty = FALSE;
  if (FAILED(input->IsEmpty(cookie, &empty))) {
    return S_FALSE;
  }

  KoreanSession next = state->session;
  bool spacing = false;
  size_t spacing_units = 0;
  if ((spacing_key || next.NoSpaceMode()) && SUCCEEDED(input->Clone(&target)) &&
      (!empty ||
       (AllowsSpacingReconversionAt(target.get(), cookie) &&
        ExtendHanjaWord(target.get(), cookie, TF_ANCHOR_START, 0,
                        AllowsSpacingReconversionAt, /*spacing=*/true,
                        &spacing_units) &&
        ExtendHanjaWord(target.get(), cookie, TF_ANCHOR_END, spacing_units,
                        AllowsSpacingReconversionAt, /*spacing=*/true))) &&
      ReadSpacingTarget(target.get(), cookie, &original)) {
    spacing = next.StartSpacingReconversion(WideToUtf8(original));
  }
  if (!spacing) {
    if (spacing_key) return S_FALSE;
    target.reset();
    if (FAILED(input->Clone(&target)) ||
        (empty &&
         (!AllowsHostHanjaAt(target.get(), cookie) ||
          !ExtendHanjaWord(target.get(), cookie, TF_ANCHOR_START, 0,
                           AllowsHostHanjaAt) ||
          !ExtendHanjaWordRight(target.get(), cookie, AllowsHostHanjaAt))) ||
        !ReadHanjaTarget(target.get(), cookie, &original, AllowsHostHanjaAt)) {
      return S_FALSE;
    }
  }

  // Host reconversion can be called speculatively. Read the target and its
  // boundary scalars, and use the normal dictionary and morphology ordering.
  const std::string reading = WideToUtf8(original);
  if (!spacing) {
    const auto tables = service->GetKoreanHanjaTables();
    const KoreanSession::HanjaRequest request{.reading = reading,
                                              .dictionary = tables.dictionary,
                                              .symbols = tables.symbols,
                                              .managed_history = true};
    next.SendKey({.kind = KoreanSession::Key::Kind::kHanja}, true, &request);
  }
  if (!next.HasHanja()) return S_FALSE;

  wil::com_ptr_nothrow<ITfRange> selection;
  TfActiveSelEnd end = TF_AE_NONE;
  const HRESULT selection_hr =
      TipRangeUtil::GetDefaultSelection(context, cookie, &selection, &end);
  if (FAILED(selection_hr) ||
      (spacing_key && !SameRange(input, selection.get(), cookie)) ||
      (!spacing_key && !result &&
       !(spacing ? AllowsSpacingReconversionAt(selection.get(), cookie)
                 : AllowsHanjaAt(selection.get(), cookie)))) {
    return S_FALSE;
  }
  const bool matches_query =
      query && query->selection &&
      (query->range.get() == input ||
       SameRange(query->range.get(), input, cookie));
  if (matches_query &&
      (!query->valid || query->selection_revision != selection_revision ||
       !SameRange(query->selection.get(), selection.get(), cookie))) {
    return S_FALSE;
  }
  if (!CanReconvertKorean(service, context, cookie, *state, spacing_key) ||
      GetKoreanState(service, context) != state ||
      state->revision != revision || state->input_revision != input_revision ||
      state->selection_revision != selection_revision ||
      service->GetThreadContext()->GetFocusRevision() != focus) {
    return S_FALSE;
  }

  if (result) {
    wil::com_ptr_nothrow<ITfRange> bound_selection;
    if (matches_query || SameRange(input, selection.get(), cookie)) {
      bound_selection = std::move(selection);
    }
    const auto span = next.HanjaCandidateSpan();
    *result = {
        .target = std::make_shared<KoreanReconversionTarget>(
            KoreanReconversionTarget{std::move(target),
                                     std::move(bound_selection),
                                     selection_revision}),
        .original = std::move(original),
        .prefix_units = static_cast<LONG>(
            Utf8ToWide(std::string_view(reading).substr(0, span.begin)).size()),
        .suffix_units = static_cast<LONG>(
            Utf8ToWide(std::string_view(reading).substr(span.end)).size()),
        .spacing = spacing,
        .expanded_caret = empty != FALSE,
        .focus_revision = focus,
        .state = state};
    for (const auto& row : *next.candidates()) {
      result->replacements.push_back(Utf8ToWide(row.text));
    }
    std::erase_if(state->reconversion_targets,
                  [](const auto& target) { return target.expired(); });
    state->reconversion_targets.push_back(result->target);
  } else {
    state->CancelSuggestions();
    state->session = std::move(next);
    state->hanja_range = std::move(target);
    state->hanja_selection = std::move(selection);
    state->hanja_original = std::move(original);
    state->hanja_focus_revision = focus;
    state->hanja_from_host = true;
    UpdateUI(service, context, cookie);
  }
  return S_OK;
}

HRESULT TipEditSessionImpl::FinalizeKoreanReconversion(
    TipTextService* service, ITfContext* context, TfEditCookie cookie,
    const KoreanReconversion& result, size_t index) {
  const auto state = result.state.lock();
  const auto is_current = [&] {
    return result.target->valid && GetKoreanState(service, context) == state &&
           service->GetThreadContext()->GetFocusRevision() ==
               result.focus_revision &&
           (!result.target->selection ||
            state->selection_revision == result.target->selection_revision);
  };
  const auto selection_is_current = [&] {
    if (!result.target->selection) return true;
    wil::com_ptr_nothrow<ITfRange> selection;
    return SUCCEEDED(TipRangeUtil::GetDefaultSelection(context, cookie,
                                                       &selection, nullptr)) &&
           SameRange(selection.get(), result.target->selection.get(), cookie);
  };
  std::wstring original;
  if (!state || !is_current() ||
      !CanReconvertKorean(service, context, cookie, *state) ||
      !selection_is_current() ||
      !(result.spacing
            ? ReadSpacingTarget(result.target->range.get(), cookie, &original)
            : ReadHanjaTarget(result.target->range.get(), cookie, &original,
                              AllowsHostHanjaAt)) ||
      original != result.original) {
    return S_FALSE;
  }
  const auto& replacement = result.replacements[index];
  const size_t length =
      original.size() - result.prefix_units - result.suffix_units;
  if (std::wstring_view(original).substr(result.prefix_units, length) ==
      replacement) {
    return S_OK;
  }
  auto target = result.spacing ? result.target->range
                               : HanjaReplacementRange(
                                     result.target->range.get(), cookie,
                                     result.prefix_units, result.suffix_units);
  if (!target || !selection_is_current() || !is_current()) return S_FALSE;
  return result.spacing
             ? ReplaceSpacingDifferences(target.get(), cookie, original,
                                         replacement, /*whole_range=*/false)
             : target->SetText(cookie, 0, replacement.data(),
                               replacement.size());
}

HRESULT TipEditSessionImpl::StartParentSpacingReconversion(
    TipTextService* service, ITfContext* child_context,
    ITfContext* parent_context, TfEditCookie cookie,
    const std::shared_ptr<KoreanContextState>& state) {
  if (!service || !child_context || !parent_context || !state ||
      GetKoreanState(service, child_context) != state ||
      !state->parent_spacing_probe_pending ||
      state->pending_parent_spacing_write || !state->keys.empty() ||
      state->editing || state->edit || state->close.pending ||
      state->composition || state->session.IsComposing() ||
      state->input_revision != state->parent_spacing_input_revision ||
      (state->parent_spacing_selection_revision &&
       state->selection_revision !=
           *state->parent_spacing_selection_revision) ||
      service->GetThreadContext()->GetFocusRevision() !=
          state->parent_spacing_focus_revision ||
      !TipEditSession::IsFocusedContext(service, child_context)) {
    return S_FALSE;
  }
  // A transitory context can be re-attached to another control without a focus
  // event. Re-derive the parent now: a compartment value that changed after
  // the key arrived must make this probe fail rather than target stale text.
  const auto attached_parent =
      TipTransitoryExtension::AsFullContext(child_context);
  if (!attached_parent || attached_parent.get() != parent_context) {
    return S_FALSE;
  }
  TF_STATUS status = {};
  if (FAILED(parent_context->GetStatus(&status)) ||
      (status.dwDynamicFlags & TF_SD_READONLY) ||
      !HasNoComposition(parent_context, cookie)) {
    return S_FALSE;
  }
  wil::com_ptr_nothrow<ITfRange> selection;
  TfActiveSelEnd active_end = TF_AE_NONE;
  if (FAILED(TipRangeUtil::GetDefaultSelection(parent_context, cookie,
                                               &selection, &active_end)) ||
      !selection) {
    return S_FALSE;
  }
  BOOL empty = FALSE;
  wil::com_ptr_nothrow<ITfRange> target;
  std::wstring original;
  size_t spacing_units = 0;
  if (FAILED(selection->IsEmpty(cookie, &empty)) ||
      FAILED(selection->Clone(&target)) ||
      (empty &&
       (!AllowsSpacingReconversionAt(target.get(), cookie) ||
        !ExtendHanjaWord(target.get(), cookie, TF_ANCHOR_START, 0,
                         AllowsSpacingReconversionAt, /*spacing=*/true,
                         &spacing_units) ||
        !ExtendHanjaWord(target.get(), cookie, TF_ANCHOR_END, spacing_units,
                         AllowsSpacingReconversionAt, /*spacing=*/true))) ||
      !ReadSpacingTarget(target.get(), cookie, &original)) {
    return S_FALSE;
  }
  KoreanSession next = state->session;
  if (!next.StartSpacingReconversion(WideToUtf8(original)) ||
      !next.HasHanja()) {
    return S_FALSE;
  }
  const auto parent_ref = ComQuery<ITfContext>(parent_context);
  if (!parent_ref || !target || !selection) {
    return S_FALSE;
  }
  state->CancelHanja();
  state->ClearPendingParentSpacing();
  state->CancelSuggestions();
  state->session = std::move(next);
  // The candidate list is anchored to the active child. The parent range is an
  // edit destination only, so it is kept out of |hanja_range| where the
  // child-cookie paths could reach it.
  state->hanja_range.reset();
  state->hanja_selection.reset();
  state->pending_parent_spacing_range = std::move(target);
  state->pending_parent_spacing_selection = std::move(selection);
  state->pending_parent_spacing_context = std::move(parent_ref);
  state->hanja_original = std::move(original);
  state->hanja_committed_units = 0;
  state->hanja_from_unwritten_preedit = false;
  state->hanja_from_composition = false;
  state->hanja_focus_revision =
      service->GetThreadContext()->GetFocusRevision();
  state->hanja_from_host = true;
  state->hanja_spacing_from_parent = true;
  service->PostUIUpdateMessage();
  return S_OK;
}

HRESULT TipEditSessionImpl::ApplyParentSpacingReconversion(
    TipTextService* service, ITfContext* child_context,
    ITfContext* parent_context, TfEditCookie cookie,
    const std::shared_ptr<KoreanContextState>& state) {
  if (!service || !child_context || !parent_context || !state ||
      GetKoreanState(service, child_context) != state ||
      !state->pending_parent_spacing_write ||
      state->pending_parent_spacing_replacement.empty() ||
      !state->pending_parent_spacing_range ||
      service->GetThreadContext()->GetFocusRevision() !=
          state->pending_parent_spacing_focus_revision ||
      !TipEditSession::IsFocusedContext(service, child_context)) {
    return S_FALSE;
  }
  // The write is allowed only while the child still resolves to the exact
  // parent that owns the pending range. Nothing from the probe session is
  // carried over except the range objects, which are re-read and re-verified
  // with the fresh |cookie| below.
  if (!state->pending_parent_spacing_context ||
      state->pending_parent_spacing_context.get() != parent_context) {
    return S_FALSE;
  }
  const auto attached_parent =
      TipTransitoryExtension::AsFullContext(child_context);
  if (!attached_parent || attached_parent.get() != parent_context) {
    return S_FALSE;
  }
  TF_STATUS status = {};
  std::wstring original;
  wil::com_ptr_nothrow<ITfRange> selection;
  const HRESULT status_hr = parent_context->GetStatus(&status);
  const bool nocomp = HasNoComposition(parent_context, cookie);
  const HRESULT sel_hr = TipRangeUtil::GetDefaultSelection(
      parent_context, cookie, &selection, nullptr);
  const bool same_sel =
      !state->pending_parent_spacing_selection ||
      SameRange(selection.get(),
                state->pending_parent_spacing_selection.get(), cookie);
  const bool read_target = ReadSpacingTarget(
      state->pending_parent_spacing_range.get(), cookie, &original);
  if (FAILED(status_hr) || (status.dwDynamicFlags & TF_SD_READONLY) ||
      !nocomp || FAILED(sel_hr) || !same_sel || !read_target ||
      original != state->pending_parent_spacing_original) {
    return S_FALSE;
  }
  const std::wstring& replacement = state->pending_parent_spacing_replacement;
  HRESULT result = S_OK;
  if (replacement != original) {
    result = ReplaceSpacingDifferences(
        state->pending_parent_spacing_range.get(), cookie, original,
        replacement, /*whole_range=*/false);
  }
  if (SUCCEEDED(result)) {
    state->pending_parent_spacing_replacement.clear();
    state->pending_parent_spacing_original.clear();
    state->pending_parent_spacing_range.reset();
    state->pending_parent_spacing_selection.reset();
    state->pending_parent_spacing_write = false;
  }
  return result;
}

HRESULT TipEditSessionImpl::ApplyParentHanjaReplacement(
    TipTextService* service, ITfContext* child_context,
    ITfContext* parent_context, TfEditCookie cookie,
    const std::shared_ptr<KoreanContextState>& state) {
  if (!service || !child_context || !parent_context || !state ||
      GetKoreanState(service, child_context) != state ||
      !state->pending_parent_hanja_write ||
      state->pending_parent_hanja_replacement.empty() ||
      state->pending_parent_hanja_units <= 0 ||
      service->GetThreadContext()->GetFocusRevision() !=
          state->pending_parent_hanja_focus_revision ||
      state->input_revision != state->pending_parent_hanja_input_revision ||
      (state->pending_parent_hanja_selection_revision &&
       state->selection_revision !=
           *state->pending_parent_hanja_selection_revision) ||
      !TipEditSession::IsFocusedContext(service, child_context)) {
    return S_FALSE;
  }
  const auto attached_parent =
      TipTransitoryExtension::AsFullContext(child_context);
  if (!state->pending_parent_hanja_context ||
      state->pending_parent_hanja_context.get() != parent_context ||
      !attached_parent || attached_parent.get() != parent_context) {
    return S_FALSE;
  }
  TF_STATUS status = {};
  if (FAILED(parent_context->GetStatus(&status)) ||
      (status.dwDynamicFlags & TF_SD_READONLY) ||
      !HasNoComposition(parent_context, cookie)) {
    return S_FALSE;
  }
  wil::com_ptr_nothrow<ITfRange> selection;
  TfActiveSelEnd active_end = TF_AE_NONE;
  wil::com_ptr_nothrow<ITfRange> target;
  LONG shifted = 0;
  std::wstring original;
  if (FAILED(TipRangeUtil::GetDefaultSelection(parent_context, cookie,
                                               &selection, &active_end)) ||
      !selection || FAILED(selection->Clone(&target)) ||
      FAILED(target->ShiftStart(
          cookie, -state->pending_parent_hanja_units, &shifted, nullptr)) ||
      shifted != -state->pending_parent_hanja_units ||
      !AllowsHanjaAt(target.get(), cookie) ||
      !ReadHanjaRange(target.get(), cookie, &original) ||
      original != state->pending_parent_hanja_original) {
    return S_FALSE;
  }
  const std::wstring& replacement = state->pending_parent_hanja_replacement;
  HRESULT result = target->SetText(cookie, TF_ST_CORRECTION, replacement.data(),
                                   replacement.size());
  if (SUCCEEDED(result)) {
    state->ClearPendingParentHanja();
  }
  return result;
}

#endif

HRESULT TipEditSessionImpl::ApplyKoreanKey(TipTextService* service,
                                           ITfContext* context,
                                           TfEditCookie cookie,
                                           const KoreanNativeKey& work,
                                           BOOL* eaten) {
  auto state = GetKoreanState(service, context);
  if (!state || state->editing) {
    return E_PENDING;
  }
  if (state->close.pending && !state->edit) {
    const HRESULT result =
        EndKoreanComposition(service, context, cookie, state);
    if (FAILED(result)) {
      return E_PENDING;
    }
    if (GetKoreanState(service, context) != state) {
      return S_OK;
    }
  }

  const uint64_t revision = state->revision;
  const auto is_current = [&] {
    return GetKoreanState(service, context) == state &&
           state->revision == revision;
  };
  state->editing = true;
  const auto editing = wil::scope_exit([&] { state->editing = false; });

#ifndef GOOGLE_JAPANESE_INPUT_BUILD
  using Kind = KoreanSession::Key::Kind;
  const auto& key = work.key;
  const bool open = work.open;
  const auto can_edit_hanja = [&] {
    BOOL focused = FALSE;
    return work.input_revision == state->input_revision &&
           work.focus_revision == state->hanja_focus_revision &&
           work.focus_revision ==
               service->GetThreadContext()->GetFocusRevision() &&
           SUCCEEDED(service->GetThreadManager()->IsThreadFocus(&focused)) &&
           focused && TipEditSession::IsFocusedContext(service, context);
  };
  const auto same_suggestion_context = [&] {
    return work.suggestion_generation == state->suggestion_generation &&
           work.input_revision == state->input_revision &&
           work.focus_revision ==
               service->GetThreadContext()->GetFocusRevision();
  };
  const auto can_edit_suggestion = [&] {
    BOOL focused = FALSE;
    return same_suggestion_context() &&
           SUCCEEDED(service->GetThreadManager()->IsThreadFocus(&focused)) &&
           focused && TipEditSession::IsFocusedContext(service, context);
  };
  const auto same_suggestion_presentation = [&] {
    return work.visible_suggestion_token != 0 &&
           work.visible_suggestion_token == state->hanja_visibility_token &&
           state->CheckSuggestionVisibility(
               service->renderer_callback_window_handle());
  };
  const bool had_candidates = state->session.candidates() != nullptr;
  wil::com_ptr_nothrow<ITfRange> key_selection;
  if (state->edit && !state->edit->applied_text() && !state->composition &&
      !state->deferred_no_space && state->edit->next.HasNoSpacePreedit()) {
    // The first attempt did not start the composition. A retry must use the
    // current selection and scope, rather than the earlier eligibility check.
    state->edit.reset();
  }
  if (!state->edit) {
    state->pending_suggestion.reset();
    if (key.kind == Kind::kToggle && key.repeat) {
      *eaten = TRUE;
      return S_OK;
    }
    wil::com_ptr_nothrow<ITfRange> selection;
    TfActiveSelEnd active_end = TF_AE_NONE;
    std::vector<InputScope> scopes;
    const bool disabled_context = TipStatus::IsDisabledContext(context);
    const bool empty_context = TipStatus::IsEmptyContext(context);
    const HRESULT selection_hr = TipRangeUtil::GetDefaultSelection(
        context, cookie, &selection, &active_end);
    if (selection) selection->Clone(&key_selection);
    const HRESULT scopes_hr =
        selection
            ? TipRangeUtil::GetInputScopes(selection.get(), cookie, &scopes)
            : E_FAIL;
    if (FAILED(scopes_hr)) {
      // Many legacy stores do not implement the input-scope property. An
      // unknown scope is not an explicitly restricted scope.
      scopes.clear();
    }
    const bool allowed = !disabled_context && !empty_context &&
                         SUCCEEDED(selection_hr) &&
                         TipInputModeManager::AllowsKoreanInput(scopes);
    const bool protected_scope =
        !scopes.empty() &&
        (!TipInputModeManager::AllowsKoreanInput(scopes) ||
         std::ranges::find(scopes, IS_PRIVATE) != scopes.end());
    if (protected_scope && state->session.HeldWordMode() &&
        state->session.IsComposing()) {
      // A control can become password/private after typing started. Keep the
      // unexposed word inside the session, but do not materialize it or any
      // candidate there; the key belongs to the host.
      service->PostUIUpdateMessage();
      return S_OK;
    }
    const bool active = allowed && open;
    bool allow_no_space =
        allowed &&
        (state->session.NoSpaceMode() || key.kind == Kind::kToggleNoSpace) &&
        AllowsNoSpaceAt(selection.get(), cookie,
                        /*is_selection=*/true);
    if (allow_no_space && state->composition) {
      wil::com_ptr_nothrow<ITfRange> composing;
      allow_no_space = SUCCEEDED(state->composition->GetRange(&composing)) &&
                       AllowsNoSpaceAt(composing.get(), cookie);
    }
    const bool allow_suggestions =
        allowed && state->session.suggestion_model() &&
        same_suggestion_context() && AllowsSuggestionPolicy(service, context) &&
        std::ranges::find(scopes, IS_PRIVATE) == scopes.end();
    if (!is_current()) {
      return S_OK;
    }
    using SpacingEdit = KoreanSession::Key::SpacingEdit;
    const bool join = key.spacing_edit == SpacingEdit::kJoin;
    const bool committed_spacing_edit =
        !state->session.HasNoSpacePreedit() &&
        (join || key.spacing_edit == SpacingEdit::kSplit);
    if (key.kind == Kind::kRespace || committed_spacing_edit) {
      const auto still_focused = [&] {
        return is_current() && work.input_revision == state->input_revision &&
               work.selection_revision == state->selection_revision &&
               work.focus_revision ==
                   service->GetThreadContext()->GetFocusRevision();
      };
      if (!active || !still_focused() || key.repeat) return S_OK;
      if (key.kind == Kind::kRespace) {
        if (TipTransitoryExtension::Classify(context) ==
            TipTransitoryExtension::Kind::kTransitoryExtension) {
          const auto parent = TipTransitoryExtension::AsFullContext(context);
          if (parent && parent.get() != context) {
            if (state->parent_spacing_probe_pending ||
                state->pending_parent_spacing_write) {
              // A probe or its accepted write is already in flight. Do not
              // let a second request replace its validated target.
              *eaten = TRUE;
              return S_OK;
            }
            state->parent_spacing_probe_pending = true;
            state->parent_spacing_focus_revision = work.focus_revision;
            state->parent_spacing_input_revision = work.input_revision;
            state->parent_spacing_selection_revision = work.selection_revision;
            service->PostKoreanWork();
            *eaten = TRUE;
            return S_OK;
          }
        }
        *eaten = ReconvertKorean(service, context, cookie, selection.get(),
                                 nullptr, /*spacing_key=*/true) == S_OK;
      } else if (CanReconvertKorean(service, context, cookie, *state,
                                    /*from_key=*/true)) {
        auto gap = FindSpacingGap(selection.get(), cookie, join);
        wil::com_ptr_nothrow<ITfRange> current_caret;
        TfActiveSelEnd end = TF_AE_NONE;
        if (gap && AllowsSpacingReconversionAt(gap.get(), cookie) &&
            HasNoComposition(context, cookie) &&
            SUCCEEDED(TipRangeUtil::GetDefaultSelection(
                context, cookie, &current_caret, &end)) &&
            SameRange(selection.get(), current_caret.get(), cookie) &&
            still_focused() &&
            SUCCEEDED(
                gap->SetText(cookie, 0, join ? L"" : L" ", join ? 0 : 1))) {
          *eaten = TRUE;
          if (is_current()) {
            state->ClearRecentHangul();
            state->ClearCommittedPrefix();
            state->CancelSuggestions();
            UpdateUI(service, context, cookie);
          }
        }
      }
      return S_OK;
    }
    if (key.kind == Kind::kToggleNoSpace && (!active || !allow_no_space)) {
      return S_OK;
    }
    const bool parent_spacing_target =
        state->session.HasSpacingCandidates() &&
        state->hanja_spacing_from_parent;
    const bool valid_hanja_target =
        !state->session.HasHanja() ||
        (active && can_edit_hanja() &&
         (state->session.HasSpacingCandidates()
              ? parent_spacing_target ||
                    AllowsSpacingReconversionAt(selection.get(), cookie)
              : state->hanja_from_unwritten_preedit ||
                    state->hanja_from_composition ||
                    AllowsHanjaAt(selection.get(), cookie)) &&
         (parent_spacing_target ||
          IsHanjaTargetCurrent(*state, selection.get(), cookie)));
    if (!is_current()) {
      return S_OK;
    }
    if (!valid_hanja_target) {
      state->CancelHanja();
      UpdateUI(service, context, cookie);
      if (!is_current()) {
        return S_OK;
      }
      if (active && (!state->session.HasNoSpacePreedit() || allow_no_space) &&
          (key.kind == Kind::kEnter || key.kind == Kind::kSpace ||
           key.candidate_action !=
               KoreanSession::Key::CandidateAction::kNone)) {
        *eaten = TRUE;
        return S_OK;
      }
    }

    const bool invalid_personalization =
        state->session.HasHanja() &&
        state->InvalidateHanjaHistory(
            HanjaHistoryLevel(service) != config::Config::NO_HISTORY,
            service->GetKoreanHanjaHistory().get());
    // A visible request that the renderer has not acknowledged yet still owns
    // the list: the token is cleared whenever the window is revoked or closed.
    const bool awaiting_presentation =
        state->hanja_visibility_token != 0 && !state->close.pending;
    if (invalid_personalization ||
        state->session.DiscardStaleHanja(awaiting_presentation)) {
      // A Hanja press can reopen the list. Selection keys from a revoked
      // personalized list cannot apply that list to the document.
      state->CancelHanja();
      UpdateUI(service, context, cookie);
      if (!is_current()) {
        return S_OK;
      }
      if (key.candidate_action ==
          KoreanSession::Key::CandidateAction::kCancel) {
        // Escape can cancel an explicit Hanja request before the renderer
        // acknowledges it. Keep the underlying Hangul composition live.
        *eaten = TRUE;
        return S_OK;
      }
      if (invalid_personalization &&
          (key.kind == Kind::kEnter || key.kind == Kind::kSpace ||
           key.candidate_action !=
               KoreanSession::Key::CandidateAction::kNone)) {
        *eaten = TRUE;
        return S_OK;
      }
    }

    std::optional<KoreanSession::HanjaRequest> request;
    std::string reading;
    std::string left_context;
    std::string right_context;
    if (active && key.kind == Kind::kHanja && !key.repeat &&
        !state->session.HasHanja() &&
        (!state->session.HasNoSpacePreedit() || allow_no_space) &&
        TipEditSession::IsFocusedContext(service, context)) {
      const bool unwritten_preedit_hanja = UsesCommitOnlyKoreanInput(context) &&
                                           !state->composition &&
                                           state->session.IsComposing();
      // The caret may be an empty range at the end of the store, where TSF
      // reports no input scope. The committed part of this word is real store
      // text, so check its scope too before exposing a candidate list in a
      // protected field. Only an explicitly protected scope suppresses; an
      // unscoped store keeps the existing unrestricted policy.
      bool owned_word_scope_allows = true;
      if (unwritten_preedit_hanja) {
        const size_t prefix_units = OwnedCommitOnlyHanjaPrefixUnits(*state);
        if (!state->last_caret ||
            !SameRange(selection.get(), state->last_caret.get(), cookie)) {
          // Held text has no document range. Refuse conversion once the caret
          // has moved away from the position captured while it was typed.
          owned_word_scope_allows = false;
        }
        if (prefix_units == 0) {
          if (!AllowsHanjaAt(selection.get(), cookie)) {
            owned_word_scope_allows = false;
          }
        } else {
          wil::com_ptr_nothrow<ITfRange> word;
          std::vector<InputScope> word_scopes;
          LONG shifted = 0;
          const LONG units = static_cast<LONG>(prefix_units);
          if (owned_word_scope_allows &&
              SUCCEEDED(selection->Clone(&word)) &&
              SUCCEEDED(word->ShiftStart(cookie, -units, &shifted, nullptr)) &&
              shifted == -units &&
              SUCCEEDED(TipRangeUtil::GetUniformInputScopes(word.get(), cookie,
                                                           &word_scopes)) &&
              (!TipInputModeManager::AllowsKoreanInput(word_scopes) ||
               std::ranges::find(word_scopes, IS_PRIVATE) !=
                   word_scopes.end())) {
            owned_word_scope_allows = false;
          }
        }
      }
      wil::com_ptr_nothrow<ITfRange> range;
      wil::com_ptr_nothrow<ITfRange> source_selection;
      std::wstring original;
      if (unwritten_preedit_hanja) {
        original = OwnedCommitOnlyHanjaOriginal(*state);
      }
      const bool found =
          owned_word_scope_allows &&
          (unwritten_preedit_hanja
               ? !original.empty()
               : FindHanjaRange(*state, selection.get(), cookie, &range,
                                &original));
      if (found && SUCCEEDED(selection->Clone(&source_selection)) &&
          is_current()) {
        state->hanja_range = range;
        state->hanja_from_unwritten_preedit = unwritten_preedit_hanja;
        state->hanja_committed_units =
            unwritten_preedit_hanja ? OwnedCommitOnlyHanjaPrefixUnits(*state)
                                    : 0;
        state->hanja_selection = std::move(source_selection);
        state->hanja_original = std::move(original);
        state->hanja_focus_revision = work.focus_revision;
        state->hanja_from_composition = state->composition != nullptr;
        const std::wstring focused =
            state->session.HasNoSpacePreedit()
                ? Utf8ToWide(state->session.FocusedNoSpaceReading())
                : state->hanja_original;
        reading = WideToUtf8(focused);
        const auto tables = service->GetKoreanHanjaTables();
        TF_STATUS status{};
        const bool allow_personalization =
            tables.dictionary && !focused.empty() &&
            SUCCEEDED(context->GetStatus(&status)) &&
            (status.dwDynamicFlags & TF_SD_READONLY) == 0 &&
            !IsCompatibilityConsonant(focused.front());
        const auto level =
            allow_personalization ? HanjaHistoryLevel(service)
                                  : config::Config::NO_HISTORY;
        const auto can_read_context = [&] {
          return level != config::Config::NO_HISTORY &&
                 AllowsHanjaAt(range.get(), cookie) && is_current() &&
                 HanjaHistoryLevel(service) != config::Config::NO_HISTORY;
        };
        if (can_read_context()) {
          left_context = ReadHanjaContext(range.get(), cookie, TF_ANCHOR_START);
          if (can_read_context()) {
            right_context =
                ReadHanjaContext(range.get(), cookie, TF_ANCHOR_END);
          }
        }
        const bool personalization_current = can_read_context();
        auto history = personalization_current
                           ? service->GetKoreanHanjaHistory()
                           : nullptr;
        request.emplace(KoreanSession::HanjaRequest{
            .reading = reading,
            .dictionary = tables.dictionary,
            .symbols = tables.symbols,
            .history = history,
            .learn = history &&
                     HanjaHistoryLevel(service) == config::Config::DEFAULT_HISTORY,
            .left_context =
                personalization_current ? left_context : std::string_view(),
            .right_context =
                personalization_current ? right_context : std::string_view(),
            .managed_history = true});
      }
    }
    if (!is_current()) {
      return S_OK;
    }
    if (state->session.HasSuggestions() &&
        (!allow_suggestions ||
         (same_suggestion_presentation() &&
          (key.kind == Kind::kEnter ||
           key.candidate_action !=
               KoreanSession::Key::CandidateAction::kNone) &&
          !IsSuggestionTargetOrOwnedCurrent(
              *state, selection.get(), cookie,
              state->session.candidate_reading())))) {
      state->CancelSuggestions();
    }
    std::wstring repair_word;
    wil::com_ptr_nothrow<ITfRange> repair_target;
    if (key.kind == Kind::kRepair && !open && allow_suggestions) {
      repair_target =
          ReadSuggestionToken(selection.get(), cookie, &repair_word);
    }
    if (!is_current()) {
      return S_OK;
    }
    const bool still_has_hanja = state->session.HasHanja();
    state->session.SetHeldWordMode(UsesCommitOnlyKoreanInput(context) &&
                                   !state->composition);
    KoreanSession next = state->session;
    if (state->deferred_no_space) {
      // Enter or a host boundary can commit the retained text without a
      // visible proposal. Space still explicitly requests spacing.
      next.HideNoSpacePreview();
    }
    if (!same_suggestion_presentation()) {
      next.RevokeSuggestionPresentation();
    }
    auto output = next.SendKey(key, active, request ? &*request : nullptr,
                               allow_suggestions && same_suggestion_context(),
                               WideToUtf8(repair_word),
                               /*defer_suggestions=*/true, allow_no_space);
    // The compatibility setting applies to Hangul commits. Candidate
    // acceptance still uses Enter itself.
    if (work.forward_composition_enter && !still_has_hanja &&
        !output.suggestion_original && !output.suggestion_ui_only) {
      output.consumed = false;
    }
    if (output.suggestion_ui_only) {
      state->session = std::move(next);
      state->hanja_visibility_token = 0;
      state->suggestion_window = nullptr;
      state->suggestion_focus_revision = work.focus_revision;
      if (key.kind == Kind::kRepair &&
          (!state->session.HasSuggestions() ||
           !SetSuggestionTarget(*state, selection.get(), repair_target.get(),
                                cookie))) {
        state->CancelSuggestions();
        output.consumed = false;
      }
      *eaten = output.consumed;
      service->PostUIUpdateMessage();
      return S_OK;
    }
    if (output.hanja_ui_only) {
      state->session = std::move(next);
      state->suggestion_range.reset();
      state->suggestion_caret.reset();
      if (!state->session.HasHanja()) {
        state->CancelHanja();
      }
      *eaten = output.consumed;
      if (had_candidates || state->session.candidates()) {
        UpdateUI(service, context, cookie);
      }
      return S_OK;
    }
    if (still_has_hanja && !output.hanja_commit) {
      state->CancelHanja();
      UpdateUI(service, context, cookie);
      if (!is_current()) {
        return S_OK;
      }
    }
    // Enter/space in a protected scope must act as ordinary host keys.
    state->edit = std::make_shared<KoreanEdit>(
        std::move(next), std::move(output), !!state->composition);
  }

  const auto edit = state->edit;
  const auto& output = edit->output;
  using Step = KoreanEdit::Step;
  using Result = KoreanEdit::Result;
  const auto finish_composition = [&]() -> Result {
    const auto composition = state->composition;
    if (!composition) return Result::kApplied;
    TipCompositionUtil::ClearDisplayAttributes(context, composition.get(),
                                               cookie);
    if (!is_current()) return Result::kInvalidated;
    state->ending = true;
    const HRESULT ended = composition->EndComposition(cookie);
    state->ending = false;
    if (!is_current()) return Result::kInvalidated;
    if (FAILED(ended)) return Result::kRetry;
    state->composition.reset();
    return Result::kApplied;
  };
  const auto write_unwritten_replacement =
      [&](ITfRange* selection, const std::wstring& replacement,
          LONG units) -> Result {
        if (replacement.empty()) return Result::kInvalidated;
        wil::com_ptr_nothrow<ITfRange> written_range;
        if (!units) {
          const auto insert = ComQuery<ITfInsertAtSelection>(context);
          wil::com_ptr_nothrow<ITfRange> inserted;
          if (!insert || FAILED(insert->InsertTextAtSelection(
                             cookie, 0, replacement.data(), replacement.size(),
                             &inserted))) {
            return Result::kRetry;
          }
          inserted->Clone(&written_range);
          state->pending_caret = std::move(inserted);
        } else {
          // The stable syllables of this word were already written to a
          // commit-only store. Replace exactly those units in one write. The
          // store cannot be read back, so a partial deletion has no way to be
          // verified: never synthesize host Backspace keys to make room. A
          // posted key can outlive the acceptance (another caret, control,
          // paste or focus) and erase text the TIP never owned, and a partial
          // post followed by a failed insert loses text outright. If the range
          // write is refused, decline the choice and keep the held preedit.
          wil::com_ptr_nothrow<ITfRange> target;
          LONG shifted = 0;
          if (!selection || FAILED(selection->Clone(&target)) ||
              FAILED(target->ShiftStart(cookie, -units, &shifted, nullptr)) ||
              shifted != -units ||
              FAILED(target->SetText(cookie, 0, replacement.data(),
                                     replacement.size()))) {
            return Result::kInvalidated;
          }
          target->Clone(&written_range);
          state->pending_caret = std::move(target);
        }
        TrackOwnedReplacement(*state, written_range.get(), cookie, replacement,
                              static_cast<size_t>(units));
        *eaten = TRUE;
        if (!is_current()) {
          return Result::kInvalidated;
        }
        state->ClearRecentHangul();
        return Result::kApplied;
      };
  const auto result = edit->Run(
      [&](Step step) -> Result {
        if (!is_current()) {
          return Result::kInvalidated;
        }
        if (step == Step::kCaret) {
          if (UsesCommitOnlyKoreanInput(context) && !state->composition) {
            wil::com_ptr_nothrow<ITfRange> caret;
            if (state->pending_caret &&
                SUCCEEDED(state->pending_caret->Clone(&caret)) &&
                SUCCEEDED(caret->Collapse(cookie, TF_ANCHOR_END))) {
              state->last_caret = std::move(caret);
            }
            state->pending_caret.reset();
            return Result::kApplied;
          }
          if (!TipEditSession::IsFocusedContext(service, context)) {
            // This edit still owns the old text range, but its caret belongs to
            // the host after a focus change.
            if (state->deferred_no_space && !state->composition &&
                !output.commit.empty() && !output.preedit.empty()) {
              if (!state->pending_caret ||
                  FAILED(state->pending_caret->Clone(&state->preedit_start)) ||
                  FAILED(
                      state->preedit_start->Collapse(cookie, TF_ANCHOR_END))) {
                state->preedit_start.reset();
                return Result::kRetry;
              }
            }
            state->pending_caret.reset();
            return Result::kApplied;
          }
          wil::com_ptr_nothrow<ITfRange> caret;
          if (!state->pending_caret ||
              FAILED(state->pending_caret->Clone(&caret)) ||
              FAILED(caret->Collapse(cookie, TF_ANCHOR_END)) || !is_current() ||
              !PlaceKoreanCaret(context, cookie, caret.get())) {
            return Result::kRetry;
          }
          if (!is_current()) {
            return Result::kInvalidated;
          }
          state->last_caret = std::move(caret);
          state->pending_caret.reset();
          return Result::kApplied;
        }
        if (step == Step::kEnd) {
          if (!output.commit.empty() && !output.preedit.empty() &&
              !state->preedit_start) {
            wil::com_ptr_nothrow<ITfRange> range;
            if (state->composition) {
              if (FAILED(state->composition->GetRange(&range))) {
                return Result::kRetry;
              }
            } else {
              range = state->last_caret;
            }
            if (!range || FAILED(range->Clone(&state->preedit_start)) ||
                FAILED(state->preedit_start->Collapse(cookie, TF_ANCHOR_END))) {
              state->preedit_start.reset();
              return Result::kRetry;
            }
          }
          return finish_composition();
        }

        if (output.suggestion_original && step == Step::kReplace) {
          const auto target = state->suggestion_range;
          const auto can_replace = [&] {
            wil::com_ptr_nothrow<ITfRange> selection;
            TfActiveSelEnd end = TF_AE_NONE;
            return SUCCEEDED(TipRangeUtil::GetDefaultSelection(
                       context, cookie, &selection, &end)) &&
                   AllowsSuggestionsAt(service, context, selection.get(), cookie) &&
                   IsSuggestionTargetCurrent(*state, selection.get(), cookie,
                                             *output.suggestion_original) &&
                   can_edit_suggestion() && is_current();
          };
          if (state->suggestion_from_unwritten_preedit) {
            wil::com_ptr_nothrow<ITfRange> selection;
            TfActiveSelEnd end = TF_AE_NONE;
            const bool can_replace_owned =
                SUCCEEDED(TipRangeUtil::GetDefaultSelection(
                    context, cookie, &selection, &end)) &&
                AllowsSuggestionsAt(service, context, selection.get(),
                                    cookie) &&
                OwnedCommitOnlySuggestionCurrent(
                    *state, selection.get(), cookie,
                    *output.suggestion_original) &&
                can_edit_suggestion() && is_current();
            if (!same_suggestion_presentation() || !can_replace_owned) {
              return Result::kInvalidated;
            }
            const std::wstring replacement = Utf8ToWide(output.commit);
            const LONG units = static_cast<LONG>(
                OwnedCommitOnlyHanjaPrefixUnits(*state));
            return write_unwritten_replacement(selection.get(), replacement,
                                               units);
          }
          if (!same_suggestion_presentation() || !can_replace()) {
            return Result::kInvalidated;
          }
          const std::wstring text = Utf8ToWide(output.commit);
          HRESULT replaced =
              target->SetText(cookie, 0, text.data(), text.size());
          if (replaced == TF_E_RANGE_NOT_COVERED && state->composition) {
            // Earlier syllables of the same eojeol are already committed.
            // TSF only allows this replacement after the active syllable's
            // composition has ended.
            const Result ended = finish_composition();
            if (ended != Result::kApplied) return ended;
            if (!can_replace()) return Result::kInvalidated;
            replaced = target->SetText(cookie, 0, text.data(), text.size());
          }
          if (FAILED(replaced)) {
            return Result::kRetry;
          }
          *eaten = TRUE;
          if (!is_current()) {
            return Result::kInvalidated;
          }
          state->pending_caret = target;
          state->ClearCommittedPrefix();
          TrackCommittedPrefix(*state, target.get(), cookie, text);
          return Result::kApplied;
        }
        if (output.hanja_commit && step == Step::kReplace) {
          // A retry may run after a different TSF edit. Revalidate both the
          // selection and original text immediately before touching the store.
          wil::com_ptr_nothrow<ITfRange> selection;
          TfActiveSelEnd active_end = TF_AE_NONE;
          auto range = state->hanja_range;
          const auto& commit = *output.hanja_commit;
          const bool parent_spacing =
              commit.spacing && state->hanja_spacing_from_parent;
          const auto policy_current = [&] {
            return !commit.personalized ||
                   (HanjaHistoryLevel(service) != config::Config::NO_HISTORY &&
                    (!commit.history || [&] {
                      // A config reload swaps the snapshot object; the same
                      // file contents are still the history the list used.
                      const auto current = service->GetKoreanHanjaHistory();
                      return commit.history == current ||
                             (current &&
                              commit.history->SameSnapshotAs(*current));
                    }()));
          };
          if (!policy_current() || !can_edit_hanja() ||
              FAILED(TipRangeUtil::GetDefaultSelection(
                  context, cookie, &selection, &active_end)) ||
              !(commit.spacing
                    ? parent_spacing ||
                          AllowsSpacingReconversionAt(selection.get(), cookie)
                    : state->hanja_from_unwritten_preedit ||
                          state->hanja_from_composition ||
                          AllowsHanjaAt(selection.get(), cookie)) ||
              (!parent_spacing &&
               !IsHanjaTargetCurrent(*state, selection.get(), cookie)) ||
              state->hanja_original !=
                  Utf8ToWide(output.hanja_commit->original) ||
              !can_edit_hanja() || !is_current()) {
            *eaten = TRUE;
            state->CancelHanja();
            return Result::kInvalidated;
          }
          // The target may cover both committed prefix and live preedit. End
          // the composition before writing a range that crosses its boundary.
          const auto finished = finish_composition();
          if (finished != Result::kApplied) return finished;
          if (!can_edit_hanja() || !is_current() || !policy_current() ||
              FAILED(TipRangeUtil::GetDefaultSelection(
                  context, cookie, &selection, &active_end)) ||
              !(commit.spacing
                    ? parent_spacing ||
                          AllowsSpacingReconversionAt(selection.get(), cookie)
                    : state->hanja_from_unwritten_preedit ||
                          state->hanja_from_composition ||
                          AllowsHanjaAt(selection.get(), cookie)) ||
              (!parent_spacing &&
               !IsHanjaTargetCurrent(*state, selection.get(), cookie))) {
            return Result::kInvalidated;
          }
          if (parent_spacing) {
            if (commit.span && (commit.span->begin != 0 ||
                                commit.span->end != commit.original.size())) {
              return Result::kInvalidated;
            }
            const std::wstring replacement = Utf8ToWide(output.commit);
            if (replacement.empty()) {
              return Result::kInvalidated;
            }
            state->pending_parent_spacing_replacement = replacement;
            state->pending_parent_spacing_original = state->hanja_original;
            state->pending_parent_spacing_focus_revision = work.focus_revision;
            state->pending_parent_spacing_write =
                replacement != state->hanja_original &&
                state->pending_parent_spacing_range != nullptr;
            if (replacement == state->hanja_original) {
              state->pending_parent_spacing_write = false;
            } else if (!state->pending_parent_spacing_write) {
              return Result::kRetry;
            }
            service->PostKoreanWork();
            *eaten = TRUE;
            if (!is_current()) {
              return Result::kInvalidated;
            }
            state->ClearRecentHangul();
            return Result::kApplied;
          }
          if (state->hanja_from_unwritten_preedit) {
            if (commit.span && (commit.span->begin != 0 ||
                                commit.span->end != commit.original.size())) {
              return Result::kInvalidated;
            }
            const std::wstring replacement = Utf8ToWide(output.commit);
            if (replacement.empty()) {
              return Result::kInvalidated;
            }
            const LONG units = static_cast<LONG>(state->hanja_committed_units);
            const auto parent = TipTransitoryExtension::AsFullContext(context);
            if (units && parent && parent.get() != context &&
                static_cast<size_t>(units) <= state->hanja_original.size()) {
              state->pending_parent_hanja_replacement = replacement;
              state->pending_parent_hanja_original =
                  state->hanja_original.substr(0, units);
              state->pending_parent_hanja_context =
                  ComQuery<ITfContext>(parent.get());
              state->pending_parent_hanja_units = units;
              state->pending_parent_hanja_focus_revision = work.focus_revision;
              state->pending_parent_hanja_input_revision = work.input_revision;
              state->pending_parent_hanja_selection_revision =
                  work.selection_revision;
              state->pending_parent_hanja_write = true;
              service->PostKoreanWork();
              *eaten = TRUE;
              if (!is_current()) {
                return Result::kInvalidated;
              }
              state->ClearRecentHangul();
              return Result::kApplied;
            }
            return write_unwritten_replacement(selection.get(), replacement,
                                               units);
          }
          auto target = range;
          std::wstring text = Utf8ToWide(output.commit);
          const bool changes_text = text != state->hanja_original;
          if (commit.span && (commit.span->begin != 0 ||
                              commit.span->end != commit.original.size())) {
            const std::string_view original = commit.original;
            const LONG begin =
                Utf8ToWide(original.substr(0, commit.span->begin)).size();
            const LONG end =
                Utf8ToWide(original.substr(commit.span->end)).size();
            target = HanjaReplacementRange(range.get(), cookie, begin, end);
            if (!target) {
              return Result::kInvalidated;
            }
            text = Utf8ToWide(commit.span_replacement);
          }
          if ((state->hanja_from_host && !HasNoComposition(context, cookie)) ||
              !can_edit_hanja() || !is_current() || !policy_current()) {
            return Result::kInvalidated;
          }
          TF_STATUS status{};
          if (commit.spacing &&
              (FAILED(context->GetStatus(&status)) ||
               (status.dwDynamicFlags & TF_SD_READONLY))) {
            return Result::kInvalidated;
          }
          const bool chromium_spacing_workaround =
              commit.spacing && IsChromiumProcess();
          if (changes_text) {
            const HRESULT replace_hr =
                commit.spacing
                    ? ReplaceSpacingDifferences(
                          target.get(), cookie, state->hanja_original, text,
                          chromium_spacing_workaround)
                    : target->SetText(cookie, 0, text.data(), text.size());
            if (FAILED(replace_hr)) {
              return Result::kRetry;
            }
          }
          *eaten = TRUE;
          if (!is_current()) {
            return Result::kInvalidated;
          }
          state->pending_caret = range;
          state->ClearRecentHangul();
          return Result::kApplied;
        }

        if (UsesCommitOnlyKoreanInput(context) && !state->composition &&
            (step == Step::kReplace || step == Step::kBeginPreedit)) {
          // Legacy transitory stores lose composition ranges between edit
          // sessions. Keep preedit internal and write only committed text.
          if (step == Step::kReplace && !output.commit.empty()) {
            const std::wstring committed = Utf8ToWide(output.commit);
            const auto insert = ComQuery<ITfInsertAtSelection>(context);
            wil::com_ptr_nothrow<ITfRange> inserted;
            if (!insert || FAILED(insert->InsertTextAtSelection(
                               cookie, 0, committed.data(), committed.size(),
                               &inserted))) {
              return Result::kRetry;
            }
            TrackCommittedPrefix(*state, inserted.get(), cookie, committed,
                                 /*trust_write=*/true);
            state->pending_caret = std::move(inserted);
          } else if (step == Step::kReplace) {
            wil::com_ptr_nothrow<ITfRange> current_selection;
            TfActiveSelEnd active_end = TF_AE_NONE;
            if (SUCCEEDED(TipRangeUtil::GetDefaultSelection(
                    context, cookie, &current_selection, &active_end))) {
              current_selection->Clone(&state->pending_caret);
            }
          }
          // Remember which control the held preedit belongs to. The session
          // in |state| is still the pre-key copy, while |edit->next| is the
          // session this key leaves behind.
          state->held_window =
              edit->next.IsComposing() ? GetAttachedWindow(context) : nullptr;
          *eaten = output.consumed;
          return Result::kApplied;
        }

        const bool begin = step == Step::kBeginPreedit;
        const bool is_commit = !begin && !output.commit.empty();
        const auto deferred = state->deferred_no_space;
        const auto insertion = begin ? state->preedit_start : deferred;
        const bool direct =
            !begin && deferred && (is_commit || output.preedit.empty());
        if (!begin && deferred && !state->composition) {
          wil::com_ptr_nothrow<ITfRange> selection;
          TfActiveSelEnd end = TF_AE_NONE;
          if (FAILED(TipRangeUtil::GetDefaultSelection(context, cookie,
                                                       &selection, &end)) ||
              !SameRange(selection.get(), deferred.get(), cookie) ||
              !AllowsNoSpaceAt(deferred.get(), cookie) || !is_current()) {
            return Result::kInvalidated;
          }
        }
        if (!state->composition && !direct) {
          const bool focused =
              TipEditSession::IsFocusedContext(service, context);
          if (!is_current() || (!begin && !focused)) {
            return Result::kInvalidated;
          }
          state->starting = true;
          wil::com_ptr_nothrow<ITfComposition> started;
          if (focused) {
            started = insertion ? StartCompositionAt(service, context, cookie,
                                                     insertion.get())
                                : CreateComposition(service, context, cookie);
          }
          state->starting = false;
          const bool already_ended =
              started &&
              SameComposition(started.get(), state->ended_during_start.get());
          state->ended_during_start.reset();
          if (!is_current()) {
            return Result::kInvalidated;
          }
          if (already_ended) {
            if (!insertion || !edit->next.HasNoSpacePreedit()) {
              return Result::kInvalidated;
            }
            started.reset();
          }
          state->composition = std::move(started);
          if (!state->composition && insertion &&
              edit->next.HasNoSpacePreedit() && !output.preedit.empty()) {
            // The confirmed prefix is already in the store. Keep the tail
            // as session preedit at this caret until TSF accepts it.
            state->deferred_no_space = insertion;
            return Result::kDeferredPreedit;
          }
          if (!state->composition && !begin) {
            return Result::kRetry;
          }
        }

        const std::wstring text =
            Utf8ToWide(is_commit ? output.commit : output.preedit);
        wil::com_ptr_nothrow<ITfRange> range;
        if (state->composition) {
          if (FAILED(state->composition->GetRange(&range))) {
            return Result::kRetry;
          }
        } else if (direct) {
          if (text.empty()) {
            range = deferred;
          } else {
            // SetText on an empty range outside a composition can be
            // rejected. Use the verified selection to insert confirmed text.
            const auto insert = ComQuery<ITfInsertAtSelection>(context);
            if (!insert || FAILED(insert->InsertTextAtSelection(
                               cookie, 0, text.data(), text.size(), &range))) {
              return Result::kRetry;
            }
            *eaten = TRUE;
          }
        } else {
          // The old composition committed successfully. An application can deny
          // a new composition, so retain the new syllable at the saved
          // insertion point as committed text.
          range = state->preedit_start;
        }
        if (!is_current()) {
          return Result::kInvalidated;
        }

        std::wstring displayed;
        const bool unchanged =
            direct || (state->composition &&
                       SUCCEEDED(TipRangeUtil::GetText(range.get(), cookie,
                                                       &displayed)) &&
                       displayed == text);
        if (!is_current()) {
          return Result::kInvalidated;
        }
        if (!unchanged &&
            FAILED(range->SetText(cookie, 0, text.data(), text.size()))) {
          return Result::kRetry;
        }
        // The store has accepted the edit. A later caret or attribute error
        // must never return this key to the application to be applied a second
        // time.
        *eaten = TRUE;
        if (!is_current()) {
          return Result::kInvalidated;
        }
        if (is_commit) {
          TrackCommittedPrefix(*state, range.get(), cookie, text);
        }
        const bool composed = !!state->composition;
        state->pending_caret = range;
        if (composed && !is_commit && !text.empty() && is_current()) {
          if (output.segmented_preedit) {
            SetPreeditSegmentAttributes(service, context, cookie, range.get(),
                                        *output.segmented_preedit,
                                        /*with_reading=*/false);
            wil::com_ptr_nothrow<ITfRange> caret;
            if (GetPreeditCaret(range.get(), cookie, output.preedit,
                                output.segmented_preedit->cursor(),
                                &caret) == S_OK) {
              state->pending_caret = std::move(caret);
            }
          } else {
            UnderlineKoreanRange(service, context, cookie, range.get());
          }
        }
        if (!is_current()) {
          return Result::kInvalidated;
        }
        return composed || direct ? Result::kApplied
                                  : Result::kCommittedPreedit;
      },
      [&] {
        return output.suggestion_original ? can_edit_suggestion()
                                          : can_edit_hanja();
      });

  if (result == Result::kRetry) {
    *eaten = edit->owns_key();
    return E_PENDING;
  }
  if (result == Result::kInvalidated) {
    if (is_current()) {
      state->edit.reset();
      state->preedit_start.reset();
      state->deferred_no_space.reset();
      state->pending_caret.reset();
      if (output.suggestion_original && !edit->applied_text()) {
        state->CancelSuggestions();
        // The renderer, scope, or caret changed while this edit was queued.
        // No text was written, so process the original key through M2.
        state->editing = false;
        return ApplyKoreanKey(service, context, cookie, work, eaten);
      } else if (output.hanja_commit && !edit->applied_text()) {
        *eaten = TRUE;
        state->CancelHanja();
      } else if (!edit->applied_text() &&
                 UsesCommitOnlyKoreanInput(context) &&
                 state->session.HeldWordMode() &&
                 state->session.IsComposing()) {
        // No part of the held boundary write reached the store. Keep the
        // unwritten word and consume the boundary key rather than replaying it
        // ahead of text the host never received.
        *eaten = TRUE;
        state->AbandonFailedHeldEdit();
      } else {
        state->ClearCommittedPrefix();
        state->session.Reset();
      }
      if (had_candidates || state->session.IsComposing()) {
        UpdateUI(service, context, cookie);
      }
    }
    return S_OK;
  }

  state->session = std::move(edit->next);
  state->edit.reset();
  state->preedit_start.reset();
  if (result != Result::kDeferredPreedit) state->deferred_no_space.reset();
  state->pending_caret.reset();
  *eaten = output.consumed;
  state->ClearRecentHangul();
  if (!state->session.HasHanja()) {
    if (output.suggestion_query && same_suggestion_context() &&
        AllowsSuggestionPolicy(service, context)) {
      state->pending_suggestion = KoreanContextState::PendingSuggestion{
          *output.suggestion_query, output.preedit,
          output.suggestion_word.value_or(std::string()), work.input_revision,
          work.focus_revision};
      if (UsesCommitOnlyKoreanInput(context) && !state->composition &&
          key_selection) {
        key_selection->Clone(&state->pending_suggestion->caret);
      }
    } else if (!same_suggestion_context()) {
      state->CancelSuggestions();
    }
    state->suggestion_range.reset();
    state->suggestion_caret.reset();
    // A held word is shown in the candidate window even when no candidate
    // exists, so ordinary typing gives feedback without prediction enabled.
    if (had_candidates || state->pending_suggestion ||
        (state->session.HeldWordMode() && state->session.IsComposing())) {
      service->PostUIUpdateMessage();
    }
  }
  const auto* model = state->session.suggestion_model();
  if (model && model->options().learning && is_current() &&
      (output.suggestion_learning || key.kind == Kind::kSpace) &&
      can_edit_suggestion() && AllowsSuggestionPolicy(service, context)) {
    const auto committed = state->committed_prefix_range;
    if (output.suggestion_learning &&
        MatchesLearningWord(committed.get(), cookie,
                            output.suggestion_learning->word, false)) {
      auto learning = *output.suggestion_learning;
      LONG gap = 0;
      const auto previous = state->suggestion_previous_word;
      if (!MatchesLearningWord(previous.get(), cookie, learning.previous,
                               true) ||
          FAILED(previous->CompareEnd(cookie, committed.get(), TF_ANCHOR_START,
                                      &gap)) ||
          gap != 0) {
        learning.previous.clear();
      }
      model->Learn(learning);
    }
    if (key.kind == Kind::kSpace) {
      state->suggestion_previous_word = committed;
    }
  }
  if (output.hanja_commit) {
    const auto committed = state->hanja_range;
    // Queue choices from the successful edit even if the profile watch
    // signaled during SetText. The timer verifies settings before saving.
    if (output.hanja_commit->history && !output.hanja_commit->choices.empty() &&
        AllowsHanjaAt(committed.get(), cookie) && can_edit_hanja() &&
        is_current()) {
      service->QueueKoreanHanjaChoices(output.hanja_commit->history,
                                       output.hanja_commit->choices);
    }
    if (!is_current()) return S_OK;
    state->CancelHanja();
    state->CancelSuggestions();
    state->ClearCommittedPrefix();
    UpdateUI(service, context, cookie);
  } else if (!state->session.IsComposing()) {
    const std::wstring committed_text = Utf8ToWide(output.commit);
    // A key that goes on to the host can insert or delete text at the caret
    // after this edit. The owned prefix would then no longer end at the caret,
    // so a later Hanja or completion must not shift back over it.
    const bool retain_owned_prefix =
        output.consumed && UsesCommitOnlyKoreanInput(context) &&
        key.kind == Kind::kPhysical && !committed_text.empty() &&
        std::ranges::all_of(committed_text, IsHangulReadingUnit);
    if (!retain_owned_prefix) {
      auto committed_range = std::move(state->committed_prefix_range);
      const auto committed = std::move(state->committed_prefix);
      state->ClearCommittedPrefix();
      if (output.consumed && !output.toggle && !output.commit.empty() &&
          committed_range) {
        CaptureRecentHangul(*state, committed_range.get(), cookie, committed);
      }
    }
  }
  if (output.toggle) {
    state->changing_mode = true;
    const auto restore = wil::scope_exit([&] { state->changing_mode = false; });
    if (!TipStatus::SetIMEOpen(service->GetThreadManager(),
                               service->GetClientID(), !open)) {
      LOG(ERROR) << "Unable to update the Korean IME open/close compartment";
      return E_PENDING;
    }
  }
  return S_OK;
#else
  return E_NOTIMPL;
#endif
}

HRESULT TipEditSessionImpl::EndKoreanComposition(
    TipTextService* service, ITfContext* context, TfEditCookie cookie,
    const std::shared_ptr<KoreanContextState>& state) {
  const auto current = GetKoreanState(service, context);
  if (!state || !state->close.pending ||
      (current != state && (current || !state->retired))) {
    return S_OK;
  }
  if (state->editing || state->edit) {
    return E_PENDING;
  }
  auto composition = state->composition;
  if (composition) {
    state->editing = true;
    const auto clear_editing = wil::scope_exit([&] { state->editing = false; });
    TipCompositionUtil::ClearDisplayAttributes(context, composition.get(),
                                               cookie);
    const auto latest = GetKoreanState(service, context);
    if ((latest != state && (latest || !state->retired)) ||
        !SameComposition(composition.get(), state->composition.get())) {
      return S_OK;
    }
    state->ending = true;
    const HRESULT ended = composition->EndComposition(cookie);
    state->ending = false;
    if (FAILED(ended) && ended != TF_E_DISCONNECTED) {
      return ended;
    }
  }
#ifndef GOOGLE_JAPANESE_INPUT_BUILD
  else if (state->deferred_no_space) {
    state->editing = true;
    const auto clear_editing = wil::scope_exit([&] { state->editing = false; });
    const auto saved = state->deferred_no_space;
    wil::com_ptr_nothrow<ITfRange> selection;
    TfActiveSelEnd end = TF_AE_NONE;
    if (SUCCEEDED(TipRangeUtil::GetDefaultSelection(context, cookie, &selection,
                                                    &end)) &&
        SameRange(selection.get(), saved.get(), cookie) &&
        AllowsNoSpaceAt(saved.get(), cookie)) {
      auto insert = ComQuery<ITfInsertAtSelection>(context);
      if (!insert) return E_FAIL;
      const std::wstring text = Utf8ToWide(state->session.RawNoSpacePreedit());
      const HRESULT written = insert->InsertTextAtSelection(
          cookie, TF_IAS_NOQUERY, text.data(), text.size(), nullptr);
      if (FAILED(written) && written != TF_E_DISCONNECTED) return written;
    }
    state->deferred_no_space.reset();
  } else if (TipEditSessionImpl::UsesCommitOnlyKoreanInput(context) &&
             state->session.IsComposing()) {
    // The store never owned this preedit. Deliver the pending syllable when
    // the context closes instead of leaving it to a later caret.
    state->editing = true;
    const auto clear_editing = wil::scope_exit([&] { state->editing = false; });
    wil::com_ptr_nothrow<ITfRange> selection;
    TfActiveSelEnd end = TF_AE_NONE;
    const HWND attached = GetAttachedWindow(context);
    const bool reattached = state->held_window && attached &&
                            attached != state->held_window;
    // A context re-attached to another control cannot deliver the preedit to
    // the control that owns it, and must not write it into the new one.
    if (!reattached &&
        SUCCEEDED(TipRangeUtil::GetDefaultSelection(context, cookie, &selection,
                                                    &end))) {
      const std::string pending = state->session.HasNoSpacePreedit()
                                      ? state->session.RawNoSpacePreedit()
                                      : state->session.Preedit();
      if (!pending.empty()) {
        const std::wstring text = Utf8ToWide(pending);
        HRESULT written = E_FAIL;
        wil::com_ptr_nothrow<ITfRange> target;
        // A click can move the caret before this asynchronous close runs. The
        // held word still belongs at the caret captured while it was typed.
        if (state->last_caret &&
            SUCCEEDED(state->last_caret->Clone(&target)) &&
            SUCCEEDED(target->Collapse(cookie, TF_ANCHOR_END)) &&
            AllowsUnscopedKoreanTextAt(target.get(), cookie)) {
          written = target->SetText(cookie, 0, text.data(), text.size());
        }
        if (FAILED(written)) {
          const bool selection_is_held_caret =
              !state->last_caret ||
              SameRange(selection.get(), state->last_caret.get(), cookie);
          if (!selection_is_held_caret) return E_FAIL;
          auto insert = ComQuery<ITfInsertAtSelection>(context);
          if (!insert) return E_FAIL;
          wil::com_ptr_nothrow<ITfRange> inserted;
          written = insert->InsertTextAtSelection(
              cookie, 0, text.data(), text.size(), &inserted);
        }
        if (FAILED(written) && written != TF_E_DISCONNECTED) return written;
      }
    }
  }
#endif
  const bool had_candidates = state->session.candidates() != nullptr;
  ++state->revision;
  state->composition.reset();
  state->CancelHanja();
  state->CancelSuggestions();
  state->ClearRecentHangul();
  state->ClearCommittedPrefix();
  state->session.Reset();
  state->abandoned = false;
  state->close = {};
  if (had_candidates) {
    UpdateUI(service, context, cookie);
  }
  return S_OK;
}

void TipEditSessionImpl::UpdateUI(TipTextService* text_service,
                                  ITfContext* context,
                                  TfEditCookie read_cookie) {
  TipUiHandler::Update(text_service, context, read_cookie);
}

}  // namespace tsf
}  // namespace win32
}  // namespace mozc
