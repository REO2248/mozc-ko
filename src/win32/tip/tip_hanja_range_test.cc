// Copyright 2026, mozc-ko contributors.
// SPDX-License-Identifier: BSD-3-Clause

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
  STDMETHODIMP ShiftEnd(TfEditCookie, LONG, LONG*,
                        const TF_HALTCOND*) override {
    return E_NOTIMPL;
  }
  STDMETHODIMP ShiftStartToRange(TfEditCookie, ITfRange*, TfAnchor) override {
    return E_NOTIMPL;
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
  STDMETHODIMP Collapse(TfEditCookie, TfAnchor) override { return E_NOTIMPL; }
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
  STDMETHODIMP Clone(ITfRange**) override { return E_NOTIMPL; }
  STDMETHODIMP GetContext(ITfContext**) override { return E_NOTIMPL; }

  const bool scoped;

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

class ScopeProperty final : public FakeCom<ITfReadOnlyProperty> {
 public:
  std::vector<ITfRange*> parts;
  bool enumeration_fails = false;

  STDMETHODIMP GetValue(TfEditCookie, ITfRange* range,
                        VARIANT* value) override {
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

TEST(TipHanjaRangeTest, AdjacentJamoAndSelectorsCannotBeSplit) {
  EXPECT_FALSE(IsHanjaBoundary(L"가", L"ᆨ"));
  EXPECT_FALSE(IsHanjaBoundary(L"ᄀ", L"ᅡ"));
  EXPECT_FALSE(IsHanjaBoundary(L"ᅡ", L"ᆨ"));
  EXPECT_TRUE(IsHanjaBoundary(L"ᆨ", L"ᄀ"));
  EXPECT_FALSE(IsHanjaBoundary(L"가", L"\U000E0100"));
  EXPECT_FALSE(IsHanjaBoundary(L"\xD83D", L"\xDE00"));
  EXPECT_TRUE(IsHanjaBoundary(L"\U0001F600", L"학"));
  EXPECT_TRUE(IsHanjaBoundary(L"교", L"\U00020000\U000E0100"));
}

TEST(TipHanjaRangeTest, AutoCorrectedWordOrSpaceIsNotTheCommittedText) {
  EXPECT_EQ(JustCommittedReading(L"학교 ", L"학교 "), L"학교");
  EXPECT_EQ(JustCommittedReading(L"학교", L"학교"), L"학교");
  EXPECT_TRUE(JustCommittedReading(L"학교 ", L"학생 ").empty());
  EXPECT_TRUE(JustCommittedReading(L"학교 ", L"학교\u00a0").empty());
}

}  // namespace
}  // namespace mozc::win32::tsf
