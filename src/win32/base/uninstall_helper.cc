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

#include "win32/base/uninstall_helper.h"

#include <combaseapi.h>
#include <msctf.h>
#include <windows.h>

#include <atlbase.h>

#include <algorithm>
#include <cstddef>
#include <memory>
#include <span>
#include <string>
#include <string_view>

#include "base/win32/wide_char.h"
#include "win32/base/input_dll.h"
#include "win32/base/tsf_profile.h"

// clang-format off
#include <strsafe.h>  // NOLINT: strsafe.h needs to be the last include.
// clang-format on

namespace mozc {
namespace win32 {
namespace {

// Windows NT 6.0, 6.1 and 6.2
constexpr CLSID CLSID_IMJPTIP = {
    0x03b5835f,
    0xf03c,
    0x411b,
    {0x9c, 0xe2, 0xaa, 0x23, 0xe1, 0x17, 0x1e, 0x36}};
constexpr GUID GUID_IMJPTIP = {
    0xa76c93d9,
    0x5523,
    0x4e90,
    {0xaa, 0xfa, 0x4d, 0xb1, 0x12, 0xf9, 0xac, 0x76}};

std::wstring GUIDToString(const GUID& guid) {
  wchar_t buffer[256];
  const int character_length_with_null =
      ::StringFromGUID2(guid, buffer, std::size(buffer));
  if (character_length_with_null <= 0) {
    return L"";
  }

  const size_t character_length_without_null = character_length_with_null - 1;
  return std::wstring(buffer, buffer + character_length_without_null);
}

std::wstring LANGIDToString(LANGID langid) {
  wchar_t buffer[5];
  HRESULT hr = ::StringCchPrintf(buffer, std::size(buffer), L"%04x", langid);
  if (FAILED(hr)) {
    return L"";
  }
  return buffer;
}

std::wstring KoreanProfileId() {
  return StrCatW(L"0x", LANGIDToString(TsfProfile::GetLangId()), L":",
                 GUIDToString(TsfProfile::GetTextServiceGuid()),
                 GUIDToString(TsfProfile::GetProfileGuid()));
}

}  // namespace

UninstallHelper::KoreanProfile UninstallHelper::GetKoreanUserProfile() {
  const UINT count =
      ::EnumEnabledLayoutOrTip(nullptr, nullptr, nullptr, nullptr, 0);
  if (count == 0) {
    return {};
  }
  auto profiles = std::make_unique<LAYOUTORTIPPROFILE[]>(count);
  const UINT copied = ::EnumEnabledLayoutOrTip(nullptr, nullptr, nullptr,
                                               profiles.get(), count);
  const std::span items(profiles.get(), (std::min)(count, copied));
  for (const auto& profile : items) {
    if (profile.clsid == TsfProfile::GetTextServiceGuid() &&
        profile.guidProfile == TsfProfile::GetProfileGuid()) {
      return {.fallback = SelectKoreanUninstallFallback(items),
              .enabled = !(profile.dwFlags & LOT_DISABLED),
              .was_default = (profile.dwFlags & LOT_DEFAULT) != 0};
    }
  }
  return {};
}

std::wstring UninstallHelper::SelectKoreanUninstallFallback(
    std::span<const LAYOUTORTIPPROFILE> profiles) {
  bool was_default = false;
  int best_priority = -1;
  std::wstring fallback;
  for (const auto& profile : profiles) {
    if (profile.clsid == TsfProfile::GetTextServiceGuid() &&
        profile.guidProfile == TsfProfile::GetProfileGuid()) {
      was_default = (profile.dwFlags & LOT_DEFAULT) != 0;
      continue;
    }
    const bool tip = profile.dwProfileType == LOTP_INPUTPROCESSOR &&
                     profile.catid == GUID_TFCAT_TIP_KEYBOARD;
    const bool layout = profile.dwProfileType == LOTP_KEYBOARDLAYOUT;
    if ((!tip && !layout) || (profile.dwFlags & LOT_DISABLED)) {
      continue;
    }
    const int priority =
        (profile.langid == TsfProfile::GetLangId() ? 2 : 0) + (tip ? 1 : 0);
    if (priority <= best_priority) {
      continue;
    }
    const auto prefix = StrCatW(L"0x", LANGIDToString(profile.langid), L":");
    std::wstring id;
    if (tip) {
      id = StrCatW(GUIDToString(profile.clsid),
                   GUIDToString(profile.guidProfile));
    } else {
      const std::wstring_view layout_id(
          profile.szId, wcsnlen_s(profile.szId, std::size(profile.szId)));
      const auto separator = layout_id.find(L':');
      id = layout_id.substr(
          separator == std::wstring_view::npos ? 0 : separator + 1);
    }
    if (!id.empty()) {
      best_priority = priority;
      fallback = prefix + id;
    }
  }
  return was_default ? fallback : std::wstring();
}

bool UninstallHelper::FinishKoreanUninstall(std::wstring_view fallback) {
  const std::wstring default_layout(fallback);
  const std::wstring profile = KoreanProfileId();
  return ApplyKoreanUserRemoval(
      !default_layout.empty(),
      [&] { return ::SetDefaultLayoutOrTip(default_layout.c_str(), 0); },
      [&] {
        return ::InstallLayoutOrTipUserReg(nullptr, nullptr, nullptr,
                                           profile.c_str(), ILOT_UNINSTALL);
      });
}

bool UninstallHelper::RestoreKoreanUserProfile(bool was_default) {
  const auto current = GetKoreanUserProfile();
  const std::wstring profile = KoreanProfileId();
  return (current.enabled || ::InstallLayoutOrTip(profile.c_str(), 0)) &&
         (!was_default || current.was_default ||
          ::SetDefaultLayoutOrTip(profile.c_str(), 0));
}

bool UninstallHelper::RemoveKoreanUserRegistration() {
  // The MSI server impersonates the invoking user. The predefined HKCU handle
  // can be cached for the process identity, so resolve the thread's hive.
  ATL::CRegKey user;
  if (::RegOpenCurrentUser(KEY_READ | KEY_WRITE, &user.m_hKey) !=
      ERROR_SUCCESS) {
    return false;
  }

  // input.dll maintains the enabled layouts, while Windows also stores TIP
  // identifiers as values under each preferred language. Delete only our TIP
  // value, preserving the language order and other TIPs (including Microsoft
  // Korean IME).
  const std::wstring id = KoreanProfileId().substr(2);
  ATL::CRegKey languages;
  LSTATUS result =
      languages.Open(user, L"Control Panel\\International\\User Profile",
                     KEY_ENUMERATE_SUB_KEYS);
  if (result == ERROR_SUCCESS) {
    for (DWORD index = 0;; ++index) {
      wchar_t tag[256];  // Registry key names are at most 255 characters.
      DWORD length = std::size(tag);
      result = ::RegEnumKeyExW(languages, index, tag, &length, nullptr, nullptr,
                               nullptr, nullptr);
      if (result == ERROR_NO_MORE_ITEMS) {
        break;
      }
      if (result != ERROR_SUCCESS) {
        return false;
      }
      ATL::CRegKey language;
      result = language.Open(languages, tag, KEY_SET_VALUE);
      if (result == ERROR_SUCCESS) {
        result = language.DeleteValue(id.c_str());
      }
      if (result != ERROR_SUCCESS && result != ERROR_FILE_NOT_FOUND) {
        return false;
      }
    }
  } else if (result != ERROR_FILE_NOT_FOUND) {
    return false;
  }

  ATL::CRegKey tips;
  result = tips.Open(user, L"Software\\Microsoft\\CTF\\TIP",
                     DELETE | KEY_READ | KEY_WRITE);
  if (result == ERROR_SUCCESS) {
    const auto clsid = GUIDToString(TsfProfile::GetTextServiceGuid());
    result = ::RegDeleteTreeW(tips, clsid.c_str());
  }
  return result == ERROR_SUCCESS || result == ERROR_FILE_NOT_FOUND ||
         result == ERROR_PATH_NOT_FOUND;
}

bool UninstallHelper::RestoreUserIMEEnvironmentMain() {
  const UINT num_element =
      ::EnumEnabledLayoutOrTip(nullptr, nullptr, nullptr, nullptr, 0);
  auto buffer = std::make_unique<LAYOUTORTIPPROFILE[]>(num_element);
  const UINT num_copied = ::EnumEnabledLayoutOrTip(nullptr, nullptr, nullptr,
                                                   buffer.get(), num_element);

  bool mozc_found = false;
  bool mozc_was_default = false;
  size_t mozc_index = 0;
  bool msime_found = false;
  size_t msime_index = 0;
  bool other_keyboard_found = false;
  size_t other_keyboard_index = 0;

  for (size_t i = 0; i < num_copied; ++i) {
    const LAYOUTORTIPPROFILE& src = buffer[i];
    if (::IsEqualCLSID(src.clsid, TsfProfile::GetTextServiceGuid()) &&
        ::IsEqualGUID(src.guidProfile, TsfProfile::GetProfileGuid())) {
      mozc_found = true;
      mozc_was_default = (src.dwFlags & LOT_DEFAULT) == LOT_DEFAULT;
      mozc_index = i;
      continue;
    }
    if (::IsEqualCLSID(src.clsid, CLSID_IMJPTIP) &&
        ::IsEqualGUID(src.guidProfile, GUID_IMJPTIP)) {
      msime_found = true;
      msime_index = i;
      continue;
    }
    if (!other_keyboard_found && src.catid == GUID_TFCAT_TIP_KEYBOARD) {
      other_keyboard_found = true;
      other_keyboard_index = i;
      continue;
    }
  }

  // If Mozc is already default, we need to find a new default IME.
  if (mozc_was_default) {
    if (msime_found || other_keyboard_found) {
      // Prefer MS-IME over other enabled items.
      const size_t index = msime_found ? msime_index : other_keyboard_index;
      const LAYOUTORTIPPROFILE& src = buffer[index];
      const auto desc = ::mozc::win32::StrCatW(
          L"0x", LANGIDToString(src.langid), L":", GUIDToString(src.clsid),
          GUIDToString(src.guidProfile));
      ::SetDefaultLayoutOrTip(desc.c_str(), 0);
    }
  }

  // Then remove Mozc from the enabled list.
  if (mozc_found) {
    const LAYOUTORTIPPROFILE& src = buffer[mozc_index];
    const auto desc = ::mozc::win32::StrCatW(L"0x", LANGIDToString(src.langid),
                                             L":", GUIDToString(src.clsid),
                                             GUIDToString(src.guidProfile));
    ::InstallLayoutOrTipUserReg(nullptr, nullptr, nullptr, desc.c_str(),
                                ILOT_UNINSTALL);
  }
  return true;
}

}  // namespace win32
}  // namespace mozc
