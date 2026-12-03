// Copyright 2026, mozc-ko contributors.
// SPDX-License-Identifier: BSD-3-Clause

#include <inputscope.h>
#include <msctf.h>
#include <wil/com.h>

#include <cstddef>
#include <utility>
#include <vector>

#include "base/win32/com.h"
#include "base/win32/com_implements.h"
#include "testing/gunit.h"
#include "win32/tip/tip_hanja_boundary.h"
#include "win32/tip/tip_range_util.h"

namespace mozc::win32::tsf {
namespace {

template <typename Interface>
using FakeCom = ComImplements<ComImplementsTraits, Interface>;

class Range final : public FakeCom<ITfRange> {
 public:
  Range(LONG start, LONG end, bool scoped = false)
      : scoped(scoped), start_(start), end_(end) {}

  STDMETHODIMP CompareStart(TfEditCookie, ITfRange* other, TfAnchor anchor,
                            LONG* result) override {
    *result = start_ - static_cast<Range*>(other)->Position(anchor);
    return S_OK;
  }
  STDMETHODIMP CompareEnd(TfEditCookie, ITfRange* other, TfAnchor anchor,
                          LONG* result) override {
    *result = end_ - static_cast<Range*>(other)->Position(anchor);
    return S_OK;
  }

  STDMETHODIMP GetText(TfEditCookie, DWORD, WCHAR*, ULONG, ULONG*) override {
    return E_NOTIMPL;
  }
  STDMETHODIMP SetText(TfEditCookie, DWORD, const WCHAR*, LONG) override {
    return E_NOTIMPL;
  }
  STDMETHODIMP GetFormattedText(TfEditCookie, IDataObject**) override {
    return E_NOTIMPL;
  }
  STDMETHODIMP GetEmbedded(TfEditCookie, REFGUID, REFIID, IUnknown**) override {
    return E_NOTIMPL;
  }
  STDMETHODIMP InsertEmbedded(TfEditCookie, DWORD, IDataObject*) override {
    return E_NOTIMPL;
  }
  STDMETHODIMP ShiftStart(TfEditCookie, LONG, LONG*,
                          const TF_HALTCOND*) override {
    return E_NOTIMPL;
  }
  STDMETHODIMP ShiftEnd(TfEditCookie, LONG count, LONG* shifted,
                        const TF_HALTCOND* halt) override {
    EXPECT_EQ(count, 1);
    EXPECT_EQ(halt->aHaltPos, TF_ANCHOR_END);
    *shifted = end_ < static_cast<Range*>(halt->pHaltRange)->end_;
    end_ += *shifted;
    return S_OK;
  }
  STDMETHODIMP ShiftStartToRange(TfEditCookie, ITfRange* other,
                                 TfAnchor anchor) override {
    start_ = static_cast<Range*>(other)->Position(anchor);
    return S_OK;
  }
  STDMETHODIMP ShiftEndToRange(TfEditCookie, ITfRange*, TfAnchor) override {
    return E_NOTIMPL;
  }
  STDMETHODIMP ShiftStartRegion(TfEditCookie, TfShiftDir, BOOL*) override {
    return E_NOTIMPL;
  }
  STDMETHODIMP ShiftEndRegion(TfEditCookie, TfShiftDir, BOOL*) override {
    return E_NOTIMPL;
  }
  STDMETHODIMP IsEmpty(TfEditCookie, BOOL*) override { return E_NOTIMPL; }
  STDMETHODIMP Collapse(TfEditCookie, TfAnchor anchor) override {
    start_ = end_ = Position(anchor);
    return S_OK;
  }
  STDMETHODIMP IsEqualStart(TfEditCookie, ITfRange*, TfAnchor, BOOL*) override {
    return E_NOTIMPL;
  }
  STDMETHODIMP IsEqualEnd(TfEditCookie, ITfRange*, TfAnchor, BOOL*) override {
    return E_NOTIMPL;
  }
  STDMETHODIMP AdjustForInsert(TfEditCookie, ULONG, BOOL*) override {
    return E_NOTIMPL;
  }
  STDMETHODIMP GetGravity(TfGravity*, TfGravity*) override { return E_NOTIMPL; }
  STDMETHODIMP SetGravity(TfEditCookie, TfGravity, TfGravity) override {
    return E_NOTIMPL;
  }
  STDMETHODIMP Clone(ITfRange** clone) override {
    *clone = MakeComPtr<Range>(start_, end_, scoped).detach();
    return S_OK;
  }
  STDMETHODIMP GetContext(ITfContext**) override { return E_NOTIMPL; }

  const bool scoped;
  LONG start() const { return start_; }

 private:
  LONG Position(TfAnchor anchor) const {
    return anchor == TF_ANCHOR_START ? start_ : end_;
  }

  LONG start_;
  LONG end_;
};

class RangeEnumerator final : public FakeCom<IEnumTfRanges> {
 public:
  explicit RangeEnumerator(std::vector<ITfRange*> ranges)
      : ranges_(std::move(ranges)) {}

  STDMETHODIMP Next(ULONG count, ITfRange** range, ULONG* fetched) override {
    EXPECT_EQ(count, 1);
    if (index_ == ranges_.size()) {
      *fetched = 0;
      return S_FALSE;
    }
    *fetched = 1;
    *range = ranges_[index_++];
    (*range)->AddRef();
    return S_OK;
  }
  STDMETHODIMP Clone(IEnumTfRanges**) override { return E_NOTIMPL; }
  STDMETHODIMP Reset() override { return E_NOTIMPL; }
  STDMETHODIMP Skip(ULONG) override { return E_NOTIMPL; }

 private:
  std::vector<ITfRange*> ranges_;
  size_t index_ = 0;
};

class InputScopeValue final : public FakeCom<ITfInputScope> {
 public:
  explicit InputScopeValue(InputScope scope) : scope_(scope) {}
  STDMETHODIMP GetInputScopes(InputScope** scopes, UINT* count) override {
    *scopes = static_cast<InputScope*>(::CoTaskMemAlloc(sizeof(InputScope)));
    if (!*scopes) return E_OUTOFMEMORY;
    **scopes = scope_;
    *count = 1;
    return S_OK;
  }
  STDMETHODIMP GetPhrase(BSTR**, UINT*) override { return E_NOTIMPL; }
  STDMETHODIMP GetRegularExpression(BSTR*) override { return E_NOTIMPL; }
  STDMETHODIMP GetSRGS(BSTR*) override { return E_NOTIMPL; }
  STDMETHODIMP GetXML(BSTR*) override { return E_NOTIMPL; }

 private:
  InputScope scope_;
};

class ScopeProperty final : public FakeCom<ITfReadOnlyProperty> {
 public:
  std::vector<ITfRange*> parts;
  bool enumeration_fails = false;
  bool explicit_scopes = false;
  LONG private_position = -1;

  STDMETHODIMP GetValue(TfEditCookie, ITfRange* range,
                        VARIANT* value) override {
    if (explicit_scopes) {
      const auto scope = static_cast<Range*>(range)->start() == private_position
                             ? IS_PRIVATE
                             : IS_DEFAULT;
      value->vt = VT_UNKNOWN;
      value->punkVal = MakeComPtr<InputScopeValue>(scope).detach();
      return S_OK;
    }
    if (static_cast<Range*>(range)->scoped) {
      // A nonempty scope for a subrange makes the full-range VT_EMPTY
      // ambiguous.
      value->vt = VT_I4;
      value->lVal = IS_PRIVATE;
      return S_OK;
    }
    value->vt = VT_EMPTY;
    return S_FALSE;
  }
  STDMETHODIMP EnumRanges(TfEditCookie, IEnumTfRanges** ranges,
                          ITfRange*) override {
    if (enumeration_fails) {
      return E_FAIL;
    }
    *ranges = MakeComPtr<RangeEnumerator>(parts).detach();
    return S_OK;
  }
  STDMETHODIMP GetType(GUID*) override { return E_NOTIMPL; }
  STDMETHODIMP GetContext(ITfContext**) override { return E_NOTIMPL; }
};

class EditRecord final : public FakeCom<ITfEditRecord> {
 public:
  std::vector<ITfRange*> text_updates;
  STDMETHODIMP GetSelectionStatus(BOOL*) override { return E_NOTIMPL; }
  STDMETHODIMP GetTextAndPropertyUpdates(DWORD flags, const GUID**, ULONG,
                                         IEnumTfRanges** ranges) override {
    EXPECT_EQ(flags, TF_GTP_INCL_TEXT);
    *ranges = MakeComPtr<RangeEnumerator>(text_updates).detach();
    return S_OK;
  }
};

TEST(TipHanjaRangeTest, MixedOrUnreadableScopesFailClosed) {
  const auto selected = MakeComPtr<Range>(5, 7);
  const auto private_part = MakeComPtr<Range>(5, 6, true);
  const auto normal_part = MakeComPtr<Range>(6, 7);
  const auto property = MakeComPtr<ScopeProperty>();
  std::vector<InputScope> scopes;

  property->parts = {private_part.get(), normal_part.get()};
  EXPECT_TRUE(FAILED(TipRangeUtil::GetUniformInputScopes(
      property.get(), selected.get(), 0, &scopes)));

  property->parts = {selected.get()};
  EXPECT_EQ(TipRangeUtil::GetUniformInputScopes(property.get(), selected.get(),
                                                0, &scopes),
            S_OK);
  EXPECT_TRUE(scopes.empty());

  property->enumeration_fails = true;
  EXPECT_TRUE(FAILED(TipRangeUtil::GetUniformInputScopes(
      property.get(), selected.get(), 0, &scopes)));
}

TEST(TipHanjaRangeTest, ScopeFallbackChecksEveryAnchorWithoutAnAcpRange) {
  const auto selected = MakeComPtr<Range>(5, 7);
  ASSERT_FALSE(ComQuery<ITfRangeACP>(selected));
  const auto property = MakeComPtr<ScopeProperty>();
  property->enumeration_fails = true;
  property->explicit_scopes = true;
  std::vector<InputScope> scopes;
  const auto verify = [&](LONG limit) {
    return TipRangeUtil::VerifySelectionInputScopes(
        property.get(), selected.get(), 0, &scopes, /*require_single_run=*/true,
        limit);
  };
  EXPECT_EQ(verify(2), S_OK);
  EXPECT_EQ(scopes, (std::vector<InputScope>{IS_DEFAULT}));
  EXPECT_EQ(verify(1), E_FAIL);
  property->private_position = 6;
  EXPECT_EQ(verify(2), E_FAIL);
}

TEST(TipHanjaRangeTest, IdenticalHostReplacementInvalidatesLiveAnchors) {
  const auto selected = MakeComPtr<Range>(5, 7);
  const auto same_characters_rewritten = MakeComPtr<Range>(5, 7);
  const auto unrelated_edit = MakeComPtr<Range>(8, 9);
  const auto record = MakeComPtr<EditRecord>();
  record->text_updates = {unrelated_edit.get()};
  EXPECT_FALSE(TipRangeUtil::EditTouchesRange(record.get(), 0, selected.get()));
  record->text_updates = {same_characters_rewritten.get()};
  EXPECT_TRUE(TipRangeUtil::EditTouchesRange(record.get(), 0, selected.get()));
}

TEST(TipHanjaRangeTest, RewrittenPrefixIsExcludedBeforeCandidateLookup) {
  auto prefix = MakeComPtr<Range>(5, 6);
  const auto live = MakeComPtr<Range>(6, 7);
  const auto caret = MakeComPtr<Range>(7, 7);
  const auto full_word = MakeComPtr<Range>(5, 7);
  const auto other_selection = MakeComPtr<Range>(12, 14);
  const auto distant_prefix = MakeComPtr<Range>(3, 4);
  EXPECT_TRUE(TipRangeUtil::IsCaretAtRangeEnd(caret.get(), live.get(), 0));
  EXPECT_FALSE(
      TipRangeUtil::IsCaretAtRangeEnd(other_selection.get(), live.get(), 0));
  EXPECT_FALSE(TipRangeUtil::IsCaretAtRangeEnd(full_word.get(), live.get(), 0));
  EXPECT_FALSE(TipRangeUtil::ExtendToAdjacentPrefix(live.get(),
                                                    distant_prefix.get(), 0));

  const auto candidate = MakeComPtr<Range>(6, 7);
  EXPECT_TRUE(
      TipRangeUtil::ExtendToAdjacentPrefix(candidate.get(), prefix.get(), 0));
  EXPECT_TRUE(
      TipRangeUtil::IsRangeCovered(0, full_word.get(), candidate.get()));

  const auto record = MakeComPtr<EditRecord>();
  const auto rewritten_with_same_text = MakeComPtr<Range>(5, 6);
  record->text_updates = {rewritten_with_same_text.get()};
  ASSERT_TRUE(TipRangeUtil::EditTouchesRange(record.get(), 0, prefix.get()));
  prefix.reset();
  EXPECT_FALSE(
      TipRangeUtil::ExtendToAdjacentPrefix(live.get(), prefix.get(), 0));
  EXPECT_FALSE(TipRangeUtil::IsRangeCovered(0, full_word.get(), live.get()));
}

TEST(TipHanjaRangeTest, Uax29BoundariesRejectIncompleteClusters) {
  EXPECT_FALSE(HasGraphemeBoundaries(L"", L"가", L"ᆨ"));
  EXPECT_FALSE(HasGraphemeBoundaries(L"ᄀ", L"ᅡ", L""));
  EXPECT_FALSE(HasGraphemeBoundaries(L"ᅡ", L"ᆨ", L""));
  EXPECT_TRUE(HasGraphemeBoundaries(L"ᆨ", L"ᄀ", L""));
  EXPECT_FALSE(HasGraphemeBoundaries(L"", L"가", L"\U000E0100"));
  EXPECT_FALSE(HasGraphemeBoundaries(L"\xD83D", L"\xDE00", L""));
  EXPECT_TRUE(
      HasGraphemeBoundaries(L"\U0001F600", L"학교", L"\U00020000\U000E0100"));
  EXPECT_FALSE(HasGraphemeBoundaries(L"", L"가", L"\u0301"));
  EXPECT_TRUE(HasGraphemeBoundaries(L"", L"가\u0301", L""));
  EXPECT_FALSE(HasGraphemeBoundaries(L"", L"가", L"\u0903"));  // SpacingMark.
  EXPECT_FALSE(HasGraphemeBoundaries(L"\u0600", L"가", L""));  // Prepend.
  EXPECT_FALSE(HasGraphemeBoundaries(L"\U0001F469\u200D", L"\U0001F4BB", L""));
  EXPECT_FALSE(HasGraphemeBoundaries(L"\U0001F1F0", L"\U0001F1F7", L""));
}

TEST(TipHanjaRangeTest, AutoCorrectedWordOrSpaceIsNotTheCommittedText) {
  EXPECT_EQ(JustCommittedReading(L"학교 ", L"학교 "), L"학교");
  EXPECT_EQ(JustCommittedReading(L"학교", L"학교"), L"학교");
  EXPECT_TRUE(JustCommittedReading(L"학교 ", L"학생 ").empty());
  EXPECT_TRUE(JustCommittedReading(L"학교 ", L"학교\u00a0").empty());
}

}  // namespace
}  // namespace mozc::win32::tsf
