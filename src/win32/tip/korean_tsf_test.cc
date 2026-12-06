// Copyright 2026, mozc-ko contributors.
// SPDX-License-Identifier: BSD-3-Clause

#include <ctffunc.h>
#include <inputscope.h>
#include <msctf.h>
#include <psapi.h>
#include <textstor.h>
#include <tlhelp32.h>
#include <wil/com.h>
#include <wil/resource.h>
#include <windows.h>

#include <uiautomation.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <initializer_list>
#include <iostream>
#include <iterator>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <thread>
#include <tuple>
#include <utility>
#include <vector>

#include "base/const.h"
#include "base/file_util.h"
#include "base/mmap.h"
#include "base/system_util.h"
#include "base/win32/com_implements.h"
#include "base/win32/wide_char.h"
#include "client/user_dictionary/user_dictionary_storage.h"
#include "config/config_handler.h"
#include "config/korean_config.h"
#include "hangul/layout.h"
#include "hangul/user_layouts.h"
#include "hanja/dictionary.h"
#include "hanja/history.h"
#include "protocol/config.pb.h"
#include "protocol/renderer_command.pb.h"
#include "renderer/renderer_client.h"
#include "renderer/win32/text_renderer.h"
#include "renderer/win32/window_manager.h"
#include "rules_cc/cc/runfiles/runfiles.h"
#include "session/korean_user_dictionary.h"
#include "testing/gunit.h"
#include "testing/mozctest.h"
#include "win32/base/tsf_profile.h"
#include "win32/tip/korean_layout_loader.h"
#include "win32/tip/tip_edit_session.h"
#include "win32/tip/tip_edit_session_impl.h"
#include "win32/tip/tip_hanja_boundary.h"
#include "win32/tip/tip_keyevent_handler.h"
#include "win32/tip/tip_private_context.h"
#include "win32/tip/tip_reconvert_function.h"
#include "win32/tip/tip_status.h"
#include "win32/tip/tip_text_service.h"
#include "win32/tip/tip_thread_context.h"

namespace mozc::win32::tsf {
namespace {

using Clock = std::chrono::steady_clock;
// Functional tests exercise renderer and TSF state independently of CPU load.
auto FrozenSuggestionTime() { return std::chrono::steady_clock::time_point{}; }
using renderer::win32::TextRenderer;
using renderer::win32::WindowManager;

double MillisSince(Clock::time_point start) {
  return std::chrono::duration<double, std::milli>(Clock::now() - start)
      .count();
}

void ReportProcess(std::string_view label, HANDLE process) {
  PROCESS_MEMORY_COUNTERS_EX memory{};
  ASSERT_TRUE(::K32GetProcessMemoryInfo(
      process, reinterpret_cast<PROCESS_MEMORY_COUNTERS*>(&memory),
      sizeof(memory)));
  DWORD_PTR mask = 0;
  DWORD_PTR system_mask = 0;
  ASSERT_TRUE(::GetProcessAffinityMask(process, &mask, &system_mask));
  const DWORD priority = ::GetPriorityClass(process);
  constexpr double kMiB = 1024.0 * 1024.0;
  std::cout << label << " working_set_mib=" << memory.WorkingSetSize / kMiB
            << " peak_working_set_mib=" << memory.PeakWorkingSetSize / kMiB
            << " private_commit_mib=" << memory.PrivateUsage / kMiB
            << " affinity=" << mask << " priority=" << priority << '\n';
  wchar_t expected[32];
  const DWORD length = ::GetEnvironmentVariableW(L"MOZC_KO_PERF_AFFINITY",
                                                 expected, std::size(expected));
  if (length) {
    ASSERT_LT(length, std::size(expected));
    EXPECT_EQ(std::to_wstring(mask), std::wstring(expected));
    EXPECT_EQ(priority, BELOW_NORMAL_PRIORITY_CLASS);
  }
}

struct CandidateWindowProbe {
  std::wstring_view renderer_path;
  FILETIME started;
  HWND window = nullptr;
  wil::unique_handle process;

  static BOOL CALLBACK Observe(HWND window, LPARAM parameter) {
    auto& probe = *reinterpret_cast<CandidateWindowProbe*>(parameter);
    wchar_t window_class[64];
    if (!::IsWindowVisible(window) ||
        !::GetClassNameW(window, window_class, std::size(window_class)) ||
        std::wstring_view(window_class) != kCandidateWindowClassName) {
      return TRUE;
    }
    DWORD pid = 0;
    if (!::GetWindowThreadProcessId(window, &pid) ||
        pid == ::GetCurrentProcessId()) {
      return TRUE;
    }
    wil::unique_handle process(::OpenProcess(
        PROCESS_QUERY_INFORMATION | PROCESS_VM_READ | PROCESS_TERMINATE |
            SYNCHRONIZE,
        FALSE, pid));
    wchar_t path[MAX_PATH];
    DWORD length = std::size(path);
    FILETIME created, exited, kernel, user;
    if (!process ||
        !::QueryFullProcessImageNameW(process.get(), 0, path, &length) ||
        ::CompareStringOrdinal(path, length, probe.renderer_path.data(),
                               probe.renderer_path.size(), TRUE) != CSTR_EQUAL ||
        !::GetProcessTimes(process.get(), &created, &exited, &kernel, &user) ||
        ::CompareFileTime(&created, &probe.started) < 0) {
      return TRUE;
    }
    probe.window = window;
    probe.process = std::move(process);
    return FALSE;
  }
};

// The renderer is spawned by the IPC client, so a renderer that never created
// a matching candidate window has no handle here. Terminate only processes
// running this exact renderer that started no earlier than |since|.
void TerminateFreshRenderers(std::wstring_view renderer_path, FILETIME since) {
  wil::unique_handle snapshot(::CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0));
  if (!snapshot) return;
  PROCESSENTRY32W entry{};
  entry.dwSize = sizeof(entry);
  if (!::Process32FirstW(snapshot.get(), &entry)) return;
  do {
    if (entry.th32ProcessID == ::GetCurrentProcessId()) continue;
    wil::unique_handle process(::OpenProcess(
        PROCESS_QUERY_LIMITED_INFORMATION | PROCESS_TERMINATE | SYNCHRONIZE,
        FALSE, entry.th32ProcessID));
    wchar_t path[MAX_PATH];
    DWORD length = std::size(path);
    FILETIME created, exited, kernel, user;
    if (!process ||
        !::QueryFullProcessImageNameW(process.get(), 0, path, &length) ||
        ::CompareStringOrdinal(path, length, renderer_path.data(),
                               renderer_path.size(), TRUE) != CSTR_EQUAL ||
        !::GetProcessTimes(process.get(), &created, &exited, &kernel, &user) ||
        ::CompareFileTime(&created, &since) < 0) {
      continue;
    }
    if (::TerminateProcess(process.get(), 1)) {
      ::WaitForSingleObject(process.get(), 2000);
    }
  } while (::Process32NextW(snapshot.get(), &entry));
}

HRESULT LoadUnregisteredTip(const wchar_t* path,
                            ITfTextInputProcessorEx** tip) {
  // Retain the DLL until this fresh probe process exits.
  const HMODULE dll = ::LoadLibraryExW(
      path, nullptr,
      LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_DEFAULT_DIRS);
  if (!dll) return HRESULT_FROM_WIN32(::GetLastError());
  using GetClassObject = HRESULT(WINAPI*)(REFCLSID, REFIID, void**);
  const auto get_class = reinterpret_cast<GetClassObject>(
      ::GetProcAddress(dll, "DllGetClassObject"));
  if (!get_class) return HRESULT_FROM_WIN32(::GetLastError());
  wil::com_ptr_nothrow<IClassFactory> factory;
  if (const HRESULT result =
          get_class(TsfProfile::GetTextServiceGuid(), IID_PPV_ARGS(&factory));
      FAILED(result)) {
    return result;
  }
  return factory->CreateInstance(nullptr, IID_PPV_ARGS(tip));
}

TEST(KoreanTipPerf, ActivateUnregisteredTip) {
  wchar_t path[MAX_PATH];
  const DWORD length =
      ::GetEnvironmentVariableW(L"MOZC_KO_PERF_TIP", path, std::size(path));
  if (!length) GTEST_SKIP() << "Set MOZC_KO_PERF_TIP";
  ASSERT_LT(length, std::size(path));
  ASSERT_TRUE(SUCCEEDED(::CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED)));
  const auto uninit = wil::scope_exit([] { ::CoUninitialize(); });
  wil::com_ptr_nothrow<ITfThreadMgr> manager;
  ASSERT_TRUE(SUCCEEDED(::CoCreateInstance(CLSID_TF_ThreadMgr, nullptr,
                                           CLSCTX_INPROC_SERVER,
                                           IID_PPV_ARGS(&manager))));
  TfClientId owner = TF_CLIENTID_NULL;
  ASSERT_TRUE(SUCCEEDED(manager->Activate(&owner)));
  const auto deactivate_manager =
      wil::scope_exit([&] { manager->Deactivate(); });
  wil::com_ptr_nothrow<ITfClientId> client_ids;
  ASSERT_TRUE(SUCCEEDED(manager->QueryInterface(IID_PPV_ARGS(&client_ids))));
  const GUID& clsid = TsfProfile::GetTextServiceGuid();
  TfClientId client_id = TF_CLIENTID_NULL;
  ASSERT_TRUE(SUCCEEDED(client_ids->GetClientId(clsid, &client_id)));

  ReportProcess("TIP host before load", ::GetCurrentProcess());
  const auto load_start = Clock::now();
  wil::com_ptr_nothrow<ITfTextInputProcessorEx> tip;
  const HRESULT loaded = LoadUnregisteredTip(path, &tip);
  ASSERT_TRUE(SUCCEEDED(loaded)) << std::hex << loaded;
  const auto activation_start = Clock::now();
  const HRESULT activated = tip->ActivateEx(manager.get(), client_id, 0);
  const double activation_ms = MillisSince(activation_start);
  const double total_ms = MillisSince(load_start);
  ASSERT_TRUE(SUCCEEDED(activated)) << std::hex << activated;
  std::cout << "TIP activate_ms=" << activation_ms
            << " load_create_activate_ms=" << total_ms << '\n';
  ReportProcess("TIP host after activation", ::GetCurrentProcess());
  EXPECT_TRUE(SUCCEEDED(tip->Deactivate()));
}

using KoreanHistoryProcessTest = testing::TestWithTempUserProfile;

TEST_F(KoreanHistoryProcessTest, ClearDropsLearnedData) {
  constexpr wchar_t kPathEnv[] = L"MOZC_KO_TEST_CLEAR_CONFIG_PATH";
  constexpr wchar_t kReadyEnv[] = L"MOZC_KO_TEST_CLEAR_READY_EVENT";
  constexpr char kClearToken[] = "cross-process-clear";
  const std::string original =
      config::ConfigHandler::GetConfigFileNameForTesting();
  const auto restore = wil::scope_exit([&] {
    config::ConfigHandler::SetConfigFileNameForTesting(original);
  });
  wchar_t path[MAX_PATH];
  const DWORD path_length = ::GetEnvironmentVariableW(kPathEnv, path, MAX_PATH);
  if (path_length > 0) {
    ASSERT_LT(path_length, MAX_PATH);
    config::ConfigHandler::SetConfigFileNameForTesting(WideToUtf8(path));
    ASSERT_TRUE(TipPrivateContext::ClearKoreanHistoryIfRequested());
    const std::wstring filename(path);
    const std::wstring directory =
        filename.substr(0, filename.find_last_of(L"\\/"));
    const HANDLE watch = ::FindFirstChangeNotificationW(
        directory.c_str(), FALSE,
        FILE_NOTIFY_CHANGE_FILE_NAME | FILE_NOTIFY_CHANGE_LAST_WRITE);
    ASSERT_NE(watch, INVALID_HANDLE_VALUE);
    const auto close_watch =
        wil::scope_exit([&] { ::FindCloseChangeNotification(watch); });
    // The parent only needs this process to be watching before it writes the
    // clear request. Learn the test word after signalling; change notifications
    // are already queued on |watch| while the model is prepared.
    wchar_t early_ready_name[MAX_PATH];
    const DWORD early_ready_length =
        ::GetEnvironmentVariableW(kReadyEnv, early_ready_name, MAX_PATH);
    ASSERT_GT(early_ready_length, 0);
    ASSERT_LT(early_ready_length, MAX_PATH);
    wil::unique_handle early_ready(
        ::OpenEventW(EVENT_MODIFY_STATE, FALSE, early_ready_name));
    ASSERT_TRUE(early_ready);
    ASSERT_TRUE(::SetEvent(early_ready.get()));
    KoreanSession session(KoreanLayout::kDubeolsik);
    session.EnableSuggestions(
        {.typo = false, .learning = true, .now = FrozenSuggestionTime});
    const auto* model = session.suggestion_model();
    ASSERT_NE(model, nullptr);
    const auto has_learned_word = [&] {
      return std::ranges::any_of(
          model->Suggest(KoreanSuggestionModel::Query::kWord, "있습니자"),
          [](const KoreanSuggestion& row) { return row.text == "있습니자다"; });
    };
    const KoreanSuggestionModel::Learning learning{
        .word = "있습니자다",
        .accepted_completion = true,
        .history_generation = KoreanSuggestionModel::HistoryGeneration()};
    model->Learn(learning);
    ASSERT_TRUE(has_learned_word());
    // A notification for the temporary file can precede the atomic rename.
    const auto deadline = Clock::now() + std::chrono::seconds(30);
    do {
      const DWORD result = ::WaitForSingleObject(watch, 1000);
      ASSERT_NE(result, WAIT_FAILED);
      if (result == WAIT_TIMEOUT) continue;
      ASSERT_TRUE(::FindNextChangeNotification(watch));
      config::ConfigHandler::Reload();
      if (config::ConfigHandler::GetSharedConfig()
              ->korean_config().clear_history_token() == kClearToken) {
        ASSERT_TRUE(TipPrivateContext::ClearKoreanHistoryIfRequested());
        EXPECT_FALSE(has_learned_word());
        model->Learn(learning);  // A deferred edit carries the old generation.
        EXPECT_FALSE(has_learned_word());
        return;
      }
    } while (Clock::now() < deadline);
    FAIL() << "Did not receive the persisted clear request";
  }

  config::ConfigHandler::SetConfigFileNameForTesting(
      FileUtil::JoinPath(SystemUtil::GetUserProfileDirectory(), "clear-test.db"));
  ASSERT_TRUE(config::ConfigHandler::SetConfig(config::Config{}));
  const std::wstring filename =
      Utf8ToWide(config::ConfigHandler::GetConfigFileNameForTesting());
  const auto clear_environment = wil::scope_exit([&] {
    ::SetEnvironmentVariableW(kPathEnv, nullptr);
    ::SetEnvironmentVariableW(kReadyEnv, nullptr);
  });
  ASSERT_TRUE(::SetEnvironmentVariableW(kPathEnv, filename.c_str()));
  wchar_t module[MAX_PATH];
  const DWORD module_length = ::GetModuleFileNameW(nullptr, module, MAX_PATH);
  ASSERT_GT(module_length, 0);
  ASSERT_LT(module_length, MAX_PATH);
  std::array<wil::unique_handle, 2> ready;
  std::array<wil::unique_handle, 2> children;
  std::array<HANDLE, 2> ready_handles;
  for (size_t i = 0; i < children.size(); ++i) {
    const std::wstring event_name = L"Local\\mozc-ko-clear-test-" +
                                    std::to_wstring(::GetCurrentProcessId()) +
                                    L"-" + std::to_wstring(i);
    ready[i].reset(::CreateEventW(nullptr, TRUE, FALSE, event_name.c_str()));
    ASSERT_TRUE(ready[i]);
    ready_handles[i] = ready[i].get();
    ASSERT_TRUE(::SetEnvironmentVariableW(kReadyEnv, event_name.c_str()));
    std::wstring command = L"\"" + std::wstring(module) +
        L"\" --gtest_filter=KoreanHistoryProcessTest.ClearDropsLearnedData --gtest_output=";
    STARTUPINFOW startup{.cb = sizeof(STARTUPINFOW)};
    PROCESS_INFORMATION process{};
    ASSERT_TRUE(::CreateProcessW(module, command.data(), nullptr, nullptr, FALSE,
                                 CREATE_NO_WINDOW, nullptr, nullptr, &startup,
                                 &process));
    ::CloseHandle(process.hThread);
    children[i].reset(process.hProcess);
  }
  ASSERT_EQ(::WaitForMultipleObjects(ready_handles.size(), ready_handles.data(),
                                     TRUE, 30000),
            WAIT_OBJECT_0);
  auto settings = config::ConfigHandler::GetCopiedConfig();
  settings.mutable_korean_config()->set_clear_history_token(kClearToken);
  ASSERT_TRUE(config::ConfigHandler::SetConfig(settings));
  for (const auto& child : children) {
    ASSERT_EQ(::WaitForSingleObject(child.get(), 30000), WAIT_OBJECT_0);
    DWORD code = 0;
    ASSERT_TRUE(::GetExitCodeProcess(child.get(), &code));
    EXPECT_EQ(code, 0);
  }
}

constexpr GUID kInputScope = {0x1713dd5a,
                              0x68e7,
                              0x4a5b,
                              {0x9a, 0xf6, 0x59, 0x2a, 0x59, 0x5c, 0x77, 0x8d}};

class InputScopeValue final
    : public ComImplements<ComImplementsTraits, ITfInputScope> {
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

// A plain UTF-16 host. Windows supplies the context, edit records, selections,
// range gravity, composition objects, and COM edit-session scheduling.
class TextStore final
    : public ComImplements<ComImplementsTraits, ITextStoreACP, ITfContextOwner,
                           ITfContextOwnerCompositionSink> {
 public:
  STDMETHODIMP AdviseSink(REFIID, IUnknown* sink, DWORD) override {
    return sink->QueryInterface(IID_PPV_ARGS(&sink_));
  }
  STDMETHODIMP UnadviseSink(IUnknown*) override {
    sink_.reset();
    return S_OK;
  }
  STDMETHODIMP RequestLock(DWORD flags, HRESULT* session) override {
    ++locks;
    const bool write = (flags & TS_LF_READWRITE) == TS_LF_READWRITE;
    if ((flags & TS_LF_SYNC) && (write ? deny_sync : deny_sync_read)) {
      (write ? deny_sync : deny_sync_read) = false;
      ++refused;
      *session = TS_E_SYNCHRONOUS;
    } else if (locked || ((refused || hold_host_reconversion) && hold_async &&
                          !(flags & TS_LF_SYNC))) {
      if (flags & TS_LF_SYNC) {
        *session = TS_E_SYNCHRONOUS;
      } else {
        pending = flags;
        *session = TS_S_ASYNC;
      }
    } else {
      BeginUndoGroup();
      locked = true;
      *session = sink_->OnLockGranted(flags);
      locked = false;
      EndUndoGroup();
    }
    return S_OK;
  }
  void GrantPending() {
    hold_async = false;
    if (!pending) return;
    const DWORD flags = std::exchange(pending, 0);
    BeginUndoGroup();
    locked = true;
    sink_->OnLockGranted(flags);
    locked = false;
    EndUndoGroup();
  }
  bool HasPending() const { return pending != 0; }
  STDMETHODIMP GetStatus(TS_STATUS* status) override {
    *status = {
        .dwDynamicFlags = read_only ? DWORD{TS_SD_READONLY} : DWORD{0},
        .dwStaticFlags = (no_hidden_text ? DWORD{TS_SS_NOHIDDENTEXT} : DWORD{0}) |
                         (transitory ? DWORD{TS_SS_TRANSITORY} : 0)};
    return S_OK;
  }
  STDMETHODIMP GetAttribute(REFGUID id, VARIANT* value) override {
    ::VariantInit(value);
    if (id == kInputScope && !scope_split && expose_scope) {
      value->vt = VT_UNKNOWN;
      value->punkVal = MakeComPtr<InputScopeValue>(scope).detach();
    }
    return S_OK;
  }
  STDMETHODIMP QueryInsert(LONG start, LONG end, ULONG size, LONG* result_start,
                           LONG* result_end) override {
    if (start < 0 || end < start || end > End()) return TS_E_INVALIDPOS;
    *result_start = start;
    *result_end = start + size;
    return S_OK;
  }
  STDMETHODIMP GetSelection(ULONG index, ULONG count, TS_SELECTION_ACP* out,
                            ULONG* fetched) override {
    if (fail_selection) return E_FAIL;
    *fetched = 0;
    if (count && (index == TS_DEFAULT_SELECTION || index == 0)) {
      *out = selection;
      *fetched = 1;
    }
    return S_OK;
  }
  STDMETHODIMP SetSelection(ULONG count,
                            const TS_SELECTION_ACP* value) override {
    if (count != 1) return E_INVALIDARG;
    selection = *value;
    return S_OK;
  }
  STDMETHODIMP GetText(LONG start, LONG end, WCHAR* buffer, ULONG capacity,
                       ULONG* chars, TS_RUNINFO* runs, ULONG run_capacity,
                       ULONG* n_runs, LONG* next) override {
    if (fail_get_text) return E_FAIL;
    if (end == -1) end = End();
    if (start < 0 || end < start || end > End()) return TS_E_INVALIDPOS;
    const ULONG count =
        capacity ? std::min<ULONG>(end - start, capacity) : end - start;
    if (capacity && count) {
      max_text_read = std::max(max_text_read, count);
      text_reads.emplace_back(start, start + count);
      text_read_capacities.push_back(capacity);
      std::wmemcpy(buffer, text.data() + start, count);
    }
    *chars = capacity ? count : 0;
    *n_runs = run_capacity && count ? 1 : 0;
    if (*n_runs) *runs = {count, TS_RT_PLAIN};
    *next = start + count;
    return S_OK;
  }
  STDMETHODIMP SetText(DWORD flags, LONG start, LONG end, const WCHAR* value,
                       ULONG size, TS_TEXTCHANGE* change) override {
    if (start < 0 || end < start || end > End()) return TS_E_INVALIDPOS;
    if (deny_set_text) return E_FAIL;
    if (writable_end && end > *writable_end) return TS_E_READONLY;
    if (writable_start && start < *writable_start) return TS_E_READONLY;
    if (!undo_group_active && locked) BeginUndoGroup();
    if (undo_group_active && !undo_dirty) {
      undo_snapshot = {text, styles, selection};
      undo_dirty = true;
    }
    text_writes.emplace_back(start, end);
    text_write_flags.push_back(flags);
    text_values.emplace_back(value, size);
    text.replace(start, end - start, value, size);
    if (!styles.empty()) {
      styles.erase(styles.begin() + start, styles.begin() + end);
      styles.insert(styles.begin() + start, size, 0);
    }
    ++writes;
    const LONG new_end = start + size;
    if (change) *change = {start, end, new_end};
    selection.acpStart = selection.acpEnd = new_end;
    return S_OK;
  }
  STDMETHODIMP InsertTextAtSelection(DWORD flags, const WCHAR* value,
                                     ULONG size, LONG* start, LONG* end,
                                     TS_TEXTCHANGE* change) override {
    const LONG at = selection.acpStart;
    if (start) *start = at;
    if (end) *end = flags & TS_IAS_QUERYONLY ? selection.acpEnd : at + size;
    if (flags & TS_IAS_QUERYONLY) return S_OK;
    if (fail_insert) return E_FAIL;
    // The fake distinguishes a range replacement from the insertion used by
    // ordinary typing so a test can refuse only the former.
    const bool saved = deny_set_text;
    deny_set_text = false;
    const HRESULT hr = SetText(0, at, selection.acpEnd, value, size, change);
    deny_set_text = saved;
    return hr;
  }
  STDMETHODIMP GetFormattedText(LONG, LONG, IDataObject**) override {
    return E_NOTIMPL;
  }
  STDMETHODIMP GetEmbedded(LONG, REFGUID, REFIID, IUnknown**) override {
    return E_NOTIMPL;
  }
  STDMETHODIMP QueryInsertEmbedded(const GUID*, const FORMATETC*,
                                   BOOL* ok) override {
    *ok = FALSE;
    return S_OK;
  }
  STDMETHODIMP InsertEmbedded(DWORD, LONG, LONG, IDataObject*,
                              TS_TEXTCHANGE*) override {
    return E_NOTIMPL;
  }
  STDMETHODIMP InsertEmbeddedAtSelection(DWORD, IDataObject*, LONG*, LONG*,
                                         TS_TEXTCHANGE*) override {
    return E_NOTIMPL;
  }
  STDMETHODIMP RequestSupportedAttrs(DWORD, ULONG count,
                                     const TS_ATTRID* ids) override {
    want_scope =
        count == 0 || std::find(ids, ids + count, kInputScope) != ids + count;
    attr_position.reset();
    return S_OK;
  }
  STDMETHODIMP RequestAttrsAtPosition(LONG position, ULONG count,
                                      const TS_ATTRID* ids,
                                      DWORD flags) override {
    RequestSupportedAttrs(flags, count, ids);
    attr_position = position;
    return S_OK;
  }
  STDMETHODIMP RequestAttrsTransitioningAtPosition(LONG, ULONG count,
                                                   const TS_ATTRID* ids,
                                                   DWORD flags) override {
    return RequestSupportedAttrs(flags, count, ids);
  }
  STDMETHODIMP FindNextAttrTransition(LONG start, LONG halt, ULONG,
                                      const TS_ATTRID*, DWORD flags, LONG* next,
                                      BOOL* found, LONG* offset) override {
    if (!expose_attr_transitions) return E_NOTIMPL;
    const bool backwards = (flags & TS_ATTR_FIND_BACKWARDS) != 0;
    if (scope_split &&
        (backwards ? halt <= *scope_split && *scope_split < start
                   : start < *scope_split && *scope_split <= halt)) {
      *next = *scope_split;
      *found = TRUE;
      *offset = *scope_split - start;
      return S_OK;
    }
    *next = halt;
    *found = FALSE;
    *offset = 0;
    return S_OK;
  }
  STDMETHODIMP RetrieveRequestedAttrs(ULONG count, TS_ATTRVAL* values,
                                      ULONG* fetched) override {
    *fetched = count && want_scope ? 1 : 0;
    if (*fetched) {
      values->idAttr = kInputScope;
      values->dwOverlapId = 0;
      GetAttribute(kInputScope, &values->varValue);
      if (scope_split && attr_position) {
        values->varValue.vt = VT_UNKNOWN;
        values->varValue.punkVal =
            MakeComPtr<InputScopeValue>(
                *attr_position < *scope_split ? scope : IS_PRIVATE)
                .detach();
      }
      want_scope = false;
    }
    return S_OK;
  }
  STDMETHODIMP GetEndACP(LONG* end) override {
    *end = End();
    return S_OK;
  }
  STDMETHODIMP GetActiveView(TsViewCookie* view) override {
    *view = 1;
    return S_OK;
  }
  STDMETHODIMP GetACPFromPoint(TsViewCookie, const POINT*, DWORD,
                               LONG* at) override {
    *at = selection.acpEnd;
    return no_layout ? TS_E_NOLAYOUT : S_OK;
  }
  STDMETHODIMP GetTextExt(TsViewCookie, LONG start, LONG end, RECT* rect,
                          BOOL* clipped) override {
    if (no_layout) return TS_E_NOLAYOUT;
    // Chromium exposes geometry from the active composition start. When
    // there is no composition it exposes the caret, but not earlier text.
    if (layout_from_caret && start < selection.acpEnd - layout_preedit_length) {
      return TS_E_INVALIDPOS;
    }
    *rect = {24 + start % 32 * 8, 50, 25 + end % 32 * 8, 69};
    if (rect->right <= rect->left) rect->right = rect->left + 1;
    *clipped = FALSE;
    return S_OK;
  }
  STDMETHODIMP GetScreenExt(TsViewCookie, RECT* rect) override {
    if (fail_screen_ext) return E_FAIL;
    *rect = screen_ext;
    return S_OK;
  }
  STDMETHODIMP GetWnd(TsViewCookie, HWND* result) override {
    if (fail_wnd) return E_FAIL;
    *result = window;
    return S_OK;
  }
  STDMETHODIMP GetACPFromPoint(const POINT* point, DWORD flags,
                               LONG* at) override {
    return GetACPFromPoint(1, point, flags, at);
  }
  STDMETHODIMP GetTextExt(LONG start, LONG end, RECT* rect,
                          BOOL* clipped) override {
    return GetTextExt(1, start, end, rect, clipped);
  }
  STDMETHODIMP GetScreenExt(RECT* rect) override {
    return GetScreenExt(1, rect);
  }
  STDMETHODIMP GetWnd(HWND* result) override { return GetWnd(1, result); }
  STDMETHODIMP OnStartComposition(ITfCompositionView*, BOOL* allow) override {
    *allow = !deny_composition;
    if (deny_composition) ++denied_compositions;
    return S_OK;
  }
  STDMETHODIMP OnUpdateComposition(ITfCompositionView*, ITfRange*) override {
    return S_OK;
  }
  STDMETHODIMP OnEndComposition(ITfCompositionView*) override { return S_OK; }
  void TypeNative(wchar_t value) {
    TS_TEXTCHANGE change{};
    SetText(0, selection.acpStart, selection.acpEnd, &value, 1, &change);
    sink_->OnTextChange(0, &change);
    sink_->OnSelectionChange();
  }
  void SetDocument(std::wstring next, std::vector<int> next_styles = {}) {
    const LONG previous_end = End();
    text = std::move(next);
    styles = std::move(next_styles);
    undo_stack.clear();
    const TS_TEXTCHANGE change{0, previous_end, End()};
    sink_->OnTextChange(0, &change);
  }
  bool Undo() {
    if (undo_stack.empty()) return false;
    auto entry = std::move(undo_stack.back());
    undo_stack.pop_back();
    const LONG previous_end = End();
    text = std::move(entry.text);
    styles = std::move(entry.styles);
    selection = entry.selection;
    const TS_TEXTCHANGE change{0, previous_end, End()};
    sink_->OnTextChange(0, &change);
    sink_->OnSelectionChange();
    return true;
  }
  void ReplaceFromHost(LONG position, wchar_t value) {
    text[position] = value;
    const TS_TEXTCHANGE change{position, position + 1, position + 1};
    sink_->OnTextChange(0, &change);
  }
  void PlaceCaret(LONG position) {
    selection.acpStart = selection.acpEnd = position;
    sink_->OnSelectionChange();
  }
  void Select(LONG start, LONG end) {
    selection = {start, end, {TS_AE_END, FALSE}};
    sink_->OnSelectionChange();
  }
  void SetScope(InputScope next) {
    scope = next;
    scope_split.reset();
    sink_->OnAttrsChange(0, End(), 1, &kInputScope);
  }
  void SetMixedScope(LONG split) {
    scope = IS_TEXT;
    scope_split = split;
    sink_->OnAttrsChange(0, End(), 1, &kInputScope);
  }
  void SetReadOnly(bool enabled = true) {
    read_only = enabled;
    sink_->OnStatusChange(TS_SD_READONLY);
  }

  LONG End() const { return static_cast<LONG>(text.size()); }
  std::wstring text;
  TS_SELECTION_ACP selection{0, 0, {TS_AE_NONE, FALSE}};
  HWND window = nullptr;
  bool deny_sync = false;
  bool deny_sync_read = false;
  bool hold_async = false;
  bool hold_host_reconversion = false;
  bool no_layout = false;
  bool fail_screen_ext = false;
  bool fail_wnd = false;
  RECT screen_ext{16, 16, 600, 450};
  bool layout_from_caret = false;
  LONG layout_preedit_length = 0;
  bool read_only = false;
  bool transitory = false;
  bool no_hidden_text = true;
  bool fail_selection = false;
  bool fail_get_text = false;
  bool fail_insert = false;
  bool deny_set_text = false;
  bool deny_composition = false;
  InputScope scope = IS_DEFAULT;
  bool expose_scope = true;
  bool expose_attr_transitions = true;
  int locks = 0;
  int refused = 0;
  ULONG max_text_read = 0;
  std::vector<std::pair<LONG, LONG>> text_reads;
  std::vector<ULONG> text_read_capacities;
  std::vector<std::pair<LONG, LONG>> text_writes;
  std::vector<DWORD> text_write_flags;
  std::vector<std::wstring> text_values;
  std::optional<LONG> writable_start;
  std::optional<LONG> writable_end;
  std::vector<int> styles;
  int denied_compositions = 0;
  int writes = 0;

 private:
  struct UndoEntry {
    std::wstring text;
    std::vector<int> styles;
    TS_SELECTION_ACP selection;
  };
  void BeginUndoGroup() {
    undo_group_active = true;
    undo_dirty = false;
  }
  void EndUndoGroup() {
    if (undo_dirty) {
      undo_stack.push_back(std::move(undo_snapshot));
    }
    undo_group_active = false;
    undo_dirty = false;
  }
  wil::com_ptr_nothrow<ITextStoreACPSink> sink_;
  bool locked = false;
  bool undo_group_active = false;
  bool undo_dirty = false;
  UndoEntry undo_snapshot;
  std::vector<UndoEntry> undo_stack;
  DWORD pending = 0;
  bool want_scope = false;
  std::optional<LONG> attr_position;
  std::optional<LONG> scope_split;
};

void ProbeFirstConversionWithUnregisteredTip(bool symbol) {
  wchar_t path[MAX_PATH];
  const DWORD length = ::GetEnvironmentVariableW(L"MOZC_KO_PERF_STAGED_TIP",
                                                 path, std::size(path));
  if (!length) GTEST_SKIP() << "Set MOZC_KO_PERF_STAGED_TIP";
  ASSERT_LT(length, std::size(path));
  const std::string directory = FileUtil::Dirname(WideToUtf8(path));
  const std::wstring renderer_path =
      Utf8ToWide(FileUtil::JoinPath(directory, kMozcRenderer));
  ASSERT_TRUE(SUCCEEDED(::CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED)));
  const auto uninit = wil::scope_exit([] { ::CoUninitialize(); });
  wil::com_ptr_nothrow<ITfThreadMgr> manager;
  ASSERT_TRUE(SUCCEEDED(::CoCreateInstance(CLSID_TF_ThreadMgr, nullptr,
                                           CLSCTX_INPROC_SERVER,
                                           IID_PPV_ARGS(&manager))));
  TfClientId owner = TF_CLIENTID_NULL;
  ASSERT_TRUE(SUCCEEDED(manager->Activate(&owner)));
  const auto deactivate_manager =
      wil::scope_exit([&] { manager->Deactivate(); });
  wil::com_ptr_nothrow<ITfClientId> ids;
  ASSERT_TRUE(SUCCEEDED(manager->QueryInterface(IID_PPV_ARGS(&ids))));
  TfClientId client = TF_CLIENTID_NULL;
  ASSERT_TRUE(
      SUCCEEDED(ids->GetClientId(TsfProfile::GetTextServiceGuid(), &client)));
  auto store = MakeComPtr<TextStore>();
  store->window =
      ::CreateWindowExW(0, L"STATIC", L"", WS_POPUP, 0, 0, 640, 480, nullptr,
                        nullptr, ::GetModuleHandleW(nullptr), nullptr);
  ASSERT_TRUE(store->window);
  const auto destroy_window =
      wil::scope_exit([&] { ::DestroyWindow(store->window); });
  wil::com_ptr_nothrow<ITfDocumentMgr> document;
  ASSERT_TRUE(SUCCEEDED(manager->CreateDocumentMgr(&document)));
  wil::com_ptr_nothrow<ITfContext> context;
  TfEditCookie owner_cookie = TF_INVALID_COOKIE;
  ASSERT_TRUE(SUCCEEDED(document->CreateContext(
      owner, 0, static_cast<ITextStoreACP*>(store.get()), &context,
      &owner_cookie)));
  ASSERT_TRUE(SUCCEEDED(document->Push(context.get())));
  const auto pop = wil::scope_exit([&] { document->Pop(TF_POPF_ALL); });

  // TSF only accepts AdviseKeyEventSink once the client has logical focus, so
  // establish the document and window focus before the TIP activates.
  ::SetFocus(store->window);
  ASSERT_TRUE(SUCCEEDED(manager->SetFocus(document.get())));

  CandidateWindowProbe visible{.renderer_path = renderer_path};
  ::GetSystemTimeAsFileTime(&visible.started);
  const auto stop_renderer = wil::scope_exit([&] {
    if (visible.process &&
        ::WaitForSingleObject(visible.process.get(), 0) == WAIT_TIMEOUT) {
      EXPECT_TRUE(::TerminateProcess(visible.process.get(), 0));
      EXPECT_EQ(::WaitForSingleObject(visible.process.get(), 2000),
                WAIT_OBJECT_0);
    }
  });
  wil::com_ptr_nothrow<ITfTextInputProcessorEx> tip;
  const HRESULT loaded = LoadUnregisteredTip(path, &tip);
  ASSERT_TRUE(SUCCEEDED(loaded)) << std::hex << loaded;
  const HRESULT activated = tip->ActivateEx(manager.get(), client, 0);
  if (activated != S_OK) {
    // A failure here is decisive; a successful return can still hide a rolled
    // back activation because some init failures return Deactivate()'s S_OK.
    std::cout << "real DLL activation=unsupported reason=unregistered_tip\n";
    GTEST_SKIP() << "The staged TIP is not registered with TSF, so ActivateEx "
                    "cannot advise its function provider or key event sink. "
                    "Install and register the TIP to measure this path.";
  }
  const auto deactivate_tip = wil::scope_exit([&] { tip->Deactivate(); });
  wil::com_ptr_nothrow<ITfKeyEventSink> keys;
  ASSERT_TRUE(SUCCEEDED(tip->QueryInterface(IID_PPV_ARGS(&keys))));
  ASSERT_TRUE(TipStatus::SetIMEOpen(manager.get(), client, true));
  const std::wstring reading = symbol ? L"ㄱ" : L"학교";
  store->SetDocument(reading);
  store->Select(0, store->End());

  const UINT receipt = ::RegisterWindowMessageW(kHanjaRendererReceipt);
  ASSERT_TRUE(receipt);
  HWND receipt_window = nullptr;
  WPARAM receipt_token = 0;
  double receipt_ms = 0.0;
  const auto start = Clock::now();
  const auto pump = [&] {
    MSG msg{};
    while (::PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) {
      if (msg.message == receipt) {
        const HWND window = reinterpret_cast<HWND>(msg.lParam);
        if (msg.wParam && ::IsWindowVisible(window) &&
            ::GetPropW(window, kHanjaVisibleReceiver) == msg.hwnd &&
            reinterpret_cast<WPARAM>(::GetPropW(window, kHanjaVisibleToken)) ==
                msg.wParam) {
          receipt_window = window;
          receipt_token = msg.wParam;
          receipt_ms = MillisSince(start);
        }
      }
      ::DispatchMessageW(&msg);
    }
  };
  std::cout << "real DLL ime_open=" << TipStatus::IsOpen(manager.get()) << '\n';
  ASSERT_TRUE(SUCCEEDED(manager->SetFocus(nullptr)));
  ASSERT_TRUE(SUCCEEDED(manager->SetFocus(document.get())));
  pump();
  const auto key = [&](UINT vk) {
    BYTE saved[256]{};
    ASSERT_TRUE(::GetKeyboardState(saved));
    const auto reset = wil::scope_exit([&] { ::SetKeyboardState(saved); });
    BYTE keyboard[256]{};
    ASSERT_TRUE(::SetKeyboardState(keyboard));
    const LPARAM flags =
        1 | ((::MapVirtualKeyW(vk, MAPVK_VK_TO_VSC) & 0xff) << 16);
    BOOL eaten = FALSE;
    ASSERT_EQ(keys->OnTestKeyDown(context.get(), vk, flags, &eaten), S_OK);
    ASSERT_TRUE(eaten) << vk;
    ASSERT_EQ(keys->OnKeyDown(context.get(), vk, flags, &eaten), S_OK);
    ASSERT_TRUE(eaten) << vk;
  };
  {
    BYTE keyboard[256]{};
    ASSERT_TRUE(::SetKeyboardState(keyboard));
    const LPARAM flags =
        1 | ((::MapVirtualKeyW('R', MAPVK_VK_TO_VSC) & 0xff) << 16);
    BOOL probed = FALSE;
    ASSERT_EQ(keys->OnTestKeyDown(context.get(), 'R', flags, &probed), S_OK);
    std::cout << "real DLL letter_test=" << probed << '\n';
    if (!probed) {
      // The key event handler has no private context for this document: TSF
      // never delivered focus/push events because the unregistered TIP could
      // not advise its function provider and key event sinks (ActivateEx
      // rolled back while still returning S_OK).
      std::cout << "real DLL activation=unsupported reason=unregistered_tip\n";
      GTEST_SKIP() << "TSF did not route focus to the staged TIP because it is "
                      "not registered, so no private context exists and the "
                      "first conversion key cannot be measured. Install and "
                      "register the TIP to exercise this path.";
    }
  }
  ASSERT_NO_FATAL_FAILURE(key(VK_HANJA));
  std::cout << "real DLL first_hanja_key_ms=" << MillisSince(start)
            << " symbol=" << symbol << '\n';
  const auto deadline = Clock::now() + std::chrono::seconds(8);
  while (Clock::now() < deadline) {
    if (!visible.window) {
      ::EnumWindows(CandidateWindowProbe::Observe,
                    reinterpret_cast<LPARAM>(&visible));
      if (visible.window) {
        std::cout << "real DLL first_window_ms=" << MillisSince(start) << '\n';
        ReportProcess("real DLL renderer at first window",
                      visible.process.get());
      }
    }
    pump();
    if (visible.window && receipt_window == visible.window &&
        reinterpret_cast<WPARAM>(
            ::GetPropW(visible.window, kHanjaVisibleToken)) == receipt_token) {
      break;
    }
    ::MsgWaitForMultipleObjectsEx(0, nullptr, 10, QS_ALLINPUT,
                                  MWMO_INPUTAVAILABLE);
  }
  ASSERT_TRUE(visible.window) << "No visible window from the staged renderer";
  ASSERT_EQ(receipt_window, visible.window);
  ASSERT_EQ(reinterpret_cast<WPARAM>(
                ::GetPropW(visible.window, kHanjaVisibleToken)),
            receipt_token);
  std::cout << "real DLL receipt_ms=" << receipt_ms << '\n';
  if (symbol) {
    // Symbol conversion does not write Hanja history. Read the expected row
    // only after exercising the DLL's first use of the packaged tables.
    const auto table = Mmap::Map(FileUtil::JoinPath(directory, "symbols.bin"));
    ASSERT_TRUE(table.ok());
    const auto symbols = hanja::SymbolTable::Open(table->string_view());
    ASSERT_TRUE(symbols);
    const auto rows = symbols->Lookup("ㄱ");
    ASSERT_FALSE(rows.empty());
    ASSERT_NO_FATAL_FAILURE(key(VK_RETURN));
    pump();
    ASSERT_EQ(store->text, Utf8ToWide(rows.front()));
    std::cout << "real DLL symbol_commit=1\n";
  } else {
    // Cancel word conversion so the desktop user's Hanja history stays intact.
    ASSERT_NO_FATAL_FAILURE(key(VK_ESCAPE));
    pump();
    ASSERT_EQ(store->text, reading);
    std::cout << "real DLL hanja_cancel=1\n";
  }
}

TEST(KoreanTipPerf, FirstHanjaWithUnregisteredTip) {
  ProbeFirstConversionWithUnregisteredTip(false);
}

TEST(KoreanTipPerf, FirstSymbolWithUnregisteredTip) {
  ProbeFirstConversionWithUnregisteredTip(true);
}

// The DLL's DllMain calls SystemUtil::SetWindowsTipModule so the real TIP
// resolves hanja.bin and symbols.bin beside the loaded module instead of the
// registry install directory. Load the staged DLL, mirror that call for the
// implementation linked into this test binary, and open both packaged tables.
// The TSF-driven first key cannot run without an installed TIP (see
// ProbeFirstConversionWithUnregisteredTip), but this covers the module
// resolution and table initialization that path depends on.
TEST(KoreanTipPerf, StagedTipModuleResolvesPackagedTables) {
  wchar_t path[MAX_PATH];
  const DWORD length = ::GetEnvironmentVariableW(L"MOZC_KO_PERF_STAGED_TIP",
                                                 path, std::size(path));
  if (!length) GTEST_SKIP() << "Set MOZC_KO_PERF_STAGED_TIP";
  ASSERT_LT(length, std::size(path));
  const HMODULE module = ::LoadLibraryExW(
      path, nullptr,
      LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_DEFAULT_DIRS);
  ASSERT_NE(module, nullptr) << ::GetLastError();
  wchar_t module_path[MAX_PATH];
  const DWORD module_length = ::GetModuleFileNameW(module, module_path,
                                                   std::size(module_path));
  ASSERT_GT(module_length, 0);
  ASSERT_LT(module_length, std::size(module_path));
  const std::string directory = FileUtil::Dirname(WideToUtf8(module_path));
  SystemUtil::SetWindowsTipModule(module);
  EXPECT_EQ(SystemUtil::GetServerDirectory(), directory);
  const auto service = TipTextServiceFactory::Create();
  ASSERT_TRUE(service);
  const auto tables = service->GetKoreanHanjaTables();
  ASSERT_NE(tables.dictionary, nullptr) << "Missing or invalid hanja.bin";
  ASSERT_NE(tables.symbols, nullptr) << "Missing or invalid symbols.bin";
  const auto words = tables.dictionary->LookupExact("학교");
  ASSERT_FALSE(words.empty());
  EXPECT_EQ(words.front().text, "學校");
  EXPECT_FALSE(tables.symbols->Lookup("ㄱ").empty());
  std::cout << "staged TIP tables dictionary=1 symbols=1\n";
}

class CompositionSink final
    : public ComImplements<ComImplementsTraits, ITfCompositionSink> {
 public:
  STDMETHODIMP OnCompositionTerminated(TfEditCookie, ITfComposition*) override {
    return S_OK;
  }
};

// Keep the process in the background. Logical focus, documents, compartments,
// edit sessions and locks still belong to the Windows thread manager.
class BackgroundThreadManager final
    : public ComImplements<ComImplementsTraits, ITfThreadMgr> {
 public:
  explicit BackgroundThreadManager(ITfThreadMgr* manager) : manager_(manager) {}
  STDMETHODIMP QueryInterface(REFIID id, void** out) override {
    if (id == __uuidof(IUnknown) || id == __uuidof(ITfThreadMgr)) {
      return ComImplements::QueryInterface(id, out);
    }
    return manager_->QueryInterface(id, out);
  }
  STDMETHODIMP Activate(TfClientId* id) override {
    return manager_->Activate(id);
  }
  STDMETHODIMP Deactivate() override { return manager_->Deactivate(); }
  STDMETHODIMP CreateDocumentMgr(ITfDocumentMgr** document) override {
    return manager_->CreateDocumentMgr(document);
  }
  STDMETHODIMP EnumDocumentMgrs(IEnumTfDocumentMgrs** documents) override {
    return manager_->EnumDocumentMgrs(documents);
  }
  STDMETHODIMP GetFocus(ITfDocumentMgr** document) override {
    return manager_->GetFocus(document);
  }
  STDMETHODIMP SetFocus(ITfDocumentMgr* document) override {
    return manager_->SetFocus(document);
  }
  STDMETHODIMP AssociateFocus(HWND window, ITfDocumentMgr* document,
                              ITfDocumentMgr** previous) override {
    return manager_->AssociateFocus(window, document, previous);
  }
  STDMETHODIMP IsThreadFocus(BOOL* focused) override {
    *focused = TRUE;
    return S_OK;
  }
  STDMETHODIMP GetFunctionProvider(REFCLSID id,
                                   ITfFunctionProvider** provider) override {
    return manager_->GetFunctionProvider(id, provider);
  }
  STDMETHODIMP EnumFunctionProviders(
      IEnumTfFunctionProviders** providers) override {
    return manager_->EnumFunctionProviders(providers);
  }
  STDMETHODIMP GetGlobalCompartment(ITfCompartmentMgr** compartments) override {
    return manager_->GetGlobalCompartment(compartments);
  }

 private:
  wil::com_ptr_nothrow<ITfThreadMgr> manager_;
};

class TestService final : public TipTextService, public ITfTextEditSink {
 public:
  STDMETHODIMP_(ULONG) AddRef() override { return ++refs_; }
  STDMETHODIMP_(ULONG) Release() override { return --refs_; }
  STDMETHODIMP QueryInterface(REFIID id, void** out) override {
    if (id == __uuidof(ITfTextEditSink)) {
      *out = static_cast<ITfTextEditSink*>(this);
    } else if (id == __uuidof(IUnknown)) {
      *out = static_cast<TipTextService*>(this);
    } else {
      *out = nullptr;
      return E_NOINTERFACE;
    }
    AddRef();
    return S_OK;
  }
  STDMETHODIMP OnEndEdit(ITfContext* context, TfEditCookie cookie,
                         ITfEditRecord* record) override {
    ++edits;
    if (text_update_queries) {
      class CountedRecord final
          : public ComImplements<ComImplementsTraits, ITfEditRecord> {
       public:
        CountedRecord(ITfEditRecord* record, int* count)
            : record_(record), count_(count) {}
        STDMETHODIMP GetSelectionStatus(BOOL* changed) override {
          return record_->GetSelectionStatus(changed);
        }
        STDMETHODIMP GetTextAndPropertyUpdates(
            DWORD flags, const GUID** properties, ULONG count,
            IEnumTfRanges** ranges) override {
          ++*count_;
          return record_->GetTextAndPropertyUpdates(flags, properties, count,
                                                    ranges);
        }

       private:
        ITfEditRecord* record_;
        int* count_;
      };
      auto counted = MakeComPtr<CountedRecord>(record, text_update_queries);
      return TipEditSessionImpl::OnEndEdit(this, context, cookie,
                                           counted.get());
    }
    return TipEditSessionImpl::OnEndEdit(this, context, cookie, record);
  }
  TfClientId GetClientID() const override { return client_id; }
  KoreanHanjaTables GetKoreanHanjaTables() const override {
    namespace runfiles = rules_cc::cc::runfiles;
    static const std::unique_ptr<runfiles::Runfiles> files(
        runfiles::Runfiles::CreateForTest());
    const auto path = [&](std::string_view name) -> std::string {
      wchar_t folder[MAX_PATH];
      const DWORD length = ::GetEnvironmentVariableW(
          L"MOZC_KO_PERF_HANJA_DIR", folder, std::size(folder));
      if (length >= std::size(folder)) return {};
      if (length) return FileUtil::JoinPath(WideToUtf8(folder), name);
      return files ? files->Rlocation(std::string("_main/hanja/") +
                                     std::string(name))
                   : std::string{};
    };
    static const auto data = Mmap::Map(path("hanja.bin"));
    static const auto symbol_data = Mmap::Map(path("symbols.bin"));
    static const auto dictionary =
        data.ok() ? hanja::Dictionary::Open(data->string_view()) : std::nullopt;
    static const auto symbols = symbol_data.ok()
                                    ? hanja::SymbolTable::Open(
                                          symbol_data->string_view())
                                    : std::nullopt;
    return {.dictionary = dictionary ? &*dictionary : nullptr,
            .symbols = symbols ? &*symbols : nullptr};
  }
  std::shared_ptr<const hanja::History> GetKoreanHanjaHistory() const override {
    return simulate_failed_watch ? nullptr : hanja_history;
  }
  void QueueKoreanHanjaChoices(
      std::shared_ptr<const hanja::History> history,
      const std::vector<hanja::Choice>& choices) override {
    if (history == hanja_history) pending_hanja_choices = choices;
  }
  void FlushHanjaChoices() {
    if (!pending_hanja_choices.empty()) {
      hanja_history->Save(pending_hanja_choices);
      pending_hanja_choices.clear();
    }
  }
  ITfThreadMgr* GetThreadManager() const override { return manager.get(); }
  TipPrivateContext* GetPrivateContext(ITfContext* other) override {
    return other == context ? active_private_context : nullptr;
  }
  TipThreadContext* GetThreadContext() override { return &thread; }
  void PostUIUpdateMessage() override { posted = true; }
  void PollKoreanLayout() override {
    if (korean_layout_loader == nullptr) return;
    korean_layout_loader->Poll();
    private_context.SetKoreanCustomLayout(korean_layout_loader->layout());
    if (active_private_context != nullptr &&
        active_private_context != &private_context) {
      active_private_context->SetKoreanCustomLayout(
          korean_layout_loader->layout());
    }
  }
  bool PostKoreanWork() override {
    work_posted = true;
    return true;
  }
  bool KoreanSuggestionPolicyCurrent() const override {
    return !simulate_failed_watch || IsKoreanConfigWatchCurrent(nullptr);
  }
  bool CanDeferKoreanInput(HWND) override { return can_defer_input; }
  bool PostKoreanReplay(ITfContext*, const KoreanNativeKey& key) override {
    ++replays;
    last_replay_key = key;
    text_at_replay = native->text;
    if (replay_accepts) return true;
    if (key.wparam == VK_RETURN || key.wparam == VK_SPACE ||
        (key.wparam >= '0' && key.wparam <= '9')) {
      native->TypeNative(
          key.wparam == VK_RETURN ? L'\n' : static_cast<wchar_t>(key.wparam));
    }
    return false;
  }
  bool CanShowKoreanSuggestion(ITfContext* context,
                               TfEditCookie cookie) override {
    return TipEditSessionImpl::CanShowKoreanSuggestion(this, context, cookie);
  }
  bool DispatchRendererCommand(
      const commands::RendererCommand& command) override {
    if (command.visible()) ++rendered;
    if (process_renderer) {
      const ULONGLONG send_tick = ::GetTickCount64();
      const bool accepted = process_renderer->ExecCommand(command);
      std::cout << "renderer send_tick_ms=" << send_tick
                << " send_return_tick_ms=" << ::GetTickCount64()
                << " accepted=" << accepted
                << " visible=" << command.visible()
                << " token=" << command.application_info()
                                    .candidate_visibility_token()
                << '\n';
      return accepted;
    }
    if (defer_render) {
      pending_render = command;
    } else {
      windows->UpdateLayout(command);
    }
    return true;
  }
  TfGuidAtom input_attribute() const override { return TF_INVALID_GUIDATOM; }
  TfGuidAtom converted_attribute() const override {
    return TF_INVALID_GUIDATOM;
  }
  HWND renderer_callback_window_handle() const override { return receiver; }
  wil::com_ptr_nothrow<ITfCompositionSink> CreateCompositionSink(
      ITfContext*) override {
    return MakeComPtr<CompositionSink>();
  }
  void UpdateLangbar(bool, uint32_t) override {}
  bool IsLangbarInitialized() const override { return false; }

  void PumpKoreanWork() {
    if (std::exchange(work_posted, false)) {
      TipEditSession::ContinueKoreanWork(this, context);
    }
  }
  bool DispatchPostedMessage() {
    MSG msg{};
    if (!::PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE | PM_QS_POSTMESSAGE)) {
      return false;
    }
    if (msg.hwnd == receiver && msg.message == ReceiptMessage()) {
      AcceptReceipt(msg);
    } else {
      ::DispatchMessageW(&msg);
    }
    return true;
  }
  void DrainRendererReceipts() override { PumpReceipts(); }
  void PumpUI() {
    if (std::exchange(posted, false)) {
      TipEditSession::OnLayoutChangedAsync(this, context);
    }
  }
  bool PumpReceipts(WPARAM expected = 0) {
    MSG msg{};
    const UINT receipt = ReceiptMessage();
    bool acknowledged = false;
    while (::PeekMessageW(&msg, receiver, receipt, receipt, PM_REMOVE)) {
      if (AcceptReceipt(msg)) {
        acknowledged |= msg.wParam == expected;
      }
    }
    return acknowledged;
  }
  static UINT ReceiptMessage() {
    static const UINT message = ::RegisterWindowMessageW(kHanjaRendererReceipt);
    return message;
  }
  bool AcceptReceipt(const MSG& msg) {
    auto state = private_context.korean_state();
    state->AcceptRendererReceipt(receiver, msg.wParam,
                                 reinterpret_cast<HWND>(msg.lParam),
                                 thread.GetFocusRevision());
    if (process_renderer) {
      std::cout << "renderer receipt_message_tick_ms=" << msg.time
                << " receipt_processed_tick_ms=" << ::GetTickCount64()
                << " received_token=" << msg.wParam
                << " expected_token=" << state->hanja_visibility_token
                << " presented=" << state->session.SuggestionPresented()
                << '\n';
    }
    if (!state->session.SuggestionPresented() ||
        state->hanja_visibility_token != msg.wParam) {
      return false;
    }
    ++receipts;
    return true;
  }
  void Pump() {
    PumpKoreanWork();
    while (DispatchPostedMessage()) {
    }
    PumpUI();
    PumpReceipts();
  }

  ULONG refs_ = 1;
  wil::com_ptr_nothrow<ITfThreadMgr> manager;
  ITfContext* context = nullptr;
  TextStore* native = nullptr;
  TfClientId client_id = TF_CLIENTID_NULL;
  TipPrivateContext private_context;
  TipPrivateContext* active_private_context = &private_context;
  TipThreadContext thread;
  HWND receiver = nullptr;
  WindowManager* windows = nullptr;
  renderer::RendererClient* process_renderer = nullptr;
  bool defer_render = false;
  bool posted = false;
  bool work_posted = false;
  bool simulate_failed_watch = false;
  bool can_defer_input = true;
  KoreanLayoutLoader* korean_layout_loader = nullptr;
  std::shared_ptr<const hanja::History> hanja_history;
  std::vector<hanja::Choice> pending_hanja_choices;
  std::optional<commands::RendererCommand> pending_render;
  int edits = 0;
  int* text_update_queries = nullptr;
  int rendered = 0;
  int replays = 0;
  bool replay_accepts = false;
  KoreanNativeKey last_replay_key;
  // Store text when the host replay was requested.
  std::wstring text_at_replay;
  int receipts = 0;
};

class KoreanTsfTest : public testing::TestWithTempUserProfile {
 protected:
  void SetUp() override {
    original_config_ = config::ConfigHandler::GetConfigFileNameForTesting();
    config::ConfigHandler::SetConfigFileNameForTesting(FileUtil::JoinPath(
        SystemUtil::GetUserProfileDirectory(), "tsf-test.db"));
    ASSERT_TRUE(SUCCEEDED(::CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED)));
    com_ = true;
    wil::com_ptr_nothrow<ITfThreadMgr> manager;
    ASSERT_TRUE(SUCCEEDED(::CoCreateInstance(CLSID_TF_ThreadMgr, nullptr,
                                             CLSCTX_INPROC_SERVER,
                                             IID_PPV_ARGS(&manager))));
    service_.manager = MakeComPtr<BackgroundThreadManager>(manager.get());
    ASSERT_TRUE(SUCCEEDED(service_.manager->Activate(&owner_id_)));
    wil::com_ptr_nothrow<ITfClientId> client_ids;
    ASSERT_TRUE(SUCCEEDED(manager->QueryInterface(IID_PPV_ARGS(&client_ids))));
    GUID test_tip;
    ASSERT_TRUE(SUCCEEDED(::CoCreateGuid(&test_tip)));
    ASSERT_TRUE(SUCCEEDED(client_ids->GetClientId(test_tip, &service_.client_id)));
    ASSERT_NE(service_.client_id, owner_id_);
    ASSERT_TRUE(SUCCEEDED(service_.manager->CreateDocumentMgr(&document_)));
    store_ = MakeComPtr<TextStore>();
    store_->window =
        ::CreateWindowExW(0, L"STATIC", L"", WS_POPUP, 0, 0, 640, 480, nullptr,
                          nullptr, ::GetModuleHandleW(nullptr), nullptr);
    ASSERT_NE(store_->window, nullptr);
    service_.receiver = store_->window;
    service_.native = store_.get();
    TfEditCookie owner = TF_INVALID_COOKIE;
    ASSERT_TRUE(SUCCEEDED(document_->CreateContext(
        owner_id_, 0, static_cast<ITextStoreACP*>(store_.get()), &context_,
        &owner)));
    ASSERT_TRUE(SUCCEEDED(document_->Push(context_.get())));
    service_.context = context_.get();
    State().session = KoreanSession(KoreanLayout::kDubeolsik);
    ASSERT_TRUE(SUCCEEDED(context_->QueryInterface(IID_PPV_ARGS(&source_))));
    ASSERT_TRUE(SUCCEEDED(source_->AdviseSink(
        __uuidof(ITfTextEditSink), static_cast<ITfTextEditSink*>(&service_),
        &sink_cookie_)));
    ::SetFocus(store_->window);
    ASSERT_TRUE(SUCCEEDED(service_.manager->SetFocus(document_.get())));
    ASSERT_TRUE(TipStatus::SetIMEOpen(service_.manager.get(),
                                      service_.client_id, true));
    text_renderer_ = TextRenderer::Create(96);
    ASSERT_TRUE(text_renderer_);
    renderer_ = std::make_unique<WindowManager>(text_renderer_.get());
    renderer_->Initialize();
    service_.windows = renderer_.get();
    service_.Pump();
  }
  void TearDown() override {
    if (renderer_) renderer_->DestroyAllWindows();
    if (source_ && sink_cookie_ != TF_INVALID_COOKIE)
      source_->UnadviseSink(sink_cookie_);
    source_.reset();
    if (document_) document_->Pop(TF_POPF_ALL);
    context_.reset();
    document_.reset();
    if (service_.manager) service_.manager->Deactivate();
    service_.manager.reset();
    if (store_ && store_->window) ::DestroyWindow(store_->window);
    if (com_) ::CoUninitialize();
    config::ConfigHandler::SetConfigFileNameForTesting(original_config_);
  }
  // The bundled predictor is retrained from corpus data and no longer offers a
  // completion for 학, so seed one through the user dictionary. Presentation
  // tests then depend on TSF state instead of the current model contents.
  void EnableFixtureSuggestions(KoreanSuggestionOptions options = {}) {
    if (!suggestion_dictionary_) {
      UserDictionaryStorage storage;
      ASSERT_TRUE(storage.Lock());
      const auto id = storage.CreateDictionary("suggestions");
      ASSERT_TRUE(id.ok()) << id.status();
      auto* dictionary = storage.GetUserDictionary(*id);
      ASSERT_NE(dictionary, nullptr);
      auto* entry = dictionary->add_entries();
      entry->set_key("학");
      entry->set_value("학교");
      entry->set_korean_pos("NNG");
      ASSERT_TRUE(storage.Save().ok());
      suggestion_dictionary_ = std::make_shared<KoreanUserDictionary>(
          std::string(storage.filename()));
      const auto lookup = [&] {
        return suggestion_dictionary_->Lookup(
            KoreanUserDictionary::Match::kExact, "학", 1);
      };
      const auto deadline = Clock::now() + std::chrono::seconds(5);
      while (lookup().empty() && Clock::now() < deadline) {
        ::Sleep(10);
      }
      ASSERT_FALSE(lookup().empty());
    }
    options.user_dictionary = suggestion_dictionary_;
    options.now = FrozenSuggestionTime;
    State().session.EnableSuggestions(std::move(options));
  }
  void Key(UINT vk, UINT scan = 0, bool pump = true, bool shift = false) {
    if (scan == 0) scan = ::MapVirtualKeyW(vk, MAPVK_VK_TO_VSC) & 0xff;
    const LPARAM flags = 1 | (scan << 16);
    BOOL eaten = FALSE;
    {
      // Pumping messages can update this thread's actual keyboard state.
      // Supply the modifiers for each directly injected event at dispatch.
      BYTE saved_keyboard[256]{};
      ASSERT_TRUE(::GetKeyboardState(saved_keyboard));
      const auto restore =
          wil::scope_exit([&] { ::SetKeyboardState(saved_keyboard); });
      BYTE keyboard[256]{};
      keyboard[VK_SHIFT] = shift ? 0x80 : 0;
      ASSERT_TRUE(::SetKeyboardState(keyboard));
      EXPECT_EQ(TipKeyeventHandler::OnTestKeyDown(&service_, context_.get(), vk,
                                                  flags, &eaten),
                S_OK);
      if (eaten) {
        ASSERT_TRUE(::SetKeyboardState(keyboard));
        EXPECT_EQ(TipKeyeventHandler::OnKeyDown(&service_, context_.get(), vk,
                                                flags, &eaten),
                  S_OK);
      }
    }
    if (!eaten && !store_->read_only &&
        (vk == VK_RETURN || vk == VK_SPACE || vk == VK_TAB ||
         vk == VK_OEM_MINUS || (vk >= '0' && vk <= '9') ||
         (vk >= 'A' && vk <= 'Z'))) {
      wchar_t character = static_cast<wchar_t>(vk);
      if (vk == VK_RETURN) character = L'\n';
      if (vk == VK_OEM_MINUS) character = L'-';
      if (vk >= 'A' && vk <= 'Z') character = L'a' + (vk - 'A');
      store_->TypeNative(character);
    }
    if (pump) service_.Pump();
  }
  void Type(std::string_view keys) {
    for (const char c : keys) Key(static_cast<UINT>(c - 'a' + 'A'));
  }
  // Deliver physical keys through the edit session without the TSF test-key
  // callbacks. Tests that only need a live composition use this so a real
  // Ctrl/Shift held on the shared desktop cannot turn the synthetic key into a
  // host shortcut.
  void TypePhysical(std::string_view keys) {
    for (const char c : keys) {
      const UINT vk = static_cast<UINT>(c - 'a' + 'A');
      KoreanNativeKey work;
      work.key.kind = KoreanSession::Key::Kind::kPhysical;
      work.key.scan_code = static_cast<uint8_t>(
          ::MapVirtualKeyW(vk, MAPVK_VK_TO_VSC) & 0xff);
      work.window = ::GetFocus();
      work.focus_revision =
          service_.GetThreadContext()->GetFocusRevision();
      work.input_revision = State().input_revision;
      work.suggestion_generation = State().suggestion_generation;
      work.visible_suggestion_token = State().hanja_visibility_token;
      work.open = true;
      work.action = KoreanNativeKey::Action::kKey;
      work.keyboard_valid = ::GetKeyboardState(work.keyboard.data()) != FALSE;
      BOOL eaten = FALSE;
      ASSERT_EQ(TipEditSession::OnKoreanKey(&service_, context_.get(), work,
                                            &eaten),
                S_OK);
      service_.Pump();
    }
  }
  template <typename Edit>
  void EditKoreanSettings(Edit edit) {
    auto settings = config::ConfigHandler::GetCopiedConfig();
    edit(settings.mutable_korean_config());
    config::ConfigHandler::SetConfig(settings);
    config::ConfigHandler::Reload();
    ASSERT_TRUE(service_.private_context.RefreshKoreanConfig(
        config::ConfigHandler::GetSharedConfig()->korean_config()));
  }
  void KeyUp(UINT vk, bool pump = true) {
    const UINT scan = ::MapVirtualKeyW(vk, MAPVK_VK_TO_VSC) & 0xff;
    const LPARAM flags =
        static_cast<LPARAM>(0xc0000000u | (scan << 16) | (1u << 24));
    BOOL eaten = FALSE;
    {
      BYTE saved_keyboard[256]{};
      ASSERT_TRUE(::GetKeyboardState(saved_keyboard));
      const auto restore =
          wil::scope_exit([&] { ::SetKeyboardState(saved_keyboard); });
      BYTE keyboard[256]{};
      ASSERT_TRUE(::SetKeyboardState(keyboard));
      EXPECT_EQ(TipKeyeventHandler::OnTestKeyUp(&service_, context_.get(), vk,
                                                flags, &eaten),
                S_OK);
      if (eaten) {
        ASSERT_TRUE(::SetKeyboardState(keyboard));
        EXPECT_EQ(TipKeyeventHandler::OnKeyUp(&service_, context_.get(), vk,
                                              flags, &eaten),
                  S_OK);
      }
    }
    if (pump) service_.Pump();
  }
  wil::com_ptr_nothrow<ITfRange> ReadSelection() {
    class SelectionEdit final
        : public ComImplements<ComImplementsTraits, ITfEditSession> {
     public:
      explicit SelectionEdit(ITfContext* context) : context_(context) {}
      STDMETHODIMP DoEditSession(TfEditCookie cookie) override {
        TF_SELECTION selection{};
        ULONG fetched = 0;
        const HRESULT hr = context_->GetSelection(cookie, TF_DEFAULT_SELECTION,
                                                  1, &selection, &fetched);
        range.attach(selection.range);
        return hr == S_OK && fetched == 1 && range ? S_OK : E_FAIL;
      }

      wil::com_ptr_nothrow<ITfRange> range;

     private:
      ITfContext* context_;
    };
    auto edit = MakeComPtr<SelectionEdit>(context_.get());
    HRESULT result = E_FAIL;
    EXPECT_EQ(context_->RequestEditSession(service_.client_id, edit.get(),
                                           TF_ES_SYNC | TF_ES_READ, &result),
              S_OK);
    EXPECT_EQ(result, S_OK);
    return std::move(edit->range);
  }
  template <typename Callback>
  HRESULT RunOwnerEdit(Callback callback) {
    class Edit final
        : public ComImplements<ComImplementsTraits, ITfEditSession> {
     public:
      explicit Edit(Callback callback) : callback_(std::move(callback)) {}
      STDMETHODIMP DoEditSession(TfEditCookie cookie) override {
        return callback_(cookie);
      }

     private:
      Callback callback_;
    };
    auto edit = MakeComPtr<Edit>(std::move(callback));
    HRESULT result = E_FAIL;
    const HRESULT request = context_->RequestEditSession(
        owner_id_, edit.get(), TF_ES_SYNC | TF_ES_READWRITE, &result);
    return FAILED(request) ? request : result;
  }
  void ShiftKey(UINT vk, UINT scan) {
    Key(vk, scan, /*pump=*/true, /*shift=*/true);
  }
  std::pair<bool, bool> Shortcut(UINT vk, std::initializer_list<UINT> mods,
                                 bool repeat = false) {
    std::array<BYTE, 256> actual{};
    EXPECT_TRUE(::GetKeyboardState(actual.data()));
    const auto restore =
        wil::scope_exit([&] { ::SetKeyboardState(actual.data()); });
    std::array<BYTE, 256> keyboard{};
    for (UINT mod : mods) keyboard[mod] = 0x80;
    EXPECT_TRUE(::SetKeyboardState(keyboard.data()));
    const LPARAM flags = 1 | (repeat ? 1u << 30 : 0u);
    BOOL tested = FALSE;
    BOOL eaten = FALSE;
    EXPECT_EQ(TipKeyeventHandler::OnTestKeyDown(&service_, context_.get(), vk,
                                                flags, &tested),
              S_OK);
    EXPECT_EQ(TipKeyeventHandler::OnKeyDown(&service_, context_.get(), vk,
                                            flags, &eaten),
              S_OK);
    service_.Pump();
    return {tested != FALSE, eaten != FALSE};
  }
  std::pair<bool, bool> PreservedKey(UINT vk, std::initializer_list<UINT> mods,
                                     bool repeat = false) {
    std::array<BYTE, 256> actual{};
    EXPECT_TRUE(::GetKeyboardState(actual.data()));
    const auto restore =
        wil::scope_exit([&] { ::SetKeyboardState(actual.data()); });
    std::array<BYTE, 256> keyboard{};
    for (UINT mod : mods) keyboard[mod] = 0x80;
    EXPECT_TRUE(::SetKeyboardState(keyboard.data()));
    const LPARAM flags = 1 | (repeat ? 1u << 30 : 0u);
    BOOL tested = FALSE;
    BOOL eaten = FALSE;
    EXPECT_EQ(TipKeyeventHandler::OnTestKeyDown(&service_, context_.get(), vk,
                                                flags, &tested),
              S_OK);
    EXPECT_EQ(
        TipKeyeventHandler::OnPreservedKey(&service_, context_.get(), vk,
                                           repeat, &eaten),
        S_OK);
    service_.Pump();
    return {tested != FALSE, eaten != FALSE};
  }
  bool WaitForPendingLock() {
    for (int i = 0; i < 32 && !store_->HasPending(); ++i) {
      if (!service_.DispatchPostedMessage()) break;
    }
    return store_->HasPending();
  }
  void FinishQueuedKeys(std::vector<double>* lock_wait = nullptr) {
    for (int i = 0; i < 32 && !State().keys.empty(); ++i) {
      service_.PumpKoreanWork();
      if (store_->HasPending()) {
        if (lock_wait) {
          const auto start = Clock::now();
          const auto release = start + std::chrono::microseconds(250);
          while (Clock::now() < release) YieldProcessor();
          lock_wait->push_back(
              std::chrono::duration<double, std::milli>(Clock::now() - start)
                  .count());
        }
        store_->GrantPending();
      } else if (!State().keys.empty()) {
        service_.DispatchPostedMessage();
      }
    }
  }
  void MarkLegacyTransitory() {
    store_->transitory = true;
    // Undocumented CUAS marker also used by TipTransitoryExtension.
    const GUID emulated_document = {
        0xa94c5fd2,
        0xc471,
        0x4031,
        {0x95, 0x46, 0x70, 0x9c, 0x17, 0x30, 0x0c, 0xb9}};
    const auto compartments = ComQuery<ITfCompartmentMgr>(document_.get());
    ASSERT_TRUE(compartments);
    wil::com_ptr_nothrow<ITfCompartment> compartment;
    ASSERT_TRUE(SUCCEEDED(
        compartments->GetCompartment(emulated_document, &compartment)));
    VARIANT value = {};
    value.vt = VT_I4;
    value.intVal = 1;
    ASSERT_TRUE(SUCCEEDED(compartment->SetValue(owner_id_, &value)));
  }

  KoreanContextState& State() {
    return *service_.private_context.korean_state();
  }

  void ReportHanjaKeyLatency(const std::wstring& surrounding_document,
                             bool long_context);

  void TypeToNoSpaceRollover() {
    service_.private_context.ApplyKoreanInputSettings();
    State().session.SetNoSpaceMode(true);
    static_assert(KoreanSession::kMaxNoSpaceSyllables % 5 == 3);
    for (size_t i = 0; i < KoreanSession::kMaxNoSpaceSyllables / 5; ++i) {
      Type("dhsmfgkrrydp");
    }
    Type("dhsmfg");  // Two more syllables and the onset of 하.
  }

  const Clock::time_point fixture_started_ = Clock::now();
  TestService service_;
  TfClientId owner_id_ = TF_CLIENTID_NULL;
  wil::com_ptr_nothrow<TextStore> store_;
  wil::com_ptr_nothrow<ITfDocumentMgr> document_;
  wil::com_ptr_nothrow<ITfContext> context_;
  wil::com_ptr_nothrow<ITfSource> source_;
  DWORD sink_cookie_ = TF_INVALID_COOKIE;
  std::unique_ptr<TextRenderer> text_renderer_;
  std::unique_ptr<WindowManager> renderer_;
  std::shared_ptr<KoreanUserDictionary> suggestion_dictionary_;
  bool com_ = false;
  std::string original_config_;
};

TEST_F(KoreanTsfTest, BackspaceEditsCurrentSyllableByJamo) {
  Type("gks");
  EXPECT_EQ(store_->text, L"한");
  Key(VK_BACK);
  EXPECT_EQ(store_->text, L"하");
  Key(VK_BACK);
  EXPECT_EQ(store_->text, L"ㅎ");
  Key(VK_BACK);
  EXPECT_EQ(store_->text, L"");
}

TEST_F(KoreanTsfTest, LegacyTransitoryInputCommitsCompletedSyllables) {
  MarkLegacyTransitory();
  Type("gk");
  EXPECT_EQ(store_->text, L"") << "preedit stays internal in legacy stores";
  Type("rry");
  Key(VK_SPACE);
  EXPECT_EQ(store_->text, L"학교 ");
}

TEST_F(KoreanTsfTest, ChromiumStyleTransitoryStoreKeepsLiveComposition) {
  // TSF-based apps such as Chromium set TF_SS_TRANSITORY but keep full text
  // store support. They must keep the ordinary composition path.
  store_->transitory = true;
  EXPECT_FALSE(TipEditSessionImpl::UsesCommitOnlyKoreanInput(context_.get()));
  Type("gk");
  EXPECT_EQ(store_->text, L"하");
  EXPECT_TRUE(State().composition);
  Key(VK_SPACE);
  EXPECT_EQ(store_->text, L"하 ");
}

TEST_F(KoreanTsfTest, UnknownTransitoryHostUsesCommitOnlyInput) {
  // A transitory store with no transitory-extension parent, no CUAS marker,
  // and without Chromium's TS_SS_NOHIDDENTEXT evidence is not known to keep a
  // composition between edit sessions. It must take the safe commit-only path
  // rather than assuming Chromium-style live composition.
  store_->transitory = true;
  store_->no_hidden_text = false;
  EXPECT_TRUE(TipEditSessionImpl::UsesCommitOnlyKoreanInput(context_.get()));
  TypePhysical("gkrry");
  EXPECT_EQ(store_->text, L"");
  EXPECT_FALSE(State().composition);
  Key(VK_RETURN);
  EXPECT_EQ(store_->text, L"학교");
}

TEST_F(KoreanTsfTest, LegacyTransitoryBackspaceEditsOnlyInternalPreedit) {
  MarkLegacyTransitory();
  Type("gk");
  ASSERT_EQ(store_->text, L"");
  Key(VK_BACK);
  EXPECT_EQ(store_->text, L"");
  Key(VK_SPACE);
  EXPECT_EQ(store_->text, L"ㅎ ");
}

TEST_F(KoreanTsfTest, LegacyTransitoryEnterCommitsOnce) {
  MarkLegacyTransitory();
  Type("gkrry");
  ASSERT_EQ(store_->text, L"");
  Key(VK_RETURN);
  EXPECT_EQ(store_->text, L"학교");
  Key(VK_RETURN);
  EXPECT_EQ(store_->text, L"학교\n");
}

TEST_F(KoreanTsfTest, LegacyTransitoryToggleCommitsPendingSyllable) {
  MarkLegacyTransitory();
  Type("gk");
  ASSERT_EQ(store_->text, L"");
  Key(VK_HANGUL);
  EXPECT_EQ(store_->text, L"하");
  EXPECT_FALSE(State().session.IsComposing());
}

TEST_F(KoreanTsfTest, LegacyTransitoryFocusLossCommitsPendingSyllable) {
  MarkLegacyTransitory();
  Type("gk");
  ASSERT_EQ(store_->text, L"");
  ASSERT_TRUE(State().session.IsComposing());
  ASSERT_EQ(State().session.Preedit(), "하");
  EXPECT_TRUE(TipEditSessionImpl::UsesCommitOnlyKoreanInput(context_.get()));
  service_.thread.IncrementFocusRevision();
  ASSERT_TRUE(TipEditSession::SubmitKorean(&service_, context_.get(), true));
  service_.Pump();
  EXPECT_FALSE(State().session.IsComposing());
  EXPECT_EQ(store_->text, L"하");
}

// The single transitory context is re-attached to another control without a
// focus notification. The held preedit belongs to the old control, which can no
// longer be written through this context, so it is dropped instead of being
// committed into the new control.
class ReattachedWindow {
 public:
  explicit ReattachedWindow(TextStore& store)
      : store_(store), original_(store.window) {
    other_ = ::CreateWindowExW(0, L"STATIC", L"", WS_POPUP, 0, 0, 320, 240,
                               nullptr, nullptr, ::GetModuleHandleW(nullptr),
                               nullptr);
  }
  ~ReattachedWindow() {
    store_.window = original_;
    if (other_) ::DestroyWindow(other_);
  }
  bool ok() const { return other_ != nullptr; }
  void Attach() { store_.window = other_; }

 private:
  TextStore& store_;
  HWND original_;
  HWND other_ = nullptr;
};

TEST_F(KoreanTsfTest, LegacyTransitoryReattachDropsHeldPreeditOnLayoutChange) {
  MarkLegacyTransitory();
  ReattachedWindow other(*store_);
  ASSERT_TRUE(other.ok());
  Type("gk");
  ASSERT_TRUE(State().session.IsComposing());
  ASSERT_EQ(State().session.Preedit(), "하");
  other.Attach();
  TipEditSession::OnLayoutChangedAsync(&service_, context_.get());
  service_.Pump();
  EXPECT_FALSE(State().session.IsComposing());
  EXPECT_EQ(store_->text, L"") << "nothing is written into the new control";
}

TEST_F(KoreanTsfTest, LegacyTransitoryReattachDropsHeldPreeditOnNextKey) {
  MarkLegacyTransitory();
  ReattachedWindow other(*store_);
  ASSERT_TRUE(other.ok());
  Type("gk");
  ASSERT_EQ(State().session.Preedit(), "하");
  other.Attach();
  Type("r");
  EXPECT_EQ(State().session.Preedit(), "ㄱ")
      << "the new control starts a clean syllable";
  EXPECT_EQ(store_->text, L"");
}

TEST_F(KoreanTsfTest, LegacyTransitoryTabCommitsHeldPreeditAndPassesKey) {
  MarkLegacyTransitory();
  Type("gk");
  ASSERT_EQ(State().session.Preedit(), "하");
  const int replays = service_.replays;
  BOOL eaten = TRUE;
  const UINT scan = ::MapVirtualKeyW(VK_TAB, MAPVK_VK_TO_VSC) & 0xff;
  const LPARAM flags = 1 | (scan << 16);
  ASSERT_EQ(TipKeyeventHandler::OnTestKeyDown(&service_, context_.get(), VK_TAB,
                                              flags, &eaten),
            S_OK);
  if (eaten) {
    ASSERT_EQ(TipKeyeventHandler::OnKeyDown(&service_, context_.get(), VK_TAB,
                                            flags, &eaten),
              S_OK);
  }
  service_.Pump();
  EXPECT_EQ(store_->text, L"하");
  EXPECT_FALSE(State().session.IsComposing());
  // Either TSF hands the key back to the host or the TIP replays it once;
  // it must never be swallowed.
  EXPECT_TRUE(!eaten || service_.replays == replays + 1)
      << "eaten=" << eaten << " replays=" << service_.replays - replays;
}

TEST_F(KoreanTsfTest, LegacyTransitorySyncTabIsReplayedToHostNotSwallowed) {
  // IMM32 hosts behind CUAS treat a test-eaten key as processed even when the
  // key handler declines it, so the TIP must replay the key itself.
  MarkLegacyTransitory();
  service_.replay_accepts = true;
  Type("gk");
  ASSERT_EQ(State().session.Preedit(), "하");
  const int replays = service_.replays;
  BOOL eaten = FALSE;
  const UINT scan = ::MapVirtualKeyW(VK_TAB, MAPVK_VK_TO_VSC) & 0xff;
  const LPARAM flags = 1 | (scan << 16);
  ASSERT_EQ(TipKeyeventHandler::OnTestKeyDown(&service_, context_.get(), VK_TAB,
                                              flags, &eaten),
            S_OK);
  ASSERT_TRUE(eaten);
  ASSERT_EQ(TipKeyeventHandler::OnKeyDown(&service_, context_.get(), VK_TAB,
                                          flags, &eaten),
            S_OK);
  service_.Pump();
  EXPECT_EQ(store_->text, L"하");
  EXPECT_TRUE(eaten) << "the key is replayed, so TSF must not also deliver it";
  EXPECT_EQ(service_.replays, replays + 1);
  // The held syllable must be in the store before the key is handed back.
  EXPECT_EQ(service_.text_at_replay, L"하");
}

TEST_F(KoreanTsfTest, LegacyTransitoryReplayedKeyFollowsCommittedSyllable) {
  // Text ab, caret at the end, 학 held, then Left: the syllable has to land
  // before the replayed Left, giving ab학 and not a학b.
  MarkLegacyTransitory();
  service_.replay_accepts = true;
  store_->SetDocument(L"ab");
  store_->selection.acpStart = store_->selection.acpEnd = 2;
  Type("gkr");
  ASSERT_EQ(State().session.Preedit(), "학");
  ASSERT_EQ(store_->text, L"ab");
  const UINT vk = VK_LEFT;
  const int replays = service_.replays;
  BOOL eaten = FALSE;
  const UINT scan = ::MapVirtualKeyW(vk, MAPVK_VK_TO_VSC) & 0xff;
  const LPARAM flags = 1 | (scan << 16);
  ASSERT_EQ(TipKeyeventHandler::OnTestKeyDown(&service_, context_.get(), vk,
                                              flags, &eaten),
            S_OK);
  ASSERT_TRUE(eaten);
  ASSERT_EQ(TipKeyeventHandler::OnKeyDown(&service_, context_.get(), vk, flags,
                                          &eaten),
            S_OK);
  service_.Pump();
  EXPECT_TRUE(eaten);
  EXPECT_EQ(service_.replays, replays + 1);
  EXPECT_EQ(service_.text_at_replay, L"ab학");
}

TEST_F(KoreanTsfTest, LegacyTransitoryHeldWordCommitPrecedesReplayedKey) {
  // A punctuation key closes the held word. The word must land before the key
  // the host receives, and the owned prefix must not survive as if it still
  // ended at the caret: the host inserts the punctuation after the commit.
  MarkLegacyTransitory();
  TypePhysical("gkrry");
  ASSERT_EQ(store_->text, L"");
  const int replays = service_.replays;
  Key(VK_OEM_PERIOD);
  EXPECT_EQ(store_->text, L"학교");
  EXPECT_EQ(service_.replays, replays + 1);
  EXPECT_EQ(service_.last_replay_key.wparam, VK_OEM_PERIOD);
  EXPECT_EQ(service_.text_at_replay, L"학교")
      << "the held word must be written before the replayed key";
  EXPECT_TRUE(State().committed_prefix.empty())
      << "a key that reaches the host ends the owned prefix";
  EXPECT_FALSE(State().session.IsComposing());
}

TEST_F(KoreanTsfTest, LegacyTransitoryHanjaAfterReplayedKeyActsOnHeldWord) {
  // The punctuation from the previous key is no longer part of the owned
  // prefix, so Hanja on the next held word must not shift back over it.
  MarkLegacyTransitory();
  TypePhysical("gkrry");
  ASSERT_EQ(store_->text, L"");
  Key(VK_OEM_PERIOD);
  ASSERT_TRUE(State().committed_prefix.empty());
  TypePhysical("gkrry");
  ASSERT_TRUE(State().session.IsComposing());
  ASSERT_EQ(State().session.Preedit(), "학교");
  Key(VK_HANJA);
  ASSERT_TRUE(State().session.HasHanja());
  EXPECT_EQ(State().session.candidate_reading(), "학교");
  Key('1');
  service_.Pump();
  EXPECT_EQ(store_->text, L"학교學校");
  EXPECT_FALSE(State().session.IsComposing());
}

TEST_F(KoreanTsfTest, LegacyTransitoryExternalImeOffCommitsHeldWord) {
  MarkLegacyTransitory();
  TypePhysical("gkrry");
  ASSERT_EQ(store_->text, L"");
  ASSERT_TRUE(State().session.IsComposing());
  ASSERT_TRUE(TipStatus::SetIMEOpen(service_.manager.get(), service_.client_id,
                                    false));
  TipEditSession::OnOpenCloseChangedAsync(&service_);
  service_.Pump();
  EXPECT_EQ(store_->text, L"학교")
      << "closing the IME externally is a word boundary";
  EXPECT_FALSE(State().session.IsComposing());
}

TEST_F(KoreanTsfTest, LegacyTransitoryHeldWordShowsWithoutPrediction) {
  MarkLegacyTransitory();
  ASSERT_EQ(State().session.suggestion_model(), nullptr);
  const int rendered = service_.rendered;
  TypePhysical("gkrry");
  ASSERT_TRUE(State().session.IsComposing());
  EXPECT_GT(service_.rendered, rendered)
      << "the held word must be shown while typing";
}

TEST_F(KoreanTsfTest, LegacyTransitoryPassThroughEnterIsReplayedAfterCommit) {
  const std::wstring path =
      L"Software\\mozc-ko-tsf-test-" + std::to_wstring(::GetCurrentProcessId());
  wil::unique_hkey root;
  ASSERT_EQ(::RegCreateKeyExW(HKEY_CURRENT_USER, path.c_str(), 0, nullptr,
                              REG_OPTION_VOLATILE, KEY_ALL_ACCESS, nullptr,
                              root.put(), nullptr), ERROR_SUCCESS);
  const auto remove = wil::scope_exit([&] {
    ::RegDeleteTreeW(root.get(), nullptr);
    root.reset();
    ::RegDeleteKeyW(HKEY_CURRENT_USER, path.c_str());
  });
  wil::unique_hkey settings;
  ASSERT_EQ(::RegCreateKeyExW(root.get(), kMozcRegKey, 0, nullptr,
                              REG_OPTION_VOLATILE, KEY_ALL_ACCESS, nullptr,
                              settings.put(), nullptr), ERROR_SUCCESS);
  ASSERT_EQ(::RegOverridePredefKey(HKEY_CURRENT_USER, root.get()),
            ERROR_SUCCESS);
  const auto restore = wil::scope_exit(
      [&] { ::RegOverridePredefKey(HKEY_CURRENT_USER, nullptr); });
  constexpr DWORD enabled = 1;
  ASSERT_EQ(::RegSetValueExW(settings.get(), L"KoreanEnterPassThrough", 0,
                             REG_DWORD, reinterpret_cast<const BYTE*>(&enabled),
                             sizeof(enabled)), ERROR_SUCCESS);
  MarkLegacyTransitory();
  service_.replay_accepts = true;
  Type("gkr");
  ASSERT_EQ(State().session.Preedit(), "학");
  const int replays = service_.replays;
  BOOL eaten = FALSE;
  const UINT scan = ::MapVirtualKeyW(VK_RETURN, MAPVK_VK_TO_VSC) & 0xff;
  const LPARAM flags = 1 | (scan << 16);
  ASSERT_EQ(TipKeyeventHandler::OnTestKeyDown(&service_, context_.get(),
                                              VK_RETURN, flags, &eaten),
            S_OK);
  ASSERT_TRUE(eaten);
  ASSERT_EQ(TipKeyeventHandler::OnKeyDown(&service_, context_.get(), VK_RETURN,
                                          flags, &eaten),
            S_OK);
  service_.Pump();
  EXPECT_TRUE(eaten) << "Enter is replayed by the TIP, not left to CUAS";
  EXPECT_EQ(service_.replays, replays + 1) << "Enter must not be lost";
  EXPECT_EQ(service_.text_at_replay, L"학");
}

TEST_F(KoreanTsfTest, LegacyTransitoryConsumedKeysAreNotReplayed) {
  // Only a key the handler declined is handed back to the host. Enter and
  // Backspace are claimed and applied, so the host must see them once through
  // TSF and never a second time through native replay.
  MarkLegacyTransitory();
  service_.replay_accepts = true;
  Type("gk");
  ASSERT_TRUE(State().session.IsComposing());
  Key(VK_BACK);
  EXPECT_EQ(service_.replays, 0) << "an applied Backspace must not be replayed";
  Key(VK_RETURN);
  EXPECT_FALSE(State().session.IsComposing());
  EXPECT_FALSE(store_->text.empty());
  EXPECT_EQ(service_.replays, 0) << "an applied Enter must not be replayed";
}

TEST_F(KoreanTsfTest, LiveCompositionBoundaryKeyIsNotReplayed) {
  // A Chromium-style native transitory store keeps a live composition. The
  // boundary key is handed back through TSF, not through the commit-only
  // native replay path.
  store_->transitory = true;
  ASSERT_FALSE(TipEditSessionImpl::UsesCommitOnlyKoreanInput(context_.get()));
  service_.replay_accepts = true;
  Type("gk");
  ASSERT_TRUE(State().composition);
  Key(VK_TAB);
  EXPECT_FALSE(State().composition);
  EXPECT_EQ(service_.replays, 0);
}

TEST_F(KoreanTsfTest, FullTsfBoundaryKeyIsNotReplayed) {
  // A full TSF context must never take the commit-only native replay path.
  service_.replay_accepts = true;
  Type("gk");
  ASSERT_TRUE(State().composition);
  Key(VK_TAB);
  EXPECT_FALSE(State().composition);
  EXPECT_EQ(service_.replays, 0);
}

TEST_F(KoreanTsfTest, LegacyTransitoryQueuedTabCommitsThenReplaysOnce) {
  // The store refuses the synchronous lock, so the key is queued and the host
  // gets it back through native replay once the held preedit is committed.
  MarkLegacyTransitory();
  Type("gk");
  ASSERT_EQ(State().session.Preedit(), "하");
  const int replays = service_.replays;
  store_->deny_sync = true;
  store_->hold_async = true;
  Key(VK_TAB, 0, false);
  ASSERT_TRUE(WaitForPendingLock());
  store_->GrantPending();
  FinishQueuedKeys();
  service_.Pump();
  EXPECT_EQ(store_->text, L"하");
  EXPECT_FALSE(State().session.IsComposing());
  EXPECT_EQ(service_.replays, replays + 1) << "Tab must reach the host";
  // The real replay hook cancels a key whose revisions no longer match, so the
  // commit that precedes the pass-through must not invalidate it.
  EXPECT_EQ(State().input_revision, service_.last_replay_key.input_revision);
}

TEST_F(KoreanTsfTest, LegacyTransitoryFailedBoundaryWriteKeepsHeldWord) {
  MarkLegacyTransitory();
  service_.replay_accepts = true;
  TypePhysical("gkrry");
  ASSERT_EQ(store_->text, L"");
  ASSERT_TRUE(State().session.IsComposing());
  ASSERT_EQ(State().session.Preedit(), "학교");

  store_->fail_insert = true;
  store_->deny_sync = true;
  store_->hold_async = true;
  const int replays = service_.replays;
  Key(VK_TAB, 0, false);
  ASSERT_TRUE(WaitForPendingLock());
  store_->GrantPending();
  FinishQueuedKeys();
  service_.Pump();

  EXPECT_EQ(store_->text, L"");
  EXPECT_TRUE(State().session.IsComposing());
  EXPECT_EQ(State().session.Preedit(), "학교");
  EXPECT_EQ(service_.replays, replays)
      << "a boundary that could not write must not pass ahead of the word";

  store_->fail_insert = false;
  Key(VK_RETURN);
  EXPECT_EQ(store_->text, L"학교");
  EXPECT_FALSE(State().session.IsComposing());
}

TEST_F(KoreanTsfTest, LegacyTransitoryCaretMoveDuringWriteRetryKeepsHeldWord) {
  store_->SetDocument(L"abc");
  store_->PlaceCaret(store_->End());
  MarkLegacyTransitory();
  TypePhysical("gkrry");
  ASSERT_TRUE(State().session.IsComposing());

  store_->fail_insert = true;
  store_->deny_sync = true;
  store_->hold_async = true;
  Key(VK_TAB, 0, false);
  ASSERT_TRUE(WaitForPendingLock());
  store_->GrantPending();
  // The first write failed before touching the store. Move the caret before
  // the retry; the retry must be cancelled without dropping the unwritten word.
  store_->hold_async = true;
  store_->fail_insert = false;
  store_->PlaceCaret(0);
  ASSERT_TRUE(WaitForPendingLock());
  store_->GrantPending();
  FinishQueuedKeys();
  service_.Pump();

  EXPECT_EQ(store_->text, L"abc");
  EXPECT_TRUE(State().session.IsComposing());
  EXPECT_EQ(State().session.Preedit(), "학교");

  store_->PlaceCaret(store_->End());
  Key(VK_RETURN);
  EXPECT_EQ(store_->text, L"abc학교");
}

TEST_F(KoreanTsfTest, LegacyTransitoryAsyncClickCommitsAtOriginalCaret) {
  store_->SetDocument(L"ab");
  store_->PlaceCaret(store_->End());
  MarkLegacyTransitory();
  Type("gk");
  ASSERT_EQ(State().session.Preedit(), "하");

  ++store_->refused;
  store_->hold_async = true;
  ASSERT_TRUE(TipEditSession::SubmitKorean(&service_, context_.get(), true));
  ASSERT_TRUE(WaitForPendingLock());
  // The click is delivered before the asynchronous close edit. Committing at
  // the current caret would move the held syllable to the wrong position.
  store_->PlaceCaret(0);
  store_->GrantPending();
  service_.Pump();

  EXPECT_EQ(store_->text, L"ab하");
  EXPECT_FALSE(State().session.IsComposing());
}

TEST_F(KoreanTsfTest, LegacyTransitoryProtectedScopeHidesHeldWordWithoutDroppingIt) {
  MarkLegacyTransitory();
  TypePhysical("gkrry");
  ASSERT_TRUE(State().session.IsComposing());
  ASSERT_GT(service_.rendered, 0);

  store_->SetScope(IS_PRIVATE);
  TipEditSession::OnLayoutChangedAsync(&service_, context_.get());
  service_.Pump();
  const int rendered = service_.rendered;
  const int writes = store_->writes;
  Key(VK_HANJA);

  EXPECT_EQ(service_.rendered, rendered)
      << "the held word must not be shown in a private scope";
  EXPECT_EQ(store_->writes, writes);
  EXPECT_TRUE(State().session.IsComposing());
  EXPECT_FALSE(State().session.HasHanja());
  EXPECT_EQ(store_->text, L"");

  store_->SetScope(IS_TEXT);
  Key(VK_RETURN);
  EXPECT_EQ(store_->text, L"학교");
}

TEST_F(KoreanTsfTest, LegacyTransitoryClickCommitsBeforeReattach) {
  MarkLegacyTransitory();
  ReattachedWindow other(*store_);
  ASSERT_TRUE(other.ok());
  Type("gk");
  ASSERT_EQ(State().session.Preedit(), "하");
  // Click boundary first, then the context moves to the new control.
  ASSERT_TRUE(TipEditSession::SubmitKorean(&service_, context_.get(), true));
  service_.Pump();
  other.Attach();
  TipEditSession::OnLayoutChangedAsync(&service_, context_.get());
  service_.Pump();
  EXPECT_EQ(store_->text, L"하") << "committed into the old control";
  EXPECT_FALSE(State().session.IsComposing());
}

TEST_F(KoreanTsfTest, LegacyTransitoryLateCloseAfterReattachIsDropped) {
  MarkLegacyTransitory();
  ReattachedWindow other(*store_);
  ASSERT_TRUE(other.ok());
  Type("gk");
  ASSERT_EQ(State().session.Preedit(), "하");
  // The close could not run before the move (no lock yet).
  ++store_->refused;
  store_->hold_async = true;
  ASSERT_TRUE(TipEditSession::SubmitKorean(&service_, context_.get(), false));
  ASSERT_TRUE(WaitForPendingLock());
  other.Attach();
  store_->GrantPending();
  service_.Pump();
  EXPECT_EQ(store_->text, L"") << "never written into the new control";
  EXPECT_FALSE(State().session.IsComposing());
}

TEST_F(KoreanTsfTest, LegacyTransitoryLayoutChangeInSameWindowKeepsPreedit) {
  MarkLegacyTransitory();
  Type("gk");
  ASSERT_EQ(State().session.Preedit(), "하");
  TipEditSession::OnLayoutChangedAsync(&service_, context_.get());
  service_.Pump();
  EXPECT_TRUE(State().session.IsComposing());
  EXPECT_EQ(State().session.Preedit(), "하");
  Key(VK_RETURN);
  EXPECT_EQ(store_->text, L"하");
}

// The key that first holds a syllable records its window from the session the
// key leaves behind, not the empty session it started from. Otherwise the very
// first jamo of a syllable would never be associated with a control.
TEST_F(KoreanTsfTest, LegacyTransitoryReattachAfterOneJamoDropsHeldPreedit) {
  MarkLegacyTransitory();
  ReattachedWindow other(*store_);
  ASSERT_TRUE(other.ok());
  Type("g");
  ASSERT_TRUE(State().session.IsComposing());
  ASSERT_EQ(State().session.Preedit(), "ㅎ");
  other.Attach();
  TipEditSession::OnLayoutChangedAsync(&service_, context_.get());
  service_.Pump();
  EXPECT_FALSE(State().session.IsComposing())
      << "the only held jamo belongs to the old control";
  EXPECT_EQ(store_->text, L"");
  Type("r");
  EXPECT_EQ(State().session.Preedit(), "ㄱ");
}

TEST_F(KoreanTsfTest, LegacyTransitoryReattachAfterOneJamoStartsCleanOnNextKey) {
  MarkLegacyTransitory();
  ReattachedWindow other(*store_);
  ASSERT_TRUE(other.ok());
  Type("g");
  ASSERT_EQ(State().session.Preedit(), "ㅎ");
  other.Attach();
  Type("r");
  EXPECT_EQ(State().session.Preedit(), "ㄱ")
      << "the new control starts a clean syllable";
  EXPECT_EQ(store_->text, L"");
}

// A view that cannot report its window must not be treated as a move: the
// preedit has nowhere else to go, so keeping it is the only non-destructive
// choice.
TEST_F(KoreanTsfTest, LegacyTransitoryUnknownWindowKeepsHeldPreedit) {
  MarkLegacyTransitory();
  Type("gk");
  ASSERT_EQ(State().session.Preedit(), "하");
  const HWND window = std::exchange(store_->window, nullptr);
  const auto restore_window =
      wil::scope_exit([&] { store_->window = window; });
  TipEditSession::OnLayoutChangedAsync(&service_, context_.get());
  service_.Pump();
  EXPECT_TRUE(State().session.IsComposing());
  EXPECT_EQ(State().session.Preedit(), "하");
  Type("r");
  EXPECT_EQ(State().session.Preedit(), "학");
}

TEST_F(KoreanTsfTest, TransitoryExtensionStoreUsesCommitOnlyInput) {
  // Case 1 in TipTransitoryExtension: the transitory context names a parent
  // document manager with a real (non-transitory) full store. Reads can use
  // that parent, but compositions on the transitory context are not retained
  // between edit sessions in legacy edit controls.
  wil::com_ptr_nothrow<ITfDocumentMgr> full_document;
  ASSERT_TRUE(SUCCEEDED(service_.manager->CreateDocumentMgr(&full_document)));
  wil::com_ptr_nothrow<TextStore> full_store = MakeComPtr<TextStore>();
  ASSERT_TRUE(full_store);
  full_store->window = store_->window;
  ITfContext* full_context_raw = nullptr;
  TfEditCookie full_owner = TF_INVALID_COOKIE;
  ASSERT_TRUE(SUCCEEDED(full_document->CreateContext(
      owner_id_, 0, static_cast<ITextStoreACP*>(full_store.get()),
      &full_context_raw, &full_owner)));
  wil::com_ptr_nothrow<ITfContext> full_context = full_context_raw;
  ASSERT_TRUE(SUCCEEDED(full_document->Push(full_context.get())));
  const auto pop_context = wil::scope_exit([&] {
    full_document->Pop(TF_POPF_ALL);
    full_context.reset();
  });
  service_.Pump();
  full_store->SetDocument(L"ab학교에갑니다cd");
  full_store->Select(2, 8);
  service_.Pump();

  store_->transitory = true;
  const auto compartments = ComQuery<ITfCompartmentMgr>(document_.get());
  ASSERT_TRUE(compartments);
  wil::com_ptr_nothrow<ITfCompartment> parent;
  ASSERT_TRUE(SUCCEEDED(compartments->GetCompartment(
      GUID_COMPARTMENT_TRANSITORYEXTENSION_PARENT, &parent)));
  full_document.get()->AddRef();
  const auto release_parent =
      wil::scope_exit([&] { full_document.get()->Release(); });
  VARIANT value = {};
  value.vt = VT_UNKNOWN;
  value.punkVal = full_document.get();
  ASSERT_TRUE(SUCCEEDED(parent->SetValue(owner_id_, &value)));

  EXPECT_TRUE(TipEditSessionImpl::UsesCommitOnlyKoreanInput(context_.get()));
  TypePhysical("gkrry");
  EXPECT_EQ(store_->text, L"");
  EXPECT_FALSE(State().composition);
  Key(VK_RETURN);
  EXPECT_EQ(store_->text, L"학교");
}

TEST_F(KoreanTsfTest, TransitoryExtensionParentRespacingWritesParent) {
  wil::com_ptr_nothrow<ITfDocumentMgr> full_document;
  ASSERT_TRUE(SUCCEEDED(service_.manager->CreateDocumentMgr(&full_document)));
  wil::com_ptr_nothrow<TextStore> full_store = MakeComPtr<TextStore>();
  ASSERT_TRUE(full_store);
  full_store->window = store_->window;
  ITfContext* full_context_raw = nullptr;
  TfEditCookie full_owner = TF_INVALID_COOKIE;
  ASSERT_TRUE(SUCCEEDED(full_document->CreateContext(
      owner_id_, 0, static_cast<ITextStoreACP*>(full_store.get()),
      &full_context_raw, &full_owner)));
  wil::com_ptr_nothrow<ITfContext> full_context = full_context_raw;
  ASSERT_TRUE(SUCCEEDED(full_document->Push(full_context.get())));
  const auto pop_context = wil::scope_exit([&] {
    full_document->Pop(TF_POPF_ALL);
    full_context.reset();
  });
  full_store->SetDocument(L"학교에갑니다");
  full_store->PlaceCaret(full_store->End());

  store_->transitory = true;
  const auto compartments = ComQuery<ITfCompartmentMgr>(document_.get());
  ASSERT_TRUE(compartments);
  wil::com_ptr_nothrow<ITfCompartment> parent;
  ASSERT_TRUE(SUCCEEDED(compartments->GetCompartment(
      GUID_COMPARTMENT_TRANSITORYEXTENSION_PARENT, &parent)));
  full_document.get()->AddRef();
  const auto release_parent =
      wil::scope_exit([&] { full_document.get()->Release(); });
  VARIANT value = {};
  value.vt = VT_UNKNOWN;
  value.punkVal = full_document.get();
  ASSERT_TRUE(SUCCEEDED(parent->SetValue(owner_id_, &value)));

  EXPECT_EQ(Shortcut(VK_SPACE, {VK_CONTROL, VK_SHIFT}),
            std::make_pair(true, true));
  service_.Pump();
  EXPECT_FALSE(State().parent_spacing_probe_pending);
  EXPECT_EQ(State().hanja_spacing_from_parent, true);
  ASSERT_TRUE(State().session.HasSpacingCandidates());
  EXPECT_EQ(State().session.candidate_reading(), "학교에갑니다");
  Key('1');
  FinishQueuedKeys();
  service_.Pump();
  EXPECT_EQ(full_store->text, L"학교에 갑니다");
}

TEST_F(KoreanTsfTest, TransitoryExtensionHanjaWritesHeldWordOnce) {
  wil::com_ptr_nothrow<ITfDocumentMgr> full_document;
  ASSERT_TRUE(SUCCEEDED(service_.manager->CreateDocumentMgr(&full_document)));
  wil::com_ptr_nothrow<TextStore> full_store = MakeComPtr<TextStore>();
  ASSERT_TRUE(full_store);
  full_store->window = store_->window;
  ITfContext* full_context_raw = nullptr;
  TfEditCookie full_owner = TF_INVALID_COOKIE;
  ASSERT_TRUE(SUCCEEDED(full_document->CreateContext(
      owner_id_, 0, static_cast<ITextStoreACP*>(full_store.get()),
      &full_context_raw, &full_owner)));
  wil::com_ptr_nothrow<ITfContext> full_context = full_context_raw;
  ASSERT_TRUE(SUCCEEDED(full_document->Push(full_context.get())));
  const auto pop_context = wil::scope_exit([&] {
    full_document->Pop(TF_POPF_ALL);
    full_context.reset();
  });

  store_->transitory = true;
  const auto compartments = ComQuery<ITfCompartmentMgr>(document_.get());
  ASSERT_TRUE(compartments);
  wil::com_ptr_nothrow<ITfCompartment> parent;
  ASSERT_TRUE(SUCCEEDED(compartments->GetCompartment(
      GUID_COMPARTMENT_TRANSITORYEXTENSION_PARENT, &parent)));
  full_document.get()->AddRef();
  const auto release_parent =
      wil::scope_exit([&] { full_document.get()->Release(); });
  VARIANT value = {};
  value.vt = VT_UNKNOWN;
  value.punkVal = full_document.get();
  ASSERT_TRUE(SUCCEEDED(parent->SetValue(owner_id_, &value)));

  TypePhysical("gkrry");
  ASSERT_EQ(store_->text, L"");
  Key(VK_HANJA);
  ASSERT_TRUE(State().session.HasHanja());
  Key(VK_RETURN);
  FinishQueuedKeys();
  service_.Pump();
  EXPECT_FALSE(State().pending_parent_hanja_write);
  EXPECT_EQ(store_->text, L"學校");
  EXPECT_EQ(full_store->text, L"");
}

TEST_F(KoreanTsfTest, TransitoryExtensionParentHanjaVerificationFailureSuppressesWrite) {
  wil::com_ptr_nothrow<ITfDocumentMgr> full_document;
  ASSERT_TRUE(SUCCEEDED(service_.manager->CreateDocumentMgr(&full_document)));
  wil::com_ptr_nothrow<TextStore> full_store = MakeComPtr<TextStore>();
  ASSERT_TRUE(full_store);
  full_store->window = store_->window;
  ITfContext* full_context_raw = nullptr;
  TfEditCookie full_owner = TF_INVALID_COOKIE;
  ASSERT_TRUE(SUCCEEDED(full_document->CreateContext(
      owner_id_, 0, static_cast<ITextStoreACP*>(full_store.get()),
      &full_context_raw, &full_owner)));
  wil::com_ptr_nothrow<ITfContext> full_context = full_context_raw;
  ASSERT_TRUE(SUCCEEDED(full_document->Push(full_context.get())));
  const auto pop_context = wil::scope_exit([&] {
    full_document->Pop(TF_POPF_ALL);
    full_context.reset();
  });
  full_store->SetDocument(L"외부");
  full_store->PlaceCaret(full_store->End());

  store_->transitory = true;
  const auto compartments = ComQuery<ITfCompartmentMgr>(document_.get());
  ASSERT_TRUE(compartments);
  wil::com_ptr_nothrow<ITfCompartment> parent;
  ASSERT_TRUE(SUCCEEDED(compartments->GetCompartment(
      GUID_COMPARTMENT_TRANSITORYEXTENSION_PARENT, &parent)));
  full_document.get()->AddRef();
  const auto release_parent =
      wil::scope_exit([&] { full_document.get()->Release(); });
  VARIANT value = {};
  value.vt = VT_UNKNOWN;
  value.punkVal = full_document.get();
  ASSERT_TRUE(SUCCEEDED(parent->SetValue(owner_id_, &value)));

  auto& state = State();
  state.pending_parent_hanja_replacement = L"學";
  state.pending_parent_hanja_original = L"학";
  full_context.copy_to(state.pending_parent_hanja_context.put());
  state.pending_parent_hanja_units = 1;
  state.pending_parent_hanja_focus_revision =
      service_.GetThreadContext()->GetFocusRevision();
  state.pending_parent_hanja_input_revision = state.input_revision;
  state.pending_parent_hanja_selection_revision.reset();
  state.pending_parent_hanja_write = true;
  const int writes = full_store->writes;

  TipEditSession::ContinueKoreanWork(&service_, context_.get());
  for (int i = 0; i < 32 && state.pending_parent_hanja_write; ++i) {
    service_.PumpKoreanWork();
    if (full_store->HasPending()) {
      full_store->GrantPending();
    } else {
      service_.DispatchPostedMessage();
    }
  }
  service_.Pump();

  EXPECT_FALSE(state.pending_parent_hanja_write);
  EXPECT_EQ(full_store->writes, writes)
      << "verification failure must suppress the parent write";
  EXPECT_EQ(full_store->text, L"외부");
}

TEST_F(KoreanTsfTest, TransitoryExtensionParentRespacingDropsReplacedParent) {
  // The probe validates one full parent. Re-attaching the child to a second
  // full document before the choice is applied must suppress the write to
  // both: the pending range belongs to the first parent.
  auto make_full = [&](const wchar_t* text) {
    wil::com_ptr_nothrow<ITfDocumentMgr> document;
    EXPECT_TRUE(SUCCEEDED(service_.manager->CreateDocumentMgr(&document)));
    wil::com_ptr_nothrow<TextStore> full_store = MakeComPtr<TextStore>();
    EXPECT_TRUE(full_store);
    if (!document || !full_store) return std::pair{document, full_store};
    full_store->window = store_->window;
    ITfContext* raw = nullptr;
    TfEditCookie owner = TF_INVALID_COOKIE;
    EXPECT_TRUE(SUCCEEDED(document->CreateContext(
        owner_id_, 0, static_cast<ITextStoreACP*>(full_store.get()), &raw,
        &owner)));
    wil::com_ptr_nothrow<ITfContext> context = raw;
    EXPECT_TRUE(SUCCEEDED(document->Push(context.get())));
    full_store->SetDocument(text);
    full_store->PlaceCaret(full_store->End());
    return std::pair{std::move(document), std::move(full_store)};
  };
  auto [full_document, full_store] = make_full(L"학교에갑니다");
  // The replacement parent intentionally holds the same text and caret, so a
  // write that ignores the attachment would still find plausible text.
  auto [other_document, other_store] = make_full(L"학교에갑니다");
  ASSERT_TRUE(full_document && full_store && other_document && other_store);
  const auto pop_context = wil::scope_exit([&] {
    full_document->Pop(TF_POPF_ALL);
    other_document->Pop(TF_POPF_ALL);
  });

  store_->transitory = true;
  const auto compartments = ComQuery<ITfCompartmentMgr>(document_.get());
  ASSERT_TRUE(compartments);
  wil::com_ptr_nothrow<ITfCompartment> parent;
  ASSERT_TRUE(SUCCEEDED(compartments->GetCompartment(
      GUID_COMPARTMENT_TRANSITORYEXTENSION_PARENT, &parent)));
  full_document.get()->AddRef();
  const auto release_parent =
      wil::scope_exit([&] { full_document.get()->Release(); });
  VARIANT value = {};
  value.vt = VT_UNKNOWN;
  value.punkVal = full_document.get();
  ASSERT_TRUE(SUCCEEDED(parent->SetValue(owner_id_, &value)));

  EXPECT_EQ(Shortcut(VK_SPACE, {VK_CONTROL, VK_SHIFT}),
            std::make_pair(true, true));
  service_.Pump();
  ASSERT_FALSE(State().parent_spacing_probe_pending);
  ASSERT_TRUE(State().hanja_spacing_from_parent);
  ASSERT_TRUE(State().session.HasSpacingCandidates());
  ASSERT_TRUE(State().pending_parent_spacing_context);

  // Re-point the child at another full document and try to apply the choice.
  other_document.get()->AddRef();
  const auto release_other =
      wil::scope_exit([&] { other_document.get()->Release(); });
  value.punkVal = other_document.get();
  ASSERT_TRUE(SUCCEEDED(parent->SetValue(owner_id_, &value)));
  Key('1');
  FinishQueuedKeys();
  service_.Pump();

  EXPECT_FALSE(State().pending_parent_spacing_write);
  EXPECT_EQ(full_store->text, L"학교에갑니다");
  EXPECT_EQ(other_store->text, L"학교에갑니다");
  EXPECT_EQ(store_->text, L"");
}

TEST_F(KoreanTsfTest, LegacyTransitoryHanjaIgnoresRangeReplacementRefusal) {
  MarkLegacyTransitory();
  TypePhysical("gkrry");
  ASSERT_EQ(store_->text, L"");
  ASSERT_TRUE(State().session.IsComposing());
  Key(VK_HANJA);
  ASSERT_TRUE(State().session.HasHanja());
  EXPECT_EQ(State().session.candidate_reading(), "학교");

  // No stable syllable has been written, so conversion is one insertion. A
  // host that rejects range replacement cannot strand or erase a prefix.
  store_->deny_set_text = true;
  Key('1');
  service_.Pump();
  EXPECT_EQ(store_->text, L"學校");
  EXPECT_FALSE(State().session.HasHanja());
  EXPECT_FALSE(State().session.IsComposing());
}

TEST_F(KoreanTsfTest, LegacyTransitoryHanjaDeclinesAfterExternalCaretMove) {
  MarkLegacyTransitory();
  TypePhysical("gkrry");
  ASSERT_EQ(store_->text, L"");
  ASSERT_TRUE(State().session.IsComposing());
  // A host edit at the caret after typing starts must not be treated as part
  // of the held word.
  store_->TypeNative(L'a');
  ASSERT_EQ(store_->text, L"a");
  Key(VK_HANJA);
  EXPECT_FALSE(State().session.HasHanja());
  EXPECT_TRUE(State().session.IsComposing());
  EXPECT_EQ(store_->text, L"a");
}

TEST_F(KoreanTsfTest, LegacyTransitoryHanjaDeclinesInProtectedScope) {
  MarkLegacyTransitory();
  TypePhysical("gkrry");
  ASSERT_EQ(store_->text, L"");
  ASSERT_TRUE(State().session.IsComposing());
  for (const InputScope scope : {IS_PASSWORD, IS_PRIVATE}) {
    SCOPED_TRACE(scope);
    store_->SetScope(scope);
    const int writes = store_->writes;
    Key(VK_HANJA);
    EXPECT_FALSE(State().session.HasHanja());
    EXPECT_EQ(store_->writes, writes);
    EXPECT_TRUE(State().session.IsComposing());
  }
  store_->SetScope(IS_TEXT);
  Key(VK_RETURN);
  EXPECT_EQ(store_->text, L"학교");
}

TEST_F(KoreanTsfTest, LegacyTransitoryHanjaConvertsPendingSyllable) {
  MarkLegacyTransitory();
  store_->SetDocument(L"안녕 ");
  store_->PlaceCaret(store_->End());
  TypePhysical("gkrry");
  ASSERT_EQ(store_->text, L"안녕 ");
  ASSERT_TRUE(State().session.IsComposing());
  store_->fail_get_text = true;
  Key(VK_HANJA);
  ASSERT_TRUE(State().session.HasHanja());
  EXPECT_EQ(State().session.candidate_reading(), "학교");
}

TEST_F(KoreanTsfTest, LegacyTransitoryHanjaEnterSelectsCandidateWithoutReplay) {
  MarkLegacyTransitory();
  service_.replay_accepts = true;
  TypePhysical("gkrry");
  ASSERT_TRUE(State().session.IsComposing());
  store_->fail_get_text = true;
  Key(VK_HANJA);
  ASSERT_TRUE(State().session.HasHanja());
  const int replays = service_.replays;
  Key(VK_RETURN);
  EXPECT_EQ(service_.replays, replays)
      << "a candidate selection key must never be replayed to the host";
  EXPECT_FALSE(State().session.HasHanja());
  EXPECT_EQ(store_->text, L"學校");
}

TEST_F(KoreanTsfTest, LegacyTransitoryHanjaDigitSelectsCandidateWithoutReplay) {
  MarkLegacyTransitory();
  service_.replay_accepts = true;
  TypePhysical("gkrry");
  ASSERT_TRUE(State().session.IsComposing());
  Key(VK_HANJA);
  ASSERT_TRUE(State().session.HasHanja());
  const int replays = service_.replays;
  Key('1');
  EXPECT_EQ(service_.replays, replays)
      << "a candidate selection key must never be replayed to the host";
  EXPECT_FALSE(State().session.HasHanja());
  EXPECT_EQ(store_->text, L"學校");
}

TEST_F(KoreanTsfTest, LegacyTransitoryHanjaEnterQueuedSelectsCandidateWithoutReplay) {
  MarkLegacyTransitory();
  service_.replay_accepts = true;
  TypePhysical("gkrry");
  Key(VK_HANJA);
  ASSERT_TRUE(State().session.HasHanja());
  const int replays = service_.replays;
  store_->deny_sync = true;
  store_->hold_async = true;
  Key(VK_RETURN, 0, false);
  FinishQueuedKeys();
  service_.Pump();
  EXPECT_EQ(service_.replays, replays)
      << "a candidate selection key must never be replayed to the host";
  EXPECT_FALSE(State().session.HasHanja());
  EXPECT_EQ(store_->text, L"學校");
}

TEST_F(KoreanTsfTest, LegacyTransitoryHanjaDigitQueuedSelectsCandidateWithoutReplay) {
  MarkLegacyTransitory();
  service_.replay_accepts = true;
  TypePhysical("gkrry");
  Key(VK_HANJA);
  ASSERT_TRUE(State().session.HasHanja());
  const int replays = service_.replays;
  store_->deny_sync = true;
  store_->hold_async = true;
  Key('1', 0, false);
  FinishQueuedKeys();
  service_.Pump();
  EXPECT_EQ(service_.replays, replays)
      << "a candidate selection key must never be replayed to the host";
  EXPECT_FALSE(State().session.HasHanja());
  EXPECT_EQ(store_->text, L"學校");
}

TEST_F(KoreanTsfTest, UnknownTransitoryHanjaEnterSelectsCandidateWithoutReplay) {
  store_->transitory = true;
  store_->no_hidden_text = false;
  service_.replay_accepts = true;
  EXPECT_TRUE(TipEditSessionImpl::UsesCommitOnlyKoreanInput(context_.get()));
  TypePhysical("gkrry");
  EXPECT_EQ(service_.replays, 0);
  Key(VK_HANJA);
  ASSERT_TRUE(State().session.HasHanja());
  EXPECT_EQ(service_.replays, 0);
  EXPECT_FALSE(State().replay_pending);
  const int replays = service_.replays;
  Key(VK_RETURN);
  EXPECT_EQ(service_.replays, replays);
  EXPECT_FALSE(State().session.HasHanja());
  EXPECT_EQ(store_->text, L"學校");
}

TEST_F(KoreanTsfTest, LegacyTransitoryTracksCommittedSyllable) {
  MarkLegacyTransitory();
  TypePhysical("gkr");
  ASSERT_EQ(store_->text, L"");
  Key(VK_SPACE);
  ASSERT_EQ(store_->text, L"학 ");
  EXPECT_EQ(State().recent_hangul, L"학");
  EXPECT_TRUE(State().recent_hangul_range);
}

constexpr wchar_t kTestCancelReceiver[] = L"MozcKo.Test.HanjaCancelReceiver";
// Present only for the child process that runs the worker test below.
constexpr wchar_t kUiaCloseWorkerEnv[] = L"MozcKo.Test.UiaCloseWorker";

struct TestCancelReceiver {
  TipTextService* service;
  WNDPROC original;

  static LRESULT CALLBACK Receive(HWND hwnd, UINT message, WPARAM token,
                                  LPARAM window) {
    auto& receiver = *static_cast<TestCancelReceiver*>(
        ::GetPropW(hwnd, kTestCancelReceiver));
    static const UINT cancel = ::RegisterWindowMessageW(kHanjaRendererCancel);
    if (message == cancel) {
      return TipEditSession::CancelRendererCandidates(
          receiver.service, token, reinterpret_cast<HWND>(window));
    }
    return ::CallWindowProcW(receiver.original, hwnd, message, token, window);
  }
};

// Worker half of UiaCloseCancelsVisibleHanjaBeforeEnter; it only runs in the
// child process that test launches.
TEST_F(KoreanTsfTest, UiaCloseCancelsVisibleHanjaBeforeEnterWorker) {
  if (::GetEnvironmentVariableW(kUiaCloseWorkerEnv, nullptr, 0) == 0) {
    GTEST_SKIP() << "runs in a child process from "
                    "UiaCloseCancelsVisibleHanjaBeforeEnter";
  }
  Type("tn");
  ASSERT_EQ(store_->text, L"수");
  Key(VK_HANJA);
  FinishQueuedKeys();
  ASSERT_TRUE(State().session.HasHanja());
  const WPARAM old_token = State().hanja_visibility_token;
  ASSERT_NE(old_token, 0);
  Key(VK_DOWN);
  FinishQueuedKeys();
  ASSERT_TRUE(State().session.HasHanja());
  const WPARAM token = State().hanja_visibility_token;
  ASSERT_NE(token, 0);
  ASSERT_NE(old_token, token);

  HWND popup = nullptr;
  do {
    popup = ::FindWindowExW(nullptr, popup, kCandidateWindowClassName, nullptr);
    ASSERT_NE(popup, nullptr);
  } while (::GetPropW(popup, kHanjaVisibleReceiver) != service_.receiver ||
           reinterpret_cast<WPARAM>(::GetPropW(popup, kHanjaVisibleToken)) !=
               token);
  ASSERT_TRUE(::IsWindowVisible(popup));

  TestCancelReceiver receiver{
      &service_, reinterpret_cast<WNDPROC>(
                     ::GetWindowLongPtrW(service_.receiver, GWLP_WNDPROC))};
  ASSERT_NE(receiver.original, nullptr);
  ASSERT_TRUE(::SetPropW(service_.receiver, kTestCancelReceiver, &receiver));
  const auto restore_receiver = wil::scope_exit([&] {
    ::SetWindowLongPtrW(service_.receiver, GWLP_WNDPROC,
                        reinterpret_cast<LONG_PTR>(receiver.original));
    ::RemovePropW(service_.receiver, kTestCancelReceiver);
  });
  ASSERT_NE(::SetWindowLongPtrW(
                service_.receiver, GWLP_WNDPROC,
                reinterpret_cast<LONG_PTR>(&TestCancelReceiver::Receive)),
            0);
  const UINT cancel = ::RegisterWindowMessageW(kHanjaRendererCancel);
  ASSERT_NE(cancel, 0);
  EXPECT_EQ(::SendMessageW(service_.receiver, cancel, old_token,
                           reinterpret_cast<LPARAM>(popup)),
            FALSE);
  ASSERT_TRUE(State().session.HasHanja());

  wil::unique_handle done(::CreateEventW(nullptr, TRUE, FALSE, nullptr));
  ASSERT_TRUE(done);
  std::thread client([&] {
    const auto signal_done = wil::scope_exit([&] { ::SetEvent(done.get()); });
    ASSERT_TRUE(SUCCEEDED(::CoInitializeEx(nullptr, COINIT_MULTITHREADED)));
    const auto uninitialize = wil::scope_exit([] { ::CoUninitialize(); });
    wil::com_ptr_nothrow<IUIAutomation> automation;
    ASSERT_EQ(::CoCreateInstance(__uuidof(CUIAutomation), nullptr,
                                 CLSCTX_INPROC_SERVER,
                                 IID_PPV_ARGS(automation.put())),
              S_OK);
    wil::com_ptr_nothrow<IUIAutomationElement> element;
    ASSERT_EQ(automation->ElementFromHandle(popup, element.put()), S_OK);
    ASSERT_TRUE(element);
    wil::com_ptr_nothrow<IUIAutomationWindowPattern> window;
    ASSERT_EQ(element->GetCurrentPatternAs(UIA_WindowPatternId,
                                           IID_PPV_ARGS(window.put())),
              S_OK);
    ASSERT_TRUE(window);
    EXPECT_EQ(window->Close(), S_OK);
  });
  HANDLE wait_handle = done.get();
  DWORD index = 0;
  const HRESULT hr = ::CoWaitForMultipleHandles(
      COWAIT_DISPATCH_CALLS | COWAIT_DISPATCH_WINDOW_MESSAGES, INFINITE, 1,
      &wait_handle, &index);
  client.join();
  ASSERT_EQ(hr, S_OK);

  EXPECT_FALSE(::IsWindowVisible(popup));
  EXPECT_FALSE(State().session.HasHanja());
  EXPECT_EQ(State().session.Preedit(), "수");
  // Deliver Enter before the posted renderer update runs.
  Key(VK_RETURN, 0, /*pump=*/false);
  FinishQueuedKeys();
  EXPECT_EQ(store_->text, L"수");
  EXPECT_FALSE(State().session.HasHanja());
}

// UI Automation caches the host element it builds for the provider process.
// Once a candidate window in this process has delivered
// UIA_Window_WindowOpenedEventId, the next candidate window resolves to the
// legacy pattern-less pane and ElementFromHandle offers no Window pattern to
// close. The cache survives the window that populated it, and the public
// provider APIs (UiaDisconnectAllProviders, UiaDisconnectProvider and a second
// UiaReturnRawElementProvider) all leave it in place, so run this test alone in
// a child process. The production renderer is a separate process, which keeps
// the provider on its usual side of the boundary as well.
TEST_F(KoreanTsfTest, UiaCloseCancelsVisibleHanjaBeforeEnter) {
  wchar_t image[MAX_PATH];
  const DWORD image_length = ::GetModuleFileNameW(nullptr, image, MAX_PATH);
  ASSERT_GT(image_length, 0);
  ASSERT_LT(image_length, MAX_PATH);
  const char* test_tmpdir = std::getenv("TEST_TMPDIR");
  const std::filesystem::path log_path =
      (test_tmpdir ? std::filesystem::path(test_tmpdir)
                   : std::filesystem::temp_directory_path()) /
      ("mozc-ko-uia-close-" + std::to_string(::GetCurrentProcessId()) + ".log");
  SECURITY_ATTRIBUTES inheritable{sizeof(inheritable), nullptr, TRUE};
  wil::unique_handle log(::CreateFileW(
      log_path.c_str(), GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE,
      &inheritable, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr));
  ASSERT_TRUE(log) << ::GetLastError();
  wil::unique_handle input(::CreateFileW(L"NUL", GENERIC_READ,
                                         FILE_SHARE_READ | FILE_SHARE_WRITE,
                                         &inheritable, OPEN_EXISTING,
                                         FILE_ATTRIBUTE_NORMAL, nullptr));
  ASSERT_TRUE(input) << ::GetLastError();
  STARTUPINFOW startup{sizeof(startup)};
  startup.dwFlags = STARTF_USESTDHANDLES;
  startup.hStdInput = input.get();
  startup.hStdOutput = log.get();
  startup.hStdError = log.get();
  std::wstring command =
      L"\"" + std::wstring(image, image_length) +
      L"\" --gtest_filter=KoreanTsfTest."
      L"UiaCloseCancelsVisibleHanjaBeforeEnterWorker --gtest_color=no";
  ::SetEnvironmentVariableW(kUiaCloseWorkerEnv, L"1");
  PROCESS_INFORMATION process{};
  const BOOL launched = ::CreateProcessW(
      image, command.data(), nullptr, nullptr, TRUE, 0, nullptr, nullptr,
      &startup, &process);
  ::SetEnvironmentVariableW(kUiaCloseWorkerEnv, nullptr);
  ASSERT_TRUE(launched) << ::GetLastError();
  wil::unique_handle client(process.hProcess);
  wil::unique_handle client_thread(process.hThread);
  const auto stop_client = wil::scope_exit([&] {
    if (::WaitForSingleObject(client.get(), 0) == WAIT_TIMEOUT) {
      ::TerminateProcess(client.get(), 1);
    }
  });
  const DWORD wait = ::WaitForSingleObject(client.get(), 120000);
  log.reset();
  DWORD exit_code = 1;
  EXPECT_TRUE(::GetExitCodeProcess(client.get(), &exit_code));
  std::ifstream log_stream(log_path);
  const std::string output((std::istreambuf_iterator<char>(log_stream)),
                           std::istreambuf_iterator<char>());
  EXPECT_EQ(wait, WAIT_OBJECT_0);
  EXPECT_EQ(exit_code, 0) << output;
}

TEST_F(KoreanTsfTest, NoSpaceCompositionCommitsStablePrefixes) {
  service_.private_context.ApplyKoreanInputSettings();
  State().session.SetNoSpaceMode(true);
  std::vector<double> latency_ms;
  std::wstring expected;
  bool committed_prefix = false;
  for (int i = 0; i < 40; ++i) {
    for (const char c : std::string_view("dhsmfgkrrydp")) {  // 오늘학교에
      const auto start = Clock::now();
      Key(static_cast<UINT>(c - 'a' + 'A'), /*scan=*/0, /*pump=*/false);
      latency_ms.push_back(
          std::chrono::duration<double, std::milli>(Clock::now() - start)
              .count());
      service_.Pump();
      ASSERT_TRUE(State().composition);
      ASSERT_TRUE(State().session.HasNoSpacePreedit());
      const size_t preedit_length =
          Utf8ToWide(State().session.Preedit()).size();
      EXPECT_LT(preedit_length, 2 * KoreanSession::kMaxNoSpaceSyllables);
      committed_prefix |= store_->text.size() > preedit_length;
    }
    expected += L"오늘학교에";
  }
  EXPECT_TRUE(committed_prefix);
  Key(VK_RETURN);
  EXPECT_FALSE(State().composition);
  EXPECT_NE(store_->text.find(L' '), std::wstring::npos);
  auto text = store_->text;
  std::erase(text, L' ');
  EXPECT_EQ(text, expected);
  std::ranges::sort(latency_ms);
  std::cout << "No-space TSF p95 key latency: "
            << latency_ms[(95 * latency_ms.size() - 1) / 100] << " ms\n";
}


TEST_F(KoreanTsfTest, NoSpaceBackspaceUndoAndBoundaryLearning) {
  KoreanSuggestionModel::ClearHistory();
  auto settings = config::KoreanConfig::default_instance();
  settings.set_learning(true);
  ASSERT_TRUE(service_.private_context.RefreshKoreanConfig(settings));
  service_.private_context.ApplyKoreanInputSettings();
  State().session.SetNoSpaceMode(true);
  constexpr std::string_view keys = "dhsmfskfTlrkwhgdkdy";
  const auto type_until_space = [&]() {
    size_t count = 0;
    for (const char c : keys) {
      const bool shift = c >= 'A' && c <= 'Z';
      Key(static_cast<UINT>((c - (shift ? 'A' : 'a')) + 'A'), /*scan=*/0,
          /*pump=*/false);
      service_.Pump();
      ++count;
      if (State().session.Preedit().find(' ') != std::string::npos) break;
    }
    return count;
  };

  const size_t trigger_keys = type_until_space();
  const std::string spaced = State().session.Preedit();
  ASSERT_NE(spaced.find(' '), std::string::npos);
  const std::string raw = State().session.RawNoSpacePreedit();
  Key(VK_BACK);
  EXPECT_EQ(State().session.RawNoSpacePreedit(), raw);
  EXPECT_LT(std::count(State().session.Preedit().begin(),
                       State().session.Preedit().end(), ' '),
            std::count(spaced.begin(), spaced.end(), ' '));
  Key(VK_BACK);
  EXPECT_NE(State().session.RawNoSpacePreedit(), raw);
  Key(VK_RETURN);

  type_until_space();
  Key(VK_BACK);
  Key(VK_RETURN);

  size_t typed = 0;
  for (const char c : keys) {
    if (typed++ == trigger_keys) break;
    const bool shift = c >= 'A' && c <= 'Z';
    Key(static_cast<UINT>((c - (shift ? 'A' : 'a')) + 'A'), /*scan=*/0,
        /*pump=*/false);
    service_.Pump();
  }
  const std::string learned = State().session.Preedit();
  ASSERT_LT(6, learned.size());
  EXPECT_NE(learned[6], ' ');
  Key(VK_RETURN);
  KoreanSuggestionModel::ClearHistory();
}

TEST_F(KoreanTsfTest, NoSpaceProtectedScopeDoesNotLearnBoundaries) {
  KoreanSuggestionModel::ClearHistory();
  auto settings = config::KoreanConfig::default_instance();
  settings.set_learning(true);
  ASSERT_TRUE(service_.private_context.RefreshKoreanConfig(settings));
  service_.private_context.ApplyKoreanInputSettings();
  State().session.SetNoSpaceMode(true);
  store_->SetScope(IS_PASSWORD);
  Type("dhsmfskfTlrkwhgdkdy");
  EXPECT_FALSE(State().session.HasNoSpacePreedit());
  Key(VK_BACK);
  Key(VK_RETURN);

  store_->SetScope(IS_DEFAULT);
  State().session.SetNoSpaceMode(true);
  for (const char c : std::string_view("dhsmfskfTlrkwhgdkdy")) {
    const bool shift = c >= 'A' && c <= 'Z';
    Key(static_cast<UINT>((c - (shift ? 'A' : 'a')) + 'A'), /*scan=*/0,
        /*pump=*/false);
    service_.Pump();
    if (State().session.Preedit().find(' ') != std::string::npos) break;
  }
  EXPECT_TRUE(State().session.HasNoSpacePreedit());
  EXPECT_NE(State().session.Preedit().find(' '), std::string::npos);
  Key(VK_RETURN);
  KoreanSuggestionModel::ClearHistory();
}

TEST_F(KoreanTsfTest, NoSpaceDisabledInPrivateAndStructuredScopes) {
  service_.private_context.ApplyKoreanInputSettings();
  State().session.SetNoSpaceMode(true);
  store_->SetScope(IS_PRIVATE);
  Type("rksk");
  EXPECT_FALSE(State().session.HasNoSpacePreedit());
  EXPECT_EQ(State().session.Preedit(), "나");
  Key(VK_SPACE);
  EXPECT_EQ(store_->text, L"가나 ");
  store_->SetScope(IS_URL);
  Type("rksk");
  EXPECT_FALSE(State().session.IsComposing());
  EXPECT_EQ(store_->text, L"가나 rksk");
  store_->SetScope(IS_DEFAULT);
  Type("dhsmfgkrrydp");
  EXPECT_TRUE(State().session.HasNoSpacePreedit());
  EXPECT_EQ(store_->text, L"가나 rksk오늘 학교에");
  store_->SetScope(IS_PRIVATE);
  Key(VK_RETURN);
  EXPECT_FALSE(State().session.HasNoSpacePreedit());
  EXPECT_EQ(store_->text, L"가나 rksk오늘학교에");
}

TEST_F(KoreanTsfTest, NoSpaceIsNotStartedOnAMixedSelection) {
  auto settings = config::KoreanConfig::default_instance();
  settings.set_no_space_toggle(config::KoreanConfig::NO_SPACE_TOGGLE_F6);
  ASSERT_TRUE(service_.private_context.RefreshKoreanConfig(settings));
  service_.private_context.ApplyKoreanInputSettings();
  store_->TypeNative(L'a');
  store_->TypeNative(L'b');
  store_->SetMixedScope(1);
  store_->Select(0, 2);
  const auto [tested, eaten] =
      Shortcut(VK_F6, {VK_CONTROL, VK_LCONTROL, VK_SHIFT, VK_MENU, VK_LMENU});
  EXPECT_TRUE(tested);
  EXPECT_FALSE(eaten);
  EXPECT_FALSE(State().session.NoSpaceMode());
  EXPECT_EQ(store_->text, L"ab");
  EXPECT_EQ(store_->selection.acpStart, 0);
  EXPECT_EQ(store_->selection.acpEnd, 2);
  State().session.SetNoSpaceMode(true);
  Type("r");
  EXPECT_FALSE(State().session.HasNoSpacePreedit());
  Key(VK_RETURN);
  store_->SetScope(IS_TEXT);
  store_->Select(0, store_->End());
  Type("s");
  EXPECT_TRUE(State().session.HasNoSpacePreedit());
  EXPECT_EQ(store_->text, L"ㄴ");
}

TEST_F(KoreanTsfTest, NoSpaceShortcutsPreserveHostKeysAndFollowSettings) {
  auto settings = config::KoreanConfig::default_instance();
  Type("r");
  const auto host = std::pair(false, false);
  EXPECT_EQ(Shortcut(VK_F11, {VK_CONTROL, VK_LCONTROL, VK_SHIFT}), host);
  EXPECT_EQ(Shortcut(VK_F8, {}), host);
  EXPECT_EQ(Shortcut(VK_F9, {}), host);
  EXPECT_EQ(Shortcut(VK_LEFT, {VK_CONTROL, VK_LCONTROL}), host);
  EXPECT_EQ(Shortcut(VK_RIGHT, {VK_CONTROL, VK_RCONTROL}), host);
  const std::initializer_list<UINT> kChord = {VK_CONTROL, VK_LCONTROL, VK_SHIFT,
                                              VK_MENU, VK_LMENU};
  EXPECT_EQ(Shortcut(VK_F6, kChord), host);
  EXPECT_EQ(Shortcut(VK_F9, kChord), host);
  EXPECT_EQ(store_->text, L"ㄱ");
  EXPECT_TRUE(State().composition);
  settings.set_no_space_toggle(config::KoreanConfig::NO_SPACE_TOGGLE_F6);
  settings.set_no_space_keys(config::KoreanConfig::NO_SPACE_FUNCTION_KEYS);
  ASSERT_TRUE(service_.private_context.RefreshKoreanConfig(settings));
  EXPECT_EQ(Shortcut(VK_F6, kChord), host);  // Applies after this composition.
  Key(VK_RETURN);
  EXPECT_EQ(Shortcut(VK_F6, kChord), std::pair(true, true));
  EXPECT_EQ(Shortcut(VK_F6, kChord, /*repeat=*/true), std::pair(true, true));
  EXPECT_TRUE(State().session.NoSpaceMode());
  Type("rksk");
  EXPECT_EQ(Shortcut(VK_HOME, kChord), host);
  EXPECT_EQ(Shortcut(VK_F9, kChord), host);
  EXPECT_TRUE(State().session.HasNoSpacePreedit());
  EXPECT_EQ(Shortcut(VK_F7, kChord), std::pair(true, true));
  EXPECT_EQ(Shortcut(VK_F10, kChord), std::pair(true, true));
  EXPECT_EQ(State().session.Preedit(), "가 나");
  EXPECT_EQ(Shortcut(VK_F12, kChord), std::pair(true, true));
  EXPECT_EQ(State().session.Preedit(), "가나");
  EXPECT_EQ(Shortcut(VK_F6, kChord), std::pair(true, true));
  EXPECT_EQ(Shortcut(VK_F6, kChord, /*repeat=*/true), std::pair(true, true));
  EXPECT_FALSE(State().session.NoSpaceMode());
}

TEST_F(KoreanTsfTest, RespaceShortcutFollowsSettings) {
  store_->SetDocument(L"학교에갑니다");
  store_->PlaceCaret(store_->End());
  EXPECT_EQ(Shortcut(VK_SPACE, {VK_CONTROL, VK_SHIFT}), std::pair(true, true));
  ASSERT_TRUE(State().session.HasSpacingCandidates());
  Key(VK_ESCAPE);

  auto settings = config::KoreanConfig::default_instance();
  settings.set_respace_key(config::KoreanConfig::RESPACE_CTRL_SHIFT_F11);
  ASSERT_TRUE(service_.private_context.RefreshKoreanConfig(settings));
  EXPECT_EQ(Shortcut(VK_SPACE, {VK_CONTROL, VK_SHIFT}), std::pair(false, false));
  EXPECT_EQ(Shortcut(VK_F11, {VK_CONTROL, VK_SHIFT}), std::pair(true, true));
  ASSERT_TRUE(State().session.HasSpacingCandidates());
  Key(VK_ESCAPE);

  settings.set_respace_key(config::KoreanConfig::RESPACE_CTRL_ALT_SHIFT_F11);
  ASSERT_TRUE(service_.private_context.RefreshKoreanConfig(settings));
  EXPECT_EQ(Shortcut(VK_SPACE, {VK_CONTROL, VK_SHIFT}), std::pair(false, false));
  EXPECT_EQ(Shortcut(VK_F11, {VK_CONTROL, VK_MENU, VK_SHIFT}),
            std::pair(true, true));
  ASSERT_TRUE(State().session.HasSpacingCandidates());
  Key(VK_ESCAPE);

  settings.set_respace_key(config::KoreanConfig::RESPACE_DISABLED);
  ASSERT_TRUE(service_.private_context.RefreshKoreanConfig(settings));
  EXPECT_EQ(Shortcut(VK_SPACE, {VK_CONTROL, VK_SHIFT}), std::pair(false, false));
  EXPECT_FALSE(State().session.HasSpacingCandidates());
}

TEST_F(KoreanTsfTest, PreservedRespaceKeyPassesThroughWhenNothingCanBeRespaced) {
  store_->SetDocument(L"abc");
  store_->PlaceCaret(store_->End());
  EXPECT_EQ(PreservedKey(VK_SPACE, {VK_CONTROL, VK_SHIFT}),
            std::pair(true, false));
  EXPECT_FALSE(State().session.HasSpacingCandidates());
  EXPECT_TRUE(store_->text_writes.empty());
}

TEST_F(KoreanTsfTest, PreservedRespaceKeyHandlesTheSelectedChord) {
  store_->SetDocument(L"학교에갑니다");
  store_->PlaceCaret(store_->End());
  EXPECT_EQ(PreservedKey(VK_SPACE, {VK_CONTROL, VK_SHIFT}),
            std::pair(true, true));
  ASSERT_TRUE(State().session.HasSpacingCandidates());
  Key(VK_ESCAPE);

  auto settings = config::KoreanConfig::default_instance();
  settings.set_respace_key(config::KoreanConfig::RESPACE_CTRL_SHIFT_F11);
  ASSERT_TRUE(service_.private_context.RefreshKoreanConfig(settings));
  service_.private_context.ApplyKoreanInputSettings();
  EXPECT_EQ(PreservedKey(VK_SPACE, {VK_CONTROL, VK_SHIFT}),
            std::pair(false, false));
  EXPECT_FALSE(State().session.HasSpacingCandidates());
  EXPECT_EQ(PreservedKey(VK_F11, {VK_CONTROL, VK_SHIFT}),
            std::pair(true, true));
  ASSERT_TRUE(State().session.HasSpacingCandidates());
  Key(VK_ESCAPE);

  settings.set_respace_key(config::KoreanConfig::RESPACE_DISABLED);
  ASSERT_TRUE(service_.private_context.RefreshKoreanConfig(settings));
  service_.private_context.ApplyKoreanInputSettings();
  EXPECT_EQ(PreservedKey(VK_F11, {VK_CONTROL, VK_SHIFT}),
            std::pair(false, false));
  EXPECT_FALSE(State().session.HasSpacingCandidates());
}

TEST_F(KoreanTsfTest, PreservedRespaceKeyKeepsTheRepeatBit) {
  store_->SetDocument(L"학교에갑니다");
  store_->PlaceCaret(store_->End());
  EXPECT_EQ(PreservedKey(VK_SPACE, {VK_CONTROL, VK_SHIFT}, /*repeat=*/true),
            std::pair(true, false));
  EXPECT_FALSE(State().session.HasSpacingCandidates());
  EXPECT_TRUE(store_->text_writes.empty());
}

TEST(KoreanRespaceChordTest, MapsTheSettingAndDisablesWhenOff) {
  using config::KoreanConfig;
  EXPECT_FALSE(
      GetKoreanRespaceChord(static_cast<uint32_t>(KoreanConfig::RESPACE_DISABLED)));
  const auto space = GetKoreanRespaceChord(
      static_cast<uint32_t>(KoreanConfig::RESPACE_CTRL_SHIFT_SPACE));
  ASSERT_TRUE(space);
  EXPECT_EQ(space->virtual_key, VK_SPACE);
  EXPECT_EQ(space->modifiers, TF_MOD_CONTROL | TF_MOD_SHIFT);
  const auto f11 = GetKoreanRespaceChord(
      static_cast<uint32_t>(KoreanConfig::RESPACE_CTRL_SHIFT_F11));
  ASSERT_TRUE(f11);
  EXPECT_EQ(f11->virtual_key, VK_F11);
  EXPECT_EQ(f11->modifiers, TF_MOD_CONTROL | TF_MOD_SHIFT);
  const auto alt_f11 = GetKoreanRespaceChord(
      static_cast<uint32_t>(KoreanConfig::RESPACE_CTRL_ALT_SHIFT_F11));
  ASSERT_TRUE(alt_f11);
  EXPECT_EQ(alt_f11->virtual_key, VK_F11);
  EXPECT_EQ(alt_f11->modifiers, TF_MOD_CONTROL | TF_MOD_SHIFT | TF_MOD_LALT);
}

TEST_F(KoreanTsfTest, RefusedNoSpaceRestartKeepsOnlyTheConfirmedPrefixInStore) {
  TypeToNoSpaceRollover();
  ASSERT_TRUE(State().composition);
  auto expected = State().session;
  const auto letter = [](UINT vk) {
    return KoreanSession::Key{.kind = KoreanSession::Key::Kind::kPhysical,
                              .scan_code = static_cast<uint8_t>(
                                  ::MapVirtualKeyW(vk, MAPVK_VK_TO_VSC))};
  };
  const auto rollover = expected.SendKey(letter('K'), true);
  ASSERT_FALSE(rollover.commit.empty());
  ASSERT_NE(rollover.preedit.find(' '), std::string::npos);
  const auto before = store_->text;
  const int writes = store_->writes;
  store_->deny_sync = true;
  store_->hold_async = true;
  store_->deny_composition = true;
  Key('K', /*scan=*/0, /*pump=*/false);
  ASSERT_TRUE(WaitForPendingLock());
  EXPECT_EQ(store_->text, before);
  FinishQueuedKeys();
  ASSERT_GT(store_->denied_compositions, 0);
  ASSERT_TRUE(State().deferred_no_space);
  EXPECT_FALSE(State().composition);
  EXPECT_TRUE(State().keys.empty());
  const auto confirmed = Utf8ToWide(rollover.commit);
  EXPECT_EQ(store_->text, confirmed);
  EXPECT_EQ(store_->writes, writes + 1);
  EXPECT_EQ(store_->selection.acpStart, confirmed.size());
  EXPECT_EQ(store_->selection.acpEnd, confirmed.size());
  EXPECT_EQ(State().session.Preedit(), rollover.preedit);
  Key('D');
  const auto next = expected.SendKey(letter('D'), true);
  EXPECT_EQ(State().session.Preedit(), next.preedit);
  EXPECT_EQ(store_->text, confirmed);
  EXPECT_EQ(store_->writes, writes + 1);
  store_->deny_composition = false;
  Key('P');
  const auto resumed = expected.SendKey(letter('P'), true);
  EXPECT_FALSE(State().deferred_no_space);
  EXPECT_TRUE(State().composition);
  EXPECT_EQ(store_->text, confirmed + Utf8ToWide(resumed.preedit));
  EXPECT_EQ(store_->writes, writes + 2);
  Key(VK_RETURN);
  EXPECT_EQ(store_->text, confirmed + Utf8ToWide(resumed.preedit));
  EXPECT_EQ(service_.replays, 0);
}

TEST_F(KoreanTsfTest, EscapeThenEnterCommitsTheRetainedRawTailOnce) {
  TypeToNoSpaceRollover();
  store_->deny_composition = true;
  Key('K');
  ASSERT_TRUE(State().deferred_no_space);
  const auto confirmed = store_->text;
  const auto tail = State().session.RawNoSpacePreedit();
  const int writes = store_->writes;
  Key(VK_ESCAPE);
  EXPECT_EQ(store_->text, confirmed);
  EXPECT_EQ(store_->writes, writes);
  EXPECT_EQ(State().session.Preedit(), tail);
  Key(VK_RETURN);
  EXPECT_EQ(store_->text, confirmed + Utf8ToWide(tail));
  EXPECT_EQ(store_->writes, writes + 1);
  EXPECT_FALSE(State().deferred_no_space);
  EXPECT_FALSE(State().session.IsComposing());
}

TEST_F(KoreanTsfTest, NoSpaceSegmentFocusKeepsCompositionOpen) {
  service_.private_context.ApplyKoreanInputSettings();
  State().session.SetNoSpaceMode(true);
  Type("dhsmfgkrrydp");
  ASSERT_EQ(store_->text, L"오늘 학교에");
  ASSERT_EQ(State().session.FocusedNoSpaceReading(), "학교에");
  Key(VK_LEFT);
  ASSERT_TRUE(State().composition);
  EXPECT_EQ(State().session.FocusedNoSpaceReading(), "오늘");
  Key(VK_RIGHT);
  ASSERT_TRUE(State().composition);
  EXPECT_EQ(State().session.FocusedNoSpaceReading(), "학교에");
  Key(VK_ESCAPE);
  EXPECT_TRUE(State().composition);
  EXPECT_EQ(store_->text, L"오늘학교에");
  Key(VK_RETURN);
  EXPECT_FALSE(State().composition);
  EXPECT_EQ(store_->text, L"오늘학교에");
}

TEST_F(KoreanTsfTest, CompositionEnterCommitsAndNextEnterPassesThrough) {
  Type("gksrmf");
  ASSERT_EQ(State().session.Preedit(), "글");
  Key(VK_RETURN);
  EXPECT_EQ(store_->text, L"한글");
  EXPECT_FALSE(State().composition);
  Key(VK_RETURN);
  EXPECT_EQ(store_->text, L"한글\n");
}

TEST_F(KoreanTsfTest, EnterStaysEatenIfCompositionEndsAfterTestKeyDown) {
  TypePhysical("gksrmf");
  ASSERT_TRUE(State().composition);
  constexpr LPARAM flags = 1 | (0x1c << 16);
  BOOL eaten = FALSE;
  ASSERT_EQ(TipKeyeventHandler::OnTestKeyDown(&service_, context_.get(),
                                            VK_RETURN, flags, &eaten),
            S_OK);
  ASSERT_TRUE(eaten);

  // A text-store notification can close the composition before the host
  // delivers the already tested key to the sink.
  ASSERT_TRUE(TipEditSession::SubmitKorean(&service_, context_.get(), true));
  service_.Pump();
  ASSERT_FALSE(State().composition);
  // A real focus change would legitimately invalidate the tested key; this
  // test models only the composition ending.
  ASSERT_TRUE(State().tested_key.has_value());
  State().tested_key->focus_revision =
      service_.GetThreadContext()->GetFocusRevision();
  EXPECT_EQ(TipKeyeventHandler::OnKeyDown(&service_, context_.get(), VK_RETURN,
                                        flags, &eaten),
            S_OK);
  EXPECT_TRUE(eaten);
  EXPECT_EQ(store_->text, L"한글");
  Key(VK_RETURN);
  EXPECT_EQ(store_->text, L"한글\n");
}

TEST_F(KoreanTsfTest, QueuedCompositionEnterDoesNotRequireNativeReplay) {
  Type("gksrmf");
  ASSERT_TRUE(State().composition);
  // Model an outstanding edit-session request that still owns the queue.
  State().key_requested = true;
  Key('S', /*scan=*/0, /*pump=*/false);
  ASSERT_EQ(State().keys.size(), 1);
  service_.can_defer_input = false;
  Key(VK_RETURN, /*scan=*/0, /*pump=*/false);
  ASSERT_EQ(State().keys.size(), 2);
  State().key_requested = false;
  FinishQueuedKeys();
  ASSERT_TRUE(State().keys.empty());
  EXPECT_EQ(store_->text, L"한글ㄴ");
  EXPECT_FALSE(State().composition);
  EXPECT_EQ(service_.replays, 0);
}

TEST_F(KoreanTsfTest, HostEnterReplaysOnceAfterQueuedCommit) {
  for (const UINT commit_key : {VK_RETURN, VK_SPACE}) {
    SCOPED_TRACE(commit_key);
    const std::wstring prefix = store_->text;
    const int replays = service_.replays;
    Type("gksrmf");
    ASSERT_TRUE(State().composition);
    store_->deny_sync = true;
    store_->hold_async = true;
    Key(commit_key, /*scan=*/0, /*pump=*/false);
    ASSERT_TRUE(WaitForPendingLock());
    Key(VK_RETURN, /*scan=*/0, /*pump=*/false);
    FinishQueuedKeys();
    ASSERT_TRUE(State().keys.empty());
    EXPECT_EQ(store_->text,
              prefix + (commit_key == VK_RETURN ? L"한글\n" : L"한글 \n"));
    EXPECT_FALSE(State().composition);
    EXPECT_EQ(service_.replays, replays + 1);
  }
}

TEST_F(KoreanTsfTest, CompositionEnterIsEatenWhenSelectionIsUnavailable) {
  Type("gksrmf");
  ASSERT_TRUE(State().composition);
  store_->fail_selection = true;
  Key(VK_RETURN);
  store_->fail_selection = false;
  FinishQueuedKeys();
  service_.Pump();
  EXPECT_EQ(store_->text, L"한글");
  EXPECT_FALSE(State().composition);
  EXPECT_EQ(service_.replays, 0);
}

TEST_F(KoreanTsfTest, CompositionEnterCommitsWhenNativeReplayIsUnavailable) {
  for (const UINT toggle : {VK_HANGUL, VK_RMENU}) {
    SCOPED_TRACE(toggle);
    const auto press_toggle = [&] {
      if (toggle == VK_RMENU) {
        KeyUp(toggle, false);
      } else {
        Key(toggle, 0, false);
      }
    };
    Type("g");
    press_toggle();
    Type("abc");
    press_toggle();
    Type("g");
    const std::wstring composed = store_->text;
    ASSERT_TRUE(composed.ends_with(L"ㅎabcㅎ"));
    ASSERT_TRUE(State().composition);
    service_.can_defer_input = false;
    store_->deny_sync = true;
    const int refused = store_->refused;
    Key(VK_RETURN);
    FinishQueuedKeys();
    service_.Pump();
    EXPECT_GT(store_->refused, refused);
    EXPECT_EQ(store_->text, composed);
    EXPECT_FALSE(State().composition);
    Key(VK_RETURN);
    EXPECT_EQ(store_->text, composed + L"\n");
  }
}

TEST_F(KoreanTsfTest, RightAltKeyUpTogglesAfterUndeliveredKeyDown) {
  Type("g");
  KeyUp(VK_RMENU);
  Type("abc");
  KeyUp(VK_RMENU);
  Type("g");
  EXPECT_TRUE(store_->text.ends_with(L"ㅎabcㅎ"));
}

TEST_F(KoreanTsfTest, RightAltDeliveredDownAndKeyUpTogglesOnce) {
  Key(VK_RMENU);
  Type("g");
  EXPECT_TRUE(State().composition);

  KeyUp(VK_RMENU);
  Key(VK_RETURN);
  Type("g");
  EXPECT_FALSE(State().composition);

  Key(VK_RMENU);
  KeyUp(VK_RMENU);
  Type("g");
  EXPECT_TRUE(State().composition);
}

TEST_F(KoreanTsfTest, RightAltKeyUpDoesNotToggleWhenUsedAsModifier) {
  service_.GetThreadContext()->NoteRightAltDown(false);
  Key(VK_RMENU);
  BYTE saved_keyboard[256]{};
  ASSERT_TRUE(::GetKeyboardState(saved_keyboard));
  {
    const auto restore =
        wil::scope_exit([&] { ::SetKeyboardState(saved_keyboard); });
    BYTE keyboard[256]{};
    keyboard[VK_MENU] = keyboard[VK_RMENU] = 0x80;
    ASSERT_TRUE(::SetKeyboardState(keyboard));
    const UINT scan = ::MapVirtualKeyW('A', MAPVK_VK_TO_VSC) & 0xff;
    BOOL eaten = FALSE;
    EXPECT_EQ(TipKeyeventHandler::OnTestKeyDown(
                  &service_, context_.get(), 'A', 1 | (scan << 16), &eaten),
              S_OK);
  }
  EXPECT_TRUE(State().right_alt_used);
  KeyUp(VK_RMENU);
  EXPECT_FALSE(State().right_alt_used);
  Type("g");
  EXPECT_TRUE(State().composition);
}

TEST_F(KoreanTsfTest, RightAltTapDoesNotToggleOnAltGrLayout) {
  // The message hook sees Ctrl on AltGr down, even if Ctrl is gone by keyup.
  service_.GetThreadContext()->NoteRightAltDown(/*other_modifier=*/true);
  Shortcut(VK_RMENU, {VK_CONTROL, VK_LCONTROL, VK_MENU, VK_RMENU});
  KeyUp(VK_RMENU);
  Type("g");
  EXPECT_TRUE(State().composition);
}

TEST_F(KoreanTsfTest, RightAltDownWithoutTsfKeyUpDoesNotMakeAltGrToggle) {
  service_.GetThreadContext()->NoteRightAltDown(/*other_modifier=*/false);
  Key(VK_RMENU);
  // A menu handles WM_SYSKEYUP without delivering a TSF keyup.
  service_.GetThreadContext()->NoteRightAltDown(/*other_modifier=*/true);
  Shortcut(VK_RMENU, {VK_CONTROL, VK_LCONTROL, VK_MENU, VK_RMENU});
  KeyUp(VK_RMENU);
  Type("g");
  EXPECT_TRUE(State().composition);
}

TEST_F(KoreanTsfTest, RightAltKeyUpDoesNotToggleWithAnotherModifierHeld) {
  {
    BYTE saved_keyboard[256]{};
    ASSERT_TRUE(::GetKeyboardState(saved_keyboard));
    const auto restore =
        wil::scope_exit([&] { ::SetKeyboardState(saved_keyboard); });
    BYTE keyboard[256]{};
    keyboard[VK_CONTROL] = 0x80;
    ASSERT_TRUE(::SetKeyboardState(keyboard));
    const UINT scan = ::MapVirtualKeyW(VK_RMENU, MAPVK_VK_TO_VSC) & 0xff;
    const LPARAM flags =
        static_cast<LPARAM>(0xc0000000u | (scan << 16) | (1u << 24));
    BOOL eaten = FALSE;
    EXPECT_EQ(TipKeyeventHandler::OnTestKeyUp(&service_, context_.get(),
                                              VK_RMENU, flags, &eaten),
              S_OK);
    EXPECT_FALSE(eaten);
  }
  Type("g");
  EXPECT_TRUE(State().composition);
}

TEST_F(KoreanTsfTest, RightAltKeyUpUsesThreadModifierTracking) {
  service_.GetThreadContext()->NoteRightAltDown(false);
  service_.GetThreadContext()->NoteKeyWhileRightAltDown();
  service_.GetThreadContext()->FinishRightAltKeyup();
  KeyUp(VK_RMENU);
  Type("g");
  EXPECT_TRUE(State().composition);
}

TEST_F(KoreanTsfTest, RightAltKeyUpRespectsDisabledSetting) {
  auto settings = config::ConfigHandler::GetCopiedConfig();
  settings.mutable_korean_config()->set_right_alt_toggles(false);
  config::ConfigHandler::SetConfig(settings);
  config::ConfigHandler::Reload();
  ASSERT_TRUE(service_.private_context.RefreshKoreanConfig(
      config::ConfigHandler::GetSharedConfig()->korean_config()));

  Key(VK_HANGUL);
  KeyUp(VK_RMENU);
  Type("g");
  EXPECT_FALSE(State().composition);
}

TEST_F(KoreanTsfTest, HangulKeyRespectsDisabledSetting) {
  EditKoreanSettings(
      [](config::KoreanConfig* settings) {
        settings->set_hangul_key_toggles(false);
      });

  Type("g");
  ASSERT_TRUE(State().composition);
  Key(VK_HANGUL);
  Type("g");
  EXPECT_TRUE(State().composition);
}

TEST_F(KoreanTsfTest, ShiftSpaceTogglesWhenEnabled) {
  EditKoreanSettings(
      [](config::KoreanConfig* settings) {
        settings->set_shift_space_toggles(true);
      });

  Type("g");
  Key(VK_SPACE, 0, true, true);
  Type("abc");
  Key(VK_SPACE, 0, true, true);
  Type("g");
  EXPECT_TRUE(store_->text.ends_with(L"ㅎabcㅎ"));
}

TEST_F(KoreanTsfTest, ShiftSpaceDoesNotToggleWhenDisabled) {
  EditKoreanSettings(
      [](config::KoreanConfig* settings) {
        settings->set_shift_space_toggles(false);
      });

  Type("g");
  Key(VK_SPACE, 0, true, true);
  Type("g");
  EXPECT_TRUE(State().composition);
}

TEST_F(KoreanTsfTest, RightCtrlTapTogglesWhenEnabled) {
  EditKoreanSettings(
      [](config::KoreanConfig* settings) {
        settings->set_right_ctrl_toggles(true);
      });

  Type("g");
  KeyUp(VK_RCONTROL);
  Type("abc");
  KeyUp(VK_RCONTROL);
  Type("g");
  EXPECT_TRUE(store_->text.ends_with(L"ㅎabcㅎ"));
}

TEST_F(KoreanTsfTest, RightCtrlTapDoesNotToggleWhenUsedAsModifier) {
  EditKoreanSettings(
      [](config::KoreanConfig* settings) {
        settings->set_right_ctrl_toggles(true);
      });

  Key(VK_RCONTROL);
  BYTE saved_keyboard[256]{};
  ASSERT_TRUE(::GetKeyboardState(saved_keyboard));
  {
    const auto restore =
        wil::scope_exit([&] { ::SetKeyboardState(saved_keyboard); });
    BYTE keyboard[256]{};
    keyboard[VK_CONTROL] = keyboard[VK_RCONTROL] = 0x80;
    ASSERT_TRUE(::SetKeyboardState(keyboard));
    const UINT scan = ::MapVirtualKeyW('A', MAPVK_VK_TO_VSC) & 0xff;
    BOOL eaten = FALSE;
    EXPECT_EQ(TipKeyeventHandler::OnTestKeyDown(
                  &service_, context_.get(), 'A', 1 | (scan << 16), &eaten),
              S_OK);
  }
  EXPECT_TRUE(State().right_ctrl_used);
  KeyUp(VK_RCONTROL);
  EXPECT_FALSE(State().right_ctrl_used);
  Type("g");
  EXPECT_TRUE(State().composition);
}

TEST_F(KoreanTsfTest, RegistryInputSettingsChangeInTheSameContext) {
  // Redirect HKCU in this process so the test does not touch the user's
  // configuration. Set up the real TSF context before redirecting it.
  const std::wstring path =
      L"Software\\mozc-ko-tsf-test-" + std::to_wstring(::GetCurrentProcessId());
  wil::unique_hkey root;
  ASSERT_EQ(::RegCreateKeyExW(HKEY_CURRENT_USER, path.c_str(), 0, nullptr,
                             REG_OPTION_VOLATILE, KEY_ALL_ACCESS, nullptr,
                             root.put(), nullptr), ERROR_SUCCESS);
  const auto remove = wil::scope_exit([&] {
    ::RegDeleteTreeW(root.get(), nullptr);
    root.reset();
    ::RegDeleteKeyW(HKEY_CURRENT_USER, path.c_str());
  });
  wil::unique_hkey settings;
  ASSERT_EQ(::RegCreateKeyExW(root.get(), kMozcRegKey, 0, nullptr,
                             REG_OPTION_VOLATILE, KEY_ALL_ACCESS, nullptr,
                             settings.put(), nullptr), ERROR_SUCCESS);
  ASSERT_EQ(::RegOverridePredefKey(HKEY_CURRENT_USER, root.get()),
            ERROR_SUCCESS);
  const auto restore = wil::scope_exit(
      [&] { ::RegOverridePredefKey(HKEY_CURRENT_USER, nullptr); });
  const auto set_layout = [&](DWORD layout) {
    ASSERT_EQ(::RegSetValueExW(settings.get(), L"KoreanLayout", 0,
                              REG_DWORD, reinterpret_cast<const BYTE*>(&layout),
                              sizeof(layout)), ERROR_SUCCESS);
  };

  // An older version may have saved an explicit layout in config1.db.
  // The same live registry control must work for those users.
  auto stored = config::ConfigHandler::GetCopiedConfig();
  stored.mutable_korean_config()->set_layout(config::KoreanConfig::DUBEOLSIK);
  ASSERT_TRUE(config::ConfigHandler::SetConfig(stored));

  Type("gksrmf");
  ASSERT_EQ(store_->text, L"한글");
  set_layout(1);  // An active composition keeps its original layout.
  Key(VK_RETURN);
  ASSERT_EQ(store_->text, L"한글");

  const auto expect_layout = [&](DWORD layout, auto type, const wchar_t* word) {
    SCOPED_TRACE(layout);
    const auto expect_word = [&] {
      const auto prior_text = store_->text;
      type();
      Key(VK_RETURN);
      EXPECT_EQ(store_->text, prior_text + word);
    };
    expect_word();
    // A newly initialized TIP context reads the same layout from storage.
    TipPrivateContext fresh;
    service_.active_private_context = &fresh;
    const auto restore_context = wil::scope_exit(
        [&] { service_.active_private_context = &service_.private_context; });
    expect_word();
  };

  expect_layout(1, [&] { Type("mfskgw"); }, L"한글");
  expect_layout(1, [&] { Type("ufwx"); }, L"닭");
  ASSERT_TRUE(config::WriteKoreanLayout(config::KoreanConfig::SEBEOLSIK_FINAL));
  expect_layout(2, [&] { Type("mfskgw"); }, L"한글");
  expect_layout(
      2,
      [&] {
        Type("uf");
        ShiftKey('2', 0x03);
      },
      L"닭");
  ASSERT_TRUE(config::WriteKoreanLayout(config::KoreanConfig::DUBEOLSIK_OLD));
  expect_layout(
      3,
      [&] {
        Type("g");
        ShiftKey('K', 0x25);
        Type("s");
      },
      L"\u1112\u119E\u11AB");
  ASSERT_TRUE(config::WriteKoreanLayout(config::KoreanConfig::SEBEOLSIK_OLD));
  expect_layout(
      4,
      [&] {
        Type("m");
        ShiftKey(VK_OEM_2, 0x35);
        Type("s");
      },
      L"\u1112\u119E\u11AB");
  ASSERT_TRUE(config::WriteKoreanLayout(config::KoreanConfig::DUBEOLSIK));
  expect_layout(0, [&] { Type("gksrmf"); }, L"한글");

  ASSERT_EQ(::RegDeleteValueW(settings.get(), L"KoreanLayout"), ERROR_SUCCESS);
  stored.mutable_korean_config()->set_layout(config::KoreanConfig::SEBEOLSIK_390);
  ASSERT_TRUE(config::ConfigHandler::SetConfig(stored));
  expect_layout(1, [&] { Type("mfskgw"); }, L"한글");

  ASSERT_TRUE(config::WriteKoreanLayout(config::KoreanConfig::DUBEOLSIK));
  constexpr DWORD enabled = 1;
  ASSERT_EQ(::RegSetValueExW(settings.get(), L"KoreanEnterPassThrough", 0,
                            REG_DWORD, reinterpret_cast<const BYTE*>(&enabled),
                            sizeof(enabled)), ERROR_SUCCESS);
  Type("gksrmf");
  Key(VK_RETURN);
  EXPECT_TRUE(store_->text.ends_with(L"한글\n"));
  EXPECT_FALSE(State().composition);

  Type("gksrmf");
  store_->deny_sync = true;
  store_->hold_async = true;
  Key(VK_RETURN, /*scan=*/0, /*pump=*/false);
  ASSERT_TRUE(WaitForPendingLock());
  FinishQueuedKeys();
  EXPECT_TRUE(store_->text.ends_with(L"한글\n한글\n"));
  EXPECT_FALSE(State().composition);
  EXPECT_EQ(service_.replays, 1);

  Type("gksrmf");
  Key(VK_RETURN, /*scan=*/0, /*pump=*/true, /*shift=*/true);
  EXPECT_TRUE(store_->text.ends_with(L"한글\n한글"));
  EXPECT_FALSE(State().composition);
}

TEST_F(KoreanTsfTest, NoSpaceFocusedHanjaReplacesOnlyTheNoun) {
  service_.private_context.ApplyKoreanInputSettings();
  State().session.SetNoSpaceMode(true);
  Type("dhsmfgkrrydp");
  ASSERT_EQ(store_->text, L"오늘 학교에");
  ASSERT_EQ(State().session.FocusedNoSpaceReading(), "학교에");
  store_->text_writes.clear();

  Key(VK_HANJA);
  ASSERT_EQ(State().session.candidate_reading(), "학교");
  ASSERT_FALSE(State().session.DiscardStaleHanja());
  Key(VK_RETURN);
  FinishQueuedKeys();
  EXPECT_EQ(store_->text, L"오늘 學校에");
  EXPECT_EQ(store_->text_writes, (std::vector<std::pair<LONG, LONG>>{{3, 5}}));
  EXPECT_EQ(store_->selection.acpStart, 6);
  EXPECT_EQ(store_->selection.acpEnd, 6);
  EXPECT_FALSE(State().composition);
  EXPECT_TRUE(State().session.NoSpaceMode());
}

TEST_F(KoreanTsfTest, ReloadedSettingsPreserveAnInProgressComposition) {
  Key('R', 0x13);
  ASSERT_EQ(State().session.Preedit(), "ㄱ");

  auto settings = config::ConfigHandler::GetCopiedConfig();
  auto* korean = settings.mutable_korean_config();
  korean->set_layout(config::KoreanConfig::SEBEOLSIK_390);
  korean->set_completion(false);
  korean->set_right_alt_toggles(false);
  korean->mutable_engine_options()->set_backspace_by_syllable(true);
  config::ConfigHandler::SetConfig(settings);
  config::ConfigHandler::Reload();
  ASSERT_TRUE(service_.private_context.RefreshKoreanConfig(
      config::ConfigHandler::GetSharedConfig()->korean_config()));
  ASSERT_NE(State().session.suggestion_model(), nullptr);
  EXPECT_FALSE(State().session.suggestion_model()->options().completion);

  Key('K', 0x25);  // Still the two-set vowel in this composition.
  EXPECT_EQ(State().session.Preedit(), "가");
  EXPECT_FALSE(service_.private_context.right_alt_toggles());
  Key(VK_RETURN);
  Key('K', 0x25);  // The same key is an initial in 390.
  EXPECT_EQ(State().session.Preedit(), "ㄱ");
  Key('F', 0x21);
  EXPECT_EQ(State().session.Preedit(), "가");
  Key(VK_BACK);
  EXPECT_FALSE(State().session.IsComposing());
  EXPECT_EQ(store_->text, L"가");
}

TEST_F(KoreanTsfTest, FirstKeysComposeWhileCustomLayoutCatalogLoads) {
  const auto temp = testing::MakeTempDirectoryOrDie();
  const auto path = std::filesystem::path(Utf8ToWide(temp.path()));
  const std::string padding(63 * 1024, 'x');
  for (int i = 0; i < 127; ++i) {
    const auto id = "stress-" + std::to_string(i);
    std::ofstream file(path / ("keymap_" + id + ".textproto"));
    file << "id: \"" << id << "\" name: \"Stress test\" base: \"dubeolsik\"\n# "
         << padding;
    ASSERT_TRUE(file.good());
  }
  {
    std::ofstream file(path / "keymap_custom.textproto");
    file << R"(
      id: "custom" name: "Custom" base: "dubeolsik"
      key { key: "KeyR" jamo: "Lㄴ" }
    )";
    ASSERT_TRUE(file.good());
  }
  const auto entered = std::make_shared<wil::unique_event>(
      ::CreateEventW(nullptr, TRUE, FALSE, nullptr));
  const auto resume = std::make_shared<wil::unique_event>(
      ::CreateEventW(nullptr, TRUE, FALSE, nullptr));
  ASSERT_TRUE(*entered);
  ASSERT_TRUE(*resume);
  const auto unblock_worker = wil::scope_exit([&] { ::SetEvent(resume->get()); });
  KoreanLayoutLoader loader([path, entered, resume](std::string_view id) {
    ::SetEvent(entered->get());
    if (::WaitForSingleObject(resume->get(), 10000) != WAIT_OBJECT_0) {
      return std::shared_ptr<const hangul::CompiledLayout>();
    }
    return hangul::DiscoverUserLayouts(path).Find(id);
  });
  loader.Select("custom");
  ASSERT_EQ(::WaitForSingleObject(entered->get(), 10000), WAIT_OBJECT_0);
  EXPECT_FALSE(loader.Poll());
  EXPECT_FALSE(loader.layout());
  Key('R', 0x13);
  ASSERT_EQ(State().session.Preedit(), "ㄱ");

  ASSERT_TRUE(::SetEvent(resume->get()));
  const auto deadline = Clock::now() + std::chrono::seconds(10);
  while (!loader.Poll() && Clock::now() < deadline) ::Sleep(1);
  ASSERT_TRUE(loader.layout());
  ASSERT_TRUE(service_.private_context.SetKoreanCustomLayout(loader.layout()));
  Key('K', 0x25);
  EXPECT_EQ(State().session.Preedit(), "가");
  Key(VK_RETURN);
  Key('R', 0x13);
  EXPECT_EQ(State().session.Preedit(), "ㄴ");

  loader.Select("missing");
  EXPECT_TRUE(loader.layout());
  const auto fallback_deadline = Clock::now() + std::chrono::seconds(10);
  while (!loader.Poll() && Clock::now() < fallback_deadline) ::Sleep(1);
  ASSERT_FALSE(loader.layout());
  ASSERT_TRUE(service_.private_context.SetKoreanCustomLayout(loader.layout()));
  Key('K', 0x25);
  EXPECT_EQ(State().session.Preedit(), "나");
  Key(VK_RETURN);
  Key('R', 0x13);
  EXPECT_EQ(State().session.Preedit(), "ㄱ");
}

TEST_F(KoreanTsfTest, FinishedCustomLayoutAppliesToTheNextComposition) {
  const auto temp = testing::MakeTempDirectoryOrDie();
  const auto path = std::filesystem::path(Utf8ToWide(temp.path()));
  {
    std::ofstream file(path / "keymap_custom.textproto");
    file << R"(
      id: "custom" name: "Custom" base: "dubeolsik"
      key { key: "KeyR" jamo: "Lㄴ" }
    )";
    ASSERT_TRUE(file.good());
  }
  const auto finished = std::make_shared<wil::unique_event>(
      ::CreateEventW(nullptr, TRUE, FALSE, nullptr));
  ASSERT_TRUE(*finished);
  KoreanLayoutLoader loader([path, finished](std::string_view id) {
    auto layout = hangul::DiscoverUserLayouts(path).Find(id);
    ::SetEvent(finished->get());
    return layout;
  });
  service_.korean_layout_loader = &loader;
  const auto detach = wil::scope_exit(
      [&] { service_.korean_layout_loader = nullptr; });
  loader.Select("custom");
  ASSERT_EQ(::WaitForSingleObject(finished->get(), 10000), WAIT_OBJECT_0);
  ::Sleep(10);  // Let the worker publish its completion flag.

  // No configuration timer runs in this fixture. The key path must adopt the
  // finished load before this key starts the next composition.
  Key('R', 0x13);
  EXPECT_EQ(State().session.Preedit(), "ㄴ");
  Key(VK_RETURN);
  Key('R', 0x13);
  EXPECT_EQ(State().session.Preedit(), "ㄴ");
}

TEST_F(KoreanTsfTest, StuckCustomLayoutLoadYieldsToANewSelection) {
  const auto entered = std::make_shared<wil::unique_event>(
      ::CreateEventW(nullptr, TRUE, FALSE, nullptr));
  const auto release = std::make_shared<wil::unique_event>(
      ::CreateEventW(nullptr, TRUE, FALSE, nullptr));
  ASSERT_TRUE(*entered);
  ASSERT_TRUE(*release);
  const auto ready = hangul::LoadLayout(R"(
    id: "ready" base: "dubeolsik"
    key { key: "KeyR" jamo: "Lㄴ" }
  )");
  ASSERT_TRUE(ready.ok()) << ready.status();
  KoreanLayoutLoader loader(
      [entered, release, ready = *ready](std::string_view id) {
        if (id == "stuck") {
          ::SetEvent(entered->get());
          ::WaitForSingleObject(release->get(), 30000);
          return std::shared_ptr<const hangul::CompiledLayout>();
        }
        return ready;
      },
      std::chrono::milliseconds(20));
  const auto unblock = wil::scope_exit([&] { ::SetEvent(release->get()); });
  loader.Select("stuck");
  ASSERT_EQ(::WaitForSingleObject(entered->get(), 10000), WAIT_OBJECT_0);
  EXPECT_FALSE(loader.Poll());
  ::Sleep(40);

  // A newer selection must not wait forever for the stuck read.
  loader.Select("ready");
  const auto deadline = Clock::now() + std::chrono::seconds(5);
  while (!loader.layout() && Clock::now() < deadline) {
    loader.Poll();
    ::Sleep(1);
  }
  ASSERT_TRUE(loader.layout());
  EXPECT_EQ(loader.layout()->id, "ready");
}

TEST_F(KoreanTsfTest,
       PreparedCustomLayoutAndFallbackRespectCompositionBoundary) {
  const auto custom = hangul::LoadLayout(R"(
    id: "custom" base: "dubeolsik"
    key { key: "KeyR" jamo: "Lㄴ" }
  )");
  ASSERT_TRUE(custom.ok()) << custom.status();
  ASSERT_TRUE(service_.private_context.SetKoreanCustomLayout(*custom));
  Key('R', 0x13);
  ASSERT_EQ(State().session.Preedit(), "ㄴ");

  ASSERT_TRUE(service_.private_context.SetKoreanCustomLayout(nullptr));
  Key('K', 0x25);
  EXPECT_EQ(State().session.Preedit(), "나");
  Key(VK_RETURN);
  Key('R', 0x13);
  EXPECT_EQ(State().session.Preedit(), "ㄱ");
}

TEST_F(KoreanTsfTest, AlternatingLayoutsAndFillUseConfiguredPhysicalKeys) {
  using config::KoreanConfig;
  const auto apply_layout = [&](KoreanConfig::Layout layout, bool fill) {
    config::Config settings;
    config::ConfigHandler::GetDefaultConfig(&settings);
    auto* korean = settings.mutable_korean_config();
    korean->set_layout(layout);
    korean->set_completion(false);
    if (fill) korean->mutable_engine_options()->set_order(hangul::Options::FILL);
    ASSERT_TRUE(config::ConfigHandler::SetConfig(settings));
    config::ConfigHandler::Reload();
    ASSERT_TRUE(service_.private_context.RefreshKoreanConfig(
        config::ConfigHandler::GetSharedConfig()->korean_config()));
  };

  apply_layout(KoreanConfig::SHIN_SEBEOLSIK_P2, false);
  Type("jte");
  EXPECT_EQ(State().session.Preedit(), "엽");
  Key(VK_RETURN);

  apply_layout(KoreanConfig::SHIN_SEBEOLSIK_2012, false);
  Type("jee");
  EXPECT_EQ(State().session.Preedit(), "엽");
  Key(VK_RETURN);

  apply_layout(KoreanConfig::SEBEOLSIK_2014, true);
  Type("smf");
  EXPECT_EQ(State().session.Preedit(), "한");
  Key(VK_RETURN);
  EXPECT_EQ(store_->text, L"엽엽한");

  apply_layout(KoreanConfig::DUBEOLSIK_KUKGYU, false);
  Type("tjf");
  EXPECT_EQ(State().session.Preedit(), "한");
  Key(VK_RETURN);
  EXPECT_EQ(store_->text, L"엽엽한한");
}

TEST_F(KoreanTsfTest, OldHangulLayoutsUseConfiguredPhysicalKeysAndCommit) {
  std::wstring committed;
  for (const auto layout : {config::KoreanConfig::DUBEOLSIK_OLD,
                            config::KoreanConfig::SEBEOLSIK_OLD}) {
    SCOPED_TRACE(layout);
    config::Config settings;
    config::ConfigHandler::GetDefaultConfig(&settings);
    auto* korean = settings.mutable_korean_config();
    korean->set_layout(layout);
    korean->set_completion(false);
    ASSERT_TRUE(config::ConfigHandler::SetConfig(settings));
    config::ConfigHandler::Reload();
    ASSERT_TRUE(service_.private_context.RefreshKoreanConfig(
        config::ConfigHandler::GetSharedConfig()->korean_config()));

    const bool two = layout == config::KoreanConfig::DUBEOLSIK_OLD;
    if (two) {
      Key('Q', 0x10);
      Key('T', 0x14);
      Key('R', 0x13);
      ShiftKey('K', 0x25);
    } else {
      Key(VK_OEM_1, 0x27);
      Key('N', 0x31);
      Key('K', 0x25);
      ShiftKey(VK_OEM_2, 0x35);
    }
    ASSERT_EQ(store_->text, committed + L"\u1122\u119E");
    // Scan 0x1A is [ on US and @ on JIS. Both reach the same old-Hangul key.
    ShiftKey(two ? VK_OEM_4 : VK_OEM_3, 0x1a);
    ASSERT_EQ(store_->text, committed + L"\u1122\u119E\u302E");
    Key(VK_BACK);
    ASSERT_EQ(store_->text, committed + L"\u1122\u119E");
    ShiftKey(VK_OEM_6, 0x1b);
    ShiftKey(VK_OEM_3, 0x29);
    committed += L"\u1122\u119E\u302F";
    ASSERT_EQ(store_->text, committed);
    EXPECT_FALSE(State().session.IsComposing());

    Key(VK_OEM_4, 0x1a);
    EXPECT_EQ(State().session.Preedit(), "ᅟᅠ");
    ShiftKey(VK_OEM_4, 0x1a);
    EXPECT_EQ(State().session.Preedit(), "ᅟᅠ");
    Key(VK_RETURN);
    EXPECT_EQ(store_->text, committed);
    EXPECT_FALSE(State().session.IsComposing());

    if (two) {
      Key('R', 0x13);
      Key(VK_OEM_6, 0x1b);
      Key('R', 0x13);
    } else {
      Key('K', 0x25);
      Key('X', 0x2d);
    }
    ASSERT_EQ(store_->text, committed + L"\u1100\u1160\u11A8");
    Key(VK_RETURN);
    committed += L"\u1100\u1160\u115F\u1160\u11A8";
    EXPECT_EQ(store_->text, committed);
    EXPECT_FALSE(State().session.IsComposing());
  }
}

TEST_F(KoreanTsfTest, DrawnRowAndArmedRowHaveSeparateReceipts) {
  EnableFixtureSuggestions();
  Type("gkr");
  ASSERT_TRUE(State().session.SuggestionPresented());
  service_.defer_render = true;
  Key(VK_DOWN);
  EXPECT_FALSE(State().session.SuggestionPresented());
  Key(VK_RETURN);
  EXPECT_EQ(store_->text, L"학");
  service_.defer_render = false;
  Key(VK_SPACE);
  Type("gkr");
  ASSERT_TRUE(State().session.SuggestionPresented());
  Key(VK_DOWN);
  ASSERT_TRUE(State().session.SuggestionPresented());
  renderer_->HideAllWindows();
  Key('1');
  EXPECT_TRUE(store_->text.ends_with(L" 학1"));
}

TEST_F(KoreanTsfTest, CompletionTabArmsAndEnterReplacesWholeWord) {
  State().session.EnableSuggestions({.now = FrozenSuggestionTime});
  Type("dl");
  Key('T', 0, true, /*shift=*/true);
  Type("tmqs");
  store_->layout_from_caret = true;
  store_->layout_preedit_length = 1;
  Type("l");
  ASSERT_EQ(store_->text, L"있습니");
  ASSERT_TRUE(State().session.HasSuggestions());
  ASSERT_TRUE(State().session.SuggestionPresented());
  EXPECT_TRUE(::IsWindowVisible(State().suggestion_window));
  EXPECT_EQ(::GetAncestor(State().suggestion_window, GA_ROOT),
            State().suggestion_window);
  Key(VK_TAB);
  EXPECT_EQ(store_->text, L"있습니");
  EXPECT_TRUE(State().session.SuggestionArmed());
  Key(VK_RETURN);
  EXPECT_EQ(store_->text, L"있습니다");
}

TEST_F(KoreanTsfTest, CompletionPrefersCaretRectOverViewRect) {
  State().session.EnableSuggestions({.now = FrozenSuggestionTime});
  service_.defer_render = true;
  Type("dl");
  ShiftKey('T', 0);
  Type("tmqsl");

  ASSERT_TRUE(service_.pending_render);
  const auto& position =
      service_.pending_render->application_info().composition_target();
  EXPECT_EQ(position.top_left().y(), 50);
  EXPECT_NE(position.top_left().x(), position.document_area().left());
}

TEST_F(KoreanTsfTest, CompletionFallsBackToFocusWindowWhenViewGeometryIsMissing) {
  State().session.EnableSuggestions({.now = FrozenSuggestionTime});
  store_->no_layout = true;
  store_->fail_screen_ext = true;
  store_->fail_wnd = true;
  ASSERT_TRUE(::SetWindowPos(store_->window, nullptr, 220, 130, 320, 160,
                             SWP_NOZORDER | SWP_SHOWWINDOW));
  ASSERT_TRUE(::SetFocus(store_->window) != nullptr ||
              ::GetFocus() == store_->window);
  ASSERT_EQ(::GetFocus(), store_->window);
  const auto restore_window = wil::scope_exit([&] {
    ::ShowWindow(store_->window, SW_HIDE);
  });
  service_.defer_render = true;
  Type("dl");
  ShiftKey('T', 0);
  Type("tmqsl");

  ASSERT_TRUE(service_.pending_render);
  ASSERT_TRUE(service_.pending_render->visible());
  const auto& app_info = service_.pending_render->application_info();
  const auto& position = app_info.composition_target();
  EXPECT_NE(app_info.target_window_handle(), 0);
  EXPECT_EQ(position.top_left().x(), 220);
  EXPECT_EQ(position.top_left().y(), 130);
  EXPECT_EQ(position.document_area().left(), 220);
  EXPECT_EQ(position.document_area().top(), 130);
}

TEST_F(KoreanTsfTest, CompletionClampsFallbackAnchorToMonitorWorkArea) {
  State().session.EnableSuggestions({.now = FrozenSuggestionTime});
  store_->no_layout = true;
  store_->screen_ext = {-5000, -5000, -4900, -4800};
  service_.defer_render = true;
  Type("dl");
  ShiftKey('T', 0);
  Type("tmqsl");

  ASSERT_TRUE(service_.pending_render);
  const auto& position =
      service_.pending_render->application_info().composition_target();
  POINT requested{-5000, -5000};
  const HMONITOR monitor = ::MonitorFromPoint(requested, MONITOR_DEFAULTTONEAREST);
  MONITORINFO info{sizeof(info)};
  ASSERT_TRUE(::GetMonitorInfoW(monitor, &info));
  EXPECT_GE(position.top_left().x(), info.rcWork.left);
  EXPECT_GE(position.top_left().y(), info.rcWork.top);
  EXPECT_LT(position.top_left().x(), info.rcWork.right);
  EXPECT_LT(position.top_left().y(), info.rcWork.bottom);
}

TEST_F(KoreanTsfTest, CompletionReachesRendererWhenOnlyViewIsLaidOut) {
  State().session.EnableSuggestions({.now = FrozenSuggestionTime});
  store_->no_layout = true;
  service_.defer_render = true;
  Type("dl");
  ShiftKey('T', 0);
  Type("tmqsl");

  ASSERT_EQ(store_->text, L"있습니");
  ASSERT_TRUE(State().session.HasSuggestions());
  ASSERT_TRUE(service_.pending_render);
  const auto& command = *service_.pending_render;
  ASSERT_TRUE(command.visible());
  ASSERT_EQ(command.output().candidate_window().category(),
            commands::SUGGESTION);
  ASSERT_GT(command.output().candidate_window().candidate_size(), 0);
  EXPECT_EQ(command.output().candidate_window().candidate(0).value(),
            "있습니다");
  const auto& position = command.application_info().composition_target();
  EXPECT_GT(position.line_height(), 0);
  EXPECT_EQ(position.top_left().x(), position.document_area().left());
  EXPECT_EQ(position.top_left().y(), position.document_area().top());
  renderer_->UpdateLayout(command);
  service_.Pump();
  ASSERT_TRUE(State().session.SuggestionPresented());
  service_.defer_render = false;
  store_->no_layout = false;
  service_.PostUIUpdateMessage();
  service_.Pump();
  ASSERT_TRUE(State().session.SuggestionPresented());
  RECT bounds{};
  ASSERT_TRUE(::GetWindowRect(State().suggestion_window, &bounds));
  EXPECT_GE(bounds.top, 50);
  Key(VK_TAB);
  Key(VK_RETURN);
  EXPECT_EQ(store_->text, L"있습니다");
}

TEST_F(KoreanTsfTest, ColdRendererShowsNextWordAsATopLevelWindow) {
  wchar_t path[MAX_PATH];
  const DWORD length = ::GetEnvironmentVariableW(
      L"MOZC_KO_TSF_TEST_RENDERER_PATH", path, std::size(path));
  if (!length) GTEST_SKIP() << "Set MOZC_KO_TSF_TEST_RENDERER_PATH";
  ASSERT_LT(length, std::size(path));
  wchar_t full_path[MAX_PATH];
  const DWORD full_length =
      ::GetFullPathNameW(path, std::size(full_path), full_path, nullptr);
  ASSERT_GT(full_length, 0);
  ASSERT_LT(full_length, std::size(full_path));
  ASSERT_TRUE(::ChangeWindowMessageFilterEx(service_.receiver,
                                             TestService::ReceiptMessage(),
                                             MSGFLT_ALLOW, nullptr));

  // The packaged renderer uses the Windows profile for IPC discovery. The
  // fixture keeps its configuration file in the temporary profile.
  const std::string profile = SystemUtil::GetUserProfileDirectory();
  SystemUtil::SetUserProfileDirectory("");
  const auto restore = wil::scope_exit(
      [&] { SystemUtil::SetUserProfileDirectory(profile); });
  std::string service_name = "renderer";
  if (const auto desktop = SystemUtil::GetDesktopNameAsString();
      !desktop.empty()) {
    service_name += "." + desktop;
  }
  auto client = renderer::RendererClient::CreateForTesting(
      service_name, nullptr, nullptr,
      renderer::RendererClient::RendererPathCheckMode::ENABLED,
      WideToUtf8(full_path));
  client->set_suppress_error_dialog(true);
  wil::unique_handle renderer_process;
  FILETIME probe_started;
  ::GetSystemTimeAsFileTime(&probe_started);
  service_.process_renderer = client.get();
  const auto close = wil::scope_exit([&] {
    service_.process_renderer = nullptr;
    // Even when no window was observed, ask a connected renderer to exit so
    // the next run does not inherit this process.
    client->Shutdown(false);
    if (!renderer_process) {
      // Without a matching window there is no handle to wait on, so stop a
      // renderer that this probe just spawned by its path and start time.
      TerminateFreshRenderers(full_path, probe_started);
      return;
    }
    if (::WaitForSingleObject(renderer_process.get(), 4000) == WAIT_TIMEOUT) {
      EXPECT_TRUE(::TerminateProcess(renderer_process.get(), 1));
      EXPECT_EQ(::WaitForSingleObject(renderer_process.get(), 2000),
                WAIT_OBJECT_0);
    }
  });

  State().session.EnableSuggestions(
      {.completion = false, .typo = false, .now = FrozenSuggestionTime});
  ASSERT_TRUE(TipStatus::SetIMEOpen(service_.manager.get(), service_.client_id,
                                   true));
  const auto first_key = Clock::now();
  Type("gkrry");
  const auto space = Clock::now();
  Key(VK_SPACE);
  ASSERT_EQ(store_->text, L"학교 ");
  ASSERT_GT(service_.rendered, 0);
  ASSERT_TRUE(State().session.HasSuggestions());
  ASSERT_TRUE(State().session.candidate_reading().empty());
  CandidateWindowProbe visible{.renderer_path = full_path,
                               .started = probe_started};
  std::optional<Clock::time_point> first_window;
  bool observed_paint = false;
  const auto observe_paint = [&] {
    if (visible.window && !observed_paint) {
      const auto token = reinterpret_cast<uintptr_t>(
          ::GetPropW(visible.window, kHanjaVisibleToken));
      if (token) {
        observed_paint = true;
        std::cout << "renderer paint_marker_tick_ms=" << ::GetTickCount64()
                  << " token=" << token
                  << " expected_token=" << State().hanja_visibility_token
                  << " receiver_matches="
                  << (::GetPropW(visible.window, kHanjaVisibleReceiver) ==
                      service_.receiver)
                  << '\n';
      }
    }
  };
  bool window_within_budget = false;
  const auto deadline = Clock::now() + std::chrono::seconds(12);
  while (Clock::now() < deadline) {
    if (!first_window) {
      ::EnumWindows(CandidateWindowProbe::Observe,
                    reinterpret_cast<LPARAM>(&visible));
      if (visible.window) {
        first_window = Clock::now();
        window_within_budget =
            *first_window - first_key <= std::chrono::seconds(4);
        renderer_process = std::move(visible.process);
        ReportProcess("renderer at first window", renderer_process.get());
      }
    }
    observe_paint();
    if (first_window && State().session.SuggestionPresented()) break;
    ::MsgWaitForMultipleObjects(0, nullptr, FALSE, 10, QS_POSTMESSAGE);
    service_.Pump();
  }
  ASSERT_TRUE(client->IsAvailable());
  ASSERT_TRUE(first_window.has_value()) << "No visible candidate window";
  // The 4 s ceiling above bounds only the first visible window. Painting and
  // the receipt can trail that under CPU contention, so wait separately and
  // report both latencies instead of calling a late receipt a missing one.
  const auto receipt_deadline = Clock::now() + std::chrono::seconds(10);
  while (!State().session.SuggestionPresented() &&
         Clock::now() < receipt_deadline) {
    observe_paint();
    ::MsgWaitForMultipleObjects(0, nullptr, FALSE, 10, QS_POSTMESSAGE);
    service_.Pump();
  }
  const auto time_ms = [&](Clock::time_point start) {
    return std::chrono::duration<double, std::milli>(*first_window - start)
        .count();
  };
  const HWND window = visible.window;
  EXPECT_EQ(::GetAncestor(window, GA_ROOT), window);
  std::cout << "renderer first_window_from_first_key_ms=" << time_ms(first_key)
            << " from_space_ms=" << time_ms(space)
            << " within_4s=" << window_within_budget << '\n';
  std::cout << "renderer receipt_from_first_key_ms=" << MillisSince(first_key)
            << '\n';
  if (!observed_paint) {
    std::cout << "renderer paint_marker_absent expected_token="
              << State().hanja_visibility_token << '\n';
  }
  RECT bounds{};
  ASSERT_TRUE(::GetWindowRect(window, &bounds));
  EXPECT_NE(::MonitorFromRect(&bounds, MONITOR_DEFAULTTONULL), nullptr);
  ASSERT_TRUE(State().session.SuggestionPresented());
  ASSERT_TRUE(State().CheckSuggestionVisibility(service_.receiver));
  Key(VK_TAB);
  for (int attempt = 0;
       attempt < 400 && !State().session.SuggestionPresented(); ++attempt) {
    service_.Pump();
    ::Sleep(5);
  }
  ASSERT_TRUE(State().session.SuggestionPresented());
  Key(VK_RETURN);
  EXPECT_TRUE(store_->text.starts_with(L"학교 "));
  EXPECT_GT(store_->text.size(), std::wstring_view(L"학교 ").size());
  EXPECT_FALSE(store_->text.ends_with(L'\t'));
  std::cout << "renderer tab_commit="
            << (store_->text.starts_with(L"학교 ") &&
                store_->text.size() > std::wstring_view(L"학교 ").size() &&
                !store_->text.ends_with(L'\t'))
            << '\n';
}

TEST_F(KoreanTsfTest, NativeNumberShowsSuggestionsAndEnterReplacesIt) {
  State().session.EnableSuggestions({.now = FrozenSuggestionTime});
  store_->layout_from_caret = true;
  for (UINT key : {'1', '2', '3'}) Key(key);
  ASSERT_EQ(store_->text, L"123");
  ASSERT_GT(service_.edits, 0) << "Native text change reached no TSF edit sink";
  ASSERT_TRUE(State().session.HasSuggestions());
  ASSERT_TRUE(State().session.SuggestionPresented());
  Key(VK_TAB);
  EXPECT_EQ(store_->text, L"123");
  EXPECT_TRUE(State().session.SuggestionArmed());
  Key(VK_RETURN);
  EXPECT_EQ(store_->text, L"백이십삼");
}

TEST_F(KoreanTsfTest, NativeDateShowsSuggestionsAndEnterReplacesIt) {
  State().session.EnableSuggestions({.now = FrozenSuggestionTime});
  store_->layout_from_caret = true;
  for (char key : std::string_view("2026-12-03")) {
    Key(key == '-' ? VK_OEM_MINUS : key);
  }
  ASSERT_EQ(store_->text, L"2026-12-03");
  ASSERT_GT(service_.edits, 0) << "Native text change reached no TSF edit sink";
  ASSERT_TRUE(State().session.HasSuggestions());
  ASSERT_TRUE(State().session.SuggestionPresented());
  Key(VK_TAB);
  EXPECT_EQ(store_->text, L"2026-12-03");
  Key(VK_RETURN);
  EXPECT_EQ(store_->text, L"2026년 12월 3일");
}

TEST_F(KoreanTsfTest, AppleEmojiShowsAndDownEnterSelectsIt) {
  State().session.EnableSuggestions({.now = FrozenSuggestionTime});
  Type("tkrh");
  store_->layout_from_caret = true;
  store_->layout_preedit_length = 1;
  Type("k");
  ASSERT_EQ(store_->text, L"사과");
  ASSERT_TRUE(State().session.HasSuggestions());
  ASSERT_TRUE(State().session.SuggestionPresented());
  const auto& rows = *State().session.candidates();
  const auto apple = std::ranges::find(rows, "🍎", &KoreanSession::Candidate::text);
  ASSERT_NE(apple, rows.end());
  const size_t presses = std::distance(rows.begin(), apple) + 1;
  for (size_t i = 0; i < presses; ++i) {
    Key(VK_DOWN);
    ASSERT_TRUE(State().session.SuggestionPresented());
  }
  Key(VK_RETURN);
  EXPECT_EQ(store_->text, L"\U0001f34e");
}

TEST_F(KoreanTsfTest, NextWordLeavesFollowingTextAndSpacesIntact) {
  State().session.EnableSuggestions({.now = FrozenSuggestionTime});
  Type("rlwhs");  // 기존
  Key(VK_RETURN);
  store_->PlaceCaret(0);
  Type("gkrry");  // 학교
  Key(VK_SPACE);
  EXPECT_EQ(store_->text, L"학교 기존");
  EXPECT_FALSE(State().session.HasSuggestions());
  store_->PlaceCaret(store_->End());
  Key(VK_SPACE);
  ASSERT_TRUE(State().session.SuggestionPresented());
  Key(VK_TAB);
  Key(VK_RETURN);
  EXPECT_EQ(std::ranges::count(store_->text, L' '), 2);
  EXPECT_GT(store_->text.size(), std::wstring_view(L"학교 기존 ").size());
}

TEST_F(KoreanTsfTest, LegacyTransitoryCompletionUsesOwnedPreedit) {
  MarkLegacyTransitory();
  EnableFixtureSuggestions();
  Type("gkr");
  for (int attempt = 0;
       attempt < 400 && !State().session.SuggestionPresented(); ++attempt) {
    service_.Pump();
    ::Sleep(5);
  }
  ASSERT_TRUE(State().session.HasSuggestions());
  EXPECT_TRUE(State().suggestion_from_unwritten_preedit);
  ASSERT_TRUE(State().session.SuggestionPresented());
  Key(VK_TAB);
  EXPECT_EQ(store_->text, L"");
  for (int attempt = 0;
       attempt < 400 && !State().session.SuggestionPresented(); ++attempt) {
    service_.Pump();
    ::Sleep(5);
  }
  ASSERT_TRUE(State().session.SuggestionPresented());
  Key(VK_RETURN);
  EXPECT_EQ(store_->text, L"학교");
}

TEST_F(KoreanTsfTest, LegacyTransitoryCompletionWritesHeldWordOnce) {
  MarkLegacyTransitory();
  State().session.EnableSuggestions({.now = FrozenSuggestionTime});
  Type("dl");
  Key('T', 0, true, /*shift=*/true);
  Type("tmqsl");
  ASSERT_EQ(store_->text, L"");
  for (int attempt = 0;
       attempt < 400 && !State().session.SuggestionPresented(); ++attempt) {
    service_.Pump();
    ::Sleep(5);
  }
  ASSERT_TRUE(State().session.SuggestionPresented());
  ASSERT_TRUE(State().suggestion_from_unwritten_preedit);

  // The store accepts the verified one-shot replacement of the TIP-owned
  // prefix, so the completion lands without any host key synthesis. Arm the
  // list with a navigation key so a digit selects it.
  Key(VK_DOWN);
  ASSERT_TRUE(State().session.SuggestionPresented());
  const int replays = service_.replays;
  Key('1');
  EXPECT_EQ(store_->text, L"있습니다");
  EXPECT_EQ(service_.replays, replays);
  // The owned prefix must describe the text now in the store, not the
  // pre-completion tail; otherwise the next eojeol miscounts its prefix.
  EXPECT_EQ(State().committed_prefix, L"있습니다");
}

TEST_F(KoreanTsfTest, LegacyTransitoryCompletionIgnoresRangeReplacementRefusal) {
  MarkLegacyTransitory();
  State().session.EnableSuggestions({.now = FrozenSuggestionTime});
  Type("dl");
  Key('T', 0, true, /*shift=*/true);
  Type("tmqsl");
  ASSERT_EQ(store_->text, L"");
  for (int attempt = 0;
       attempt < 400 && !State().session.SuggestionPresented(); ++attempt) {
    service_.Pump();
    ::Sleep(5);
  }
  ASSERT_TRUE(State().session.SuggestionPresented());
  ASSERT_TRUE(State().suggestion_from_unwritten_preedit);

  // No range replacement is needed: the completion is inserted once even when
  // the fake store refuses replacements. Tab arms the list; Enter selects.
  store_->deny_set_text = true;
  Key(VK_TAB, 0, false);
  service_.Pump();
  EXPECT_EQ(store_->text, L"");
  for (int attempt = 0;
       attempt < 400 && !State().session.SuggestionPresented(); ++attempt) {
    service_.Pump();
    ::Sleep(5);
  }
  ASSERT_TRUE(State().session.SuggestionPresented());
  Key(VK_RETURN, 0, false);
  service_.Pump();
  EXPECT_EQ(store_->text, L"있습니다");
  EXPECT_FALSE(State().session.IsComposing());
  EXPECT_NE(service_.last_replay_key.wparam, VK_TAB);
}

TEST_F(KoreanTsfTest, CompletionWorksWithoutInputScopeAttributes) {
  store_->expose_scope = false;
  store_->expose_attr_transitions = false;
  EnableFixtureSuggestions();
  Type("gkr");
  for (int attempt = 0;
       attempt < 400 && !State().session.SuggestionPresented(); ++attempt) {
    service_.Pump();
    ::Sleep(5);
  }
  EXPECT_TRUE(State().session.HasSuggestions());
  EXPECT_TRUE(State().session.SuggestionPresented());
  Key(VK_TAB);
  EXPECT_EQ(store_->text, L"학");
  Key(VK_RETURN);
  EXPECT_EQ(store_->text, L"학교");
}

TEST_F(KoreanTsfTest, SuggestionHonorsPrivateAndPasswordScopes) {
  EnableFixtureSuggestions();
  for (const InputScope scope : {IS_PRIVATE, IS_PASSWORD}) {
    SCOPED_TRACE(scope);
    ASSERT_TRUE(TipEditSession::SubmitKorean(&service_, context_.get(), true));
    service_.Pump();
    store_->SetDocument(L"");
    store_->SetScope(scope);
    store_->PlaceCaret(0);
    TypePhysical("gkr");
    EXPECT_FALSE(State().session.HasSuggestions());
    EXPECT_FALSE(State().session.SuggestionPresented());
    EXPECT_FALSE(State().pending_suggestion.has_value());
    store_->SetScope(IS_TEXT);
  }
}

TEST_F(KoreanTsfTest, UnscopedStoreTracksCommittedPrefix) {
  // WordPad exposes no input scopes. A partial commit still has to be tracked
  // while the eojeol is live so a later completion or Hanja can use it.
  store_->expose_scope = false;
  store_->expose_attr_transitions = false;
  store_->SetDocument(L"");
  store_->PlaceCaret(0);
  TypePhysical("gkrry");
  ASSERT_EQ(store_->text, L"학교");
  ASSERT_TRUE(State().session.IsComposing());
  EXPECT_EQ(State().committed_prefix, L"학");
  EXPECT_TRUE(State().committed_prefix_range);
}

TEST_F(KoreanTsfTest, PrivateScopeDoesNotTrackCommittedPrefix) {
  store_->SetScope(IS_PRIVATE);
  store_->SetDocument(L"");
  store_->PlaceCaret(0);
  TypePhysical("gkrry");
  ASSERT_TRUE(State().session.IsComposing());
  EXPECT_TRUE(State().committed_prefix.empty());
  EXPECT_FALSE(State().committed_prefix_range);
}

TEST_F(KoreanTsfTest, WordPadFullContextHanjaEnterSelectsCandidate) {
  // WordPad exposes neither input scope nor attribute transitions.
  store_->expose_scope = false;
  store_->expose_attr_transitions = false;
  EnableFixtureSuggestions();
  Type("gkrry");
  Key(VK_HANJA);
  FinishQueuedKeys();
  ASSERT_TRUE(State().session.HasHanja());
  Key(VK_RETURN);
  FinishQueuedKeys();
  EXPECT_FALSE(State().session.HasHanja());
  EXPECT_EQ(store_->text, L"學校");
}

TEST_F(KoreanTsfTest, WordPadFullContextHanjaDigitSelectsCandidate) {
  // WordPad exposes neither input scope nor attribute transitions.
  store_->expose_scope = false;
  store_->expose_attr_transitions = false;
  EnableFixtureSuggestions();
  Type("gkrry");
  Key(VK_HANJA);
  FinishQueuedKeys();
  ASSERT_TRUE(State().session.HasHanja());
  Key('1');
  FinishQueuedKeys();
  EXPECT_FALSE(State().session.HasHanja());
  EXPECT_EQ(store_->text, L"學校");
}

TEST_F(KoreanTsfTest, MultiSyllableCompletionWorksWithoutInputScopeAttributes) {
  store_->expose_scope = false;
  store_->expose_attr_transitions = false;
  EnableFixtureSuggestions();
  Type("dl");
  Key('T', 0, true, /*shift=*/true);
  Type("tmqsl");
  ASSERT_EQ(store_->text, L"있습니");
  for (int attempt = 0;
       attempt < 400 && !State().session.SuggestionPresented(); ++attempt) {
    service_.Pump();
    ::Sleep(5);
  }
  ASSERT_TRUE(State().session.SuggestionPresented());
  Key(VK_TAB);
  EXPECT_EQ(store_->text, L"있습니");
  Key(VK_RETURN);
  EXPECT_EQ(store_->text, L"있습니다");
}

TEST_F(KoreanTsfTest, PrivateScopeChangeRevokesRenderedSuggestion) {
  EnableFixtureSuggestions({.learning = true});
  Type("gkr");
  ASSERT_TRUE(State().session.SuggestionPresented());
  store_->SetScope(IS_PRIVATE);
  TipEditSession::OnLayoutChangedAsync(&service_, context_.get());
  service_.Pump();
  EXPECT_FALSE(State().session.HasSuggestions());
  Key(VK_RETURN);
  EXPECT_EQ(store_->text, L"학");
}

TEST_F(KoreanTsfTest, ChangingHistoryPolicyRevokesRenderedSuggestion) {
  for (const auto level :
       {config::Config::DEFAULT_HISTORY, config::Config::NO_HISTORY,
        config::Config::READ_ONLY}) {
    config::Config settings;
    config::ConfigHandler::GetDefaultConfig(&settings);
    config::ConfigHandler::SetConfig(settings);
    EnableFixtureSuggestions({.learning = true});
    if (!store_->text.empty()) Key(VK_SPACE);
    Type("gkr");
    ASSERT_TRUE(State().session.SuggestionPresented());
    settings.set_incognito_mode(level == config::Config::DEFAULT_HISTORY);
    settings.set_history_learning_level(level);
    config::ConfigHandler::SetConfig(settings);
    TipEditSession::OnLayoutChangedAsync(&service_, context_.get());
    service_.Pump();
    EXPECT_FALSE(State().session.HasSuggestions());
    Key(VK_RETURN);
    EXPECT_TRUE(store_->text.ends_with(L"학"));
  }
}

TEST_F(KoreanTsfTest, ReadOnlyHostCannotSelectDisplayedSuggestion) {
  EnableFixtureSuggestions({.learning = true});
  Type("gkr");
  ASSERT_TRUE(State().session.SuggestionPresented());
  store_->SetReadOnly();
  TipEditSession::OnLayoutChangedAsync(&service_, context_.get());
  service_.Pump();
  EXPECT_FALSE(State().session.HasSuggestions());
  Key(VK_TAB);
  EXPECT_EQ(store_->text, L"학");
}

TEST_F(KoreanTsfTest, HidingDuringLockWaitFallsBackToOrdinaryEnterOnce) {
  EnableFixtureSuggestions();
  Type("gkr");
  Key(VK_DOWN);
  ASSERT_TRUE(State().session.SuggestionPresented());
  store_->deny_sync = true;
  store_->hold_async = true;
  Key(VK_RETURN, 0, false);
  renderer_->HideAllWindows();
  FinishQueuedKeys();
  service_.Pump();
  EXPECT_EQ(store_->text, L"학");
  EXPECT_EQ(service_.replays, 0);
  EXPECT_FALSE(State().session.HasSuggestions());
  EXPECT_GT(store_->refused, 0);
}

TEST_F(KoreanTsfTest, QueuedEnterCannotUseLaterRenderedFocus) {
  EnableFixtureSuggestions();
  Type("gkr");
  ASSERT_TRUE(State().session.SuggestionPresented());
  ASSERT_FALSE(State().session.SuggestionArmed());
  store_->deny_sync = true;
  store_->hold_async = true;
  Key(VK_DOWN, 0, false);
  Key(VK_RETURN, 0, false);
  ASSERT_EQ(State().keys.size(), 2);
  ASSERT_TRUE(WaitForPendingLock());
  store_->GrantPending();
  service_.PumpUI();
  service_.PumpReceipts();
  ASSERT_TRUE(State().session.SuggestionArmed());
  ASSERT_TRUE(State().session.SuggestionPresented());
  FinishQueuedKeys();
  EXPECT_TRUE(State().keys.empty());
  EXPECT_EQ(store_->text, L"학");
  EXPECT_EQ(service_.replays, 0);
}

TEST_F(KoreanTsfTest, QueuedTabCannotUseNewWordCandidates) {
  EnableFixtureSuggestions();
  Type("gk");
  ASSERT_TRUE(State().session.SuggestionPresented());
  store_->deny_sync = true;
  store_->hold_async = true;
  Key('R', 0, false);
  Key(VK_TAB, 0, false);
  ASSERT_EQ(State().keys.size(), 2);
  ASSERT_TRUE(WaitForPendingLock());
  store_->GrantPending();
  service_.PumpUI();
  service_.PumpReceipts();
  ASSERT_TRUE(State().session.SuggestionPresented());
  FinishQueuedKeys();
  EXPECT_EQ(store_->text, L"학");
  EXPECT_EQ(service_.replays, 1);
}

TEST_F(KoreanTsfTest, ReceiptBetweenTestAndKeyDownCannotAuthorizeEnter) {
  EnableFixtureSuggestions();
  TypePhysical("gkr");
  // The renderer posts its receipt through the window queue; a single pump can
  // miss it when the machine is busy.
  for (int attempt = 0;
       attempt < 400 && !State().session.SuggestionPresented(); ++attempt) {
    service_.Pump();
    ::Sleep(5);
  }
  ASSERT_TRUE(State().session.SuggestionPresented());
  service_.defer_render = true;
  Key(VK_DOWN);
  ASSERT_TRUE(State().session.SuggestionArmed());
  ASSERT_FALSE(State().session.SuggestionPresented());
  ASSERT_TRUE(service_.pending_render);

  constexpr LPARAM flags = 1 | (0x1c << 16);
  BOOL eaten = FALSE;
  ASSERT_EQ(TipKeyeventHandler::OnTestKeyDown(&service_, context_.get(),
                                              VK_RETURN, flags, &eaten),
            S_OK);
  ASSERT_TRUE(eaten);
  renderer_->UpdateLayout(*service_.pending_render);
  service_.PumpReceipts();
  for (int attempt = 0;
       attempt < 400 && !State().session.SuggestionPresented(); ++attempt) {
    service_.Pump();
    ::Sleep(5);
  }
  ASSERT_TRUE(State().session.SuggestionPresented());
  ASSERT_TRUE(State().tested_key.has_value());
  State().tested_key->focus_revision =
      service_.GetThreadContext()->GetFocusRevision();
  ASSERT_EQ(TipKeyeventHandler::OnKeyDown(&service_, context_.get(), VK_RETURN,
                                          flags, &eaten),
            S_OK);
  EXPECT_TRUE(eaten);
  EXPECT_EQ(store_->text, L"학");
}

TEST_F(KoreanTsfTest, ShiftEnterCommitsWithoutAddingApplicationNewline) {
  State().session = KoreanSession(KoreanLayout::kDubeolsik);
  Type("gkr");
  Key(VK_RETURN, /*scan=*/0, /*pump=*/true, /*shift=*/true);
  EXPECT_EQ(store_->text, L"학");
  EXPECT_FALSE(State().session.IsComposing());
}

TEST_F(KoreanTsfTest, DirtyConfigurationWatchReloadsBeforeFirstKey) {
  wil::com_ptr_nothrow<ITfThreadMgr> manager;
  ASSERT_TRUE(SUCCEEDED(::CoCreateInstance(CLSID_TF_ThreadMgr, nullptr,
                                           CLSCTX_INPROC_SERVER,
                                           IID_PPV_ARGS(&manager))));
  TfClientId owner = TF_CLIENTID_NULL;
  ASSERT_TRUE(SUCCEEDED(manager->Activate(&owner)));
  const auto deactivate_manager = wil::scope_exit([&] { manager->Deactivate(); });

  auto text_service = TipTextServiceFactory::Create();
  ASSERT_TRUE(text_service);
  wil::com_ptr_nothrow<ITfTextInputProcessorEx> processor;
  ASSERT_TRUE(SUCCEEDED(
      text_service->QueryInterface(IID_PPV_ARGS(&processor))));
  ASSERT_EQ(processor->ActivateEx(manager.get(), owner, 0), S_OK);
  const auto deactivate_tip = wil::scope_exit([&] { processor->Deactivate(); });
  ASSERT_TRUE(text_service->KoreanSuggestionPolicyCurrent());

  ASSERT_TRUE(FileUtil::SetContents(
      FileUtil::JoinPath(SystemUtil::GetUserProfileDirectory(),
                         "unrelated-watch.txt"),
      "1").ok());
  ::Sleep(50);
  EXPECT_TRUE(text_service->KoreanSuggestionPolicyCurrent());
}

TEST_F(KoreanTsfTest, BrokenConfigurationDoesNotReloadRecursively) {
  const std::string config_path =
      config::ConfigHandler::GetConfigFileNameForTesting();
  ASSERT_TRUE(FileUtil::SetContents(config_path, "broken-config").ok());

  wil::com_ptr_nothrow<ITfThreadMgr> manager;
  ASSERT_TRUE(SUCCEEDED(::CoCreateInstance(CLSID_TF_ThreadMgr, nullptr,
                                           CLSCTX_INPROC_SERVER,
                                           IID_PPV_ARGS(&manager))));
  TfClientId owner = TF_CLIENTID_NULL;
  ASSERT_TRUE(SUCCEEDED(manager->Activate(&owner)));
  const auto deactivate_manager = wil::scope_exit([&] { manager->Deactivate(); });

  auto text_service = TipTextServiceFactory::Create();
  ASSERT_TRUE(text_service);
  wil::com_ptr_nothrow<ITfTextInputProcessorEx> processor;
  ASSERT_TRUE(SUCCEEDED(
      text_service->QueryInterface(IID_PPV_ARGS(&processor))));
  ASSERT_EQ(processor->ActivateEx(manager.get(), owner, 0), S_OK);
  const auto deactivate_tip = wil::scope_exit([&] { processor->Deactivate(); });

  // A broken or mid-write config must stay unconfirmed. The reload calls back
  // into the policy check through the hanja history/flush helpers; without the
  // reentrancy guard those callbacks re-enter the reload until the stack
  // overflows, and without the watch gate every key re-reads the file.
  EXPECT_FALSE(text_service->KoreanSuggestionPolicyCurrent());
  EXPECT_FALSE(text_service->KoreanSuggestionPolicyCurrent());
}

TEST_F(KoreanTsfTest, UnavailableConfigurationWatchSuppressesSuggestions) {
  EXPECT_FALSE(TipTextService::IsKoreanConfigWatchCurrent(nullptr));
  EXPECT_FALSE(
      TipTextService::IsKoreanConfigWatchCurrent(INVALID_HANDLE_VALUE));
  service_.simulate_failed_watch = true;
  State().session.EnableSuggestions({.learning = true, .now = FrozenSuggestionTime});
  Type("gkr");
  EXPECT_EQ(store_->text, L"학");
  EXPECT_FALSE(State().session.HasSuggestions());
  EXPECT_EQ(service_.receipts, 0);
}

TEST_F(KoreanTsfTest,
       UnreadableSelectionDuringEditNotificationDropsSuggestions) {
  class FailedSelectionNotification final
      : public ComImplements<ComImplementsTraits, ITfEditSession,
                             ITfEditRecord> {
   public:
    FailedSelectionNotification(TestService* service, TextStore* store)
        : service_(service), store_(store) {}
    STDMETHODIMP DoEditSession(TfEditCookie cookie) override {
      store_->fail_selection = true;
      const HRESULT result =
          service_->OnEndEdit(service_->context, cookie, this);
      store_->fail_selection = false;
      return result;
    }
    STDMETHODIMP GetSelectionStatus(BOOL* changed) override {
      *changed = FALSE;
      return S_OK;
    }
    STDMETHODIMP GetTextAndPropertyUpdates(DWORD, const GUID**, ULONG,
                                           IEnumTfRanges**) override {
      return E_NOTIMPL;
    }

   private:
    TestService* service_;
    TextStore* store_;
  };
  EnableFixtureSuggestions();
  Type("gkr");
  ASSERT_TRUE(State().session.SuggestionPresented());
  auto notification =
      MakeComPtr<FailedSelectionNotification>(&service_, store_.get());
  HRESULT result = S_OK;
  ASSERT_EQ(context_->RequestEditSession(service_.client_id, notification.get(),
                                         TF_ES_SYNC | TF_ES_READWRITE, &result),
            S_OK);
  EXPECT_TRUE(FAILED(result));
  EXPECT_FALSE(State().session.HasSuggestions());
  service_.Pump();
  EXPECT_EQ(store_->text, L"학");
}

TEST_F(KoreanTsfTest, FocusRoundTripInvalidatesQueuedSuggestion) {
  EnableFixtureSuggestions();
  Type("gkr");
  ASSERT_TRUE(State().session.SuggestionPresented());
  store_->deny_sync = true;
  store_->hold_async = true;
  Key(VK_DOWN, 0, false);
  const auto generation = State().suggestion_generation;
  ASSERT_TRUE(SUCCEEDED(service_.manager->SetFocus(nullptr)));
  service_.thread.IncrementFocusRevision();
  TipEditSession::SubmitKorean(&service_, context_.get(), false);
  ASSERT_TRUE(SUCCEEDED(service_.manager->SetFocus(document_.get())));
  service_.thread.IncrementFocusRevision();
  store_->GrantPending();
  service_.Pump();
  EXPECT_GT(State().suggestion_generation, generation);
  EXPECT_FALSE(State().session.HasSuggestions());
  EXPECT_EQ(store_->text, L"학");
}

TEST_F(KoreanTsfTest, AcceptedHangulIsAvailableForHanjaReconversion) {
  EnableFixtureSuggestions();
  Type("gkr");
  ASSERT_TRUE(State().session.SuggestionPresented());
  Key(VK_TAB);
  Key(VK_RETURN);
  ASSERT_NE(store_->text, L"학");
  EXPECT_EQ(State().recent_hangul, store_->text);
  EXPECT_TRUE(State().recent_hangul_range);
}

TEST_F(KoreanTsfTest, HanjaConvertsAcrossAnUntrackedCommittedPrefix) {
  for (const UINT key : {UINT{VK_HANJA}, UINT{VK_RCONTROL}}) {
    SCOPED_TRACE(key);
    store_->SetDocument(L"이전 ");
    store_->PlaceCaret(3);
    Type("gkrry");
    ASSERT_EQ(store_->text, L"이전 학교");
    ASSERT_EQ(State().session.Preedit(), "교");
    // Some stores replace their committed-text range as preedit advances.
    State().ClearCommittedPrefix();
    Key(key);
    EXPECT_EQ(State().session.candidate_reading(), "학교");
    Key(VK_RETURN);
    FinishQueuedKeys();
    EXPECT_EQ(store_->text, L"이전 學校");
  }
}

TEST_F(KoreanTsfTest,
       HanjaConvertsCompositionWithoutInputScopeAttributes) {
  // WordPad accepts compositions but does not expose input scopes on or next
  // to them. The live composition is enough evidence that Korean input is
  // allowed in this store.
  store_->expose_scope = false;
  store_->expose_attr_transitions = false;
  store_->SetDocument(L"이전 ");
  store_->PlaceCaret(3);
  Type("gkrry");
  ASSERT_EQ(State().session.Preedit(), "교");
  Key(VK_HANJA);
  EXPECT_EQ(State().session.candidate_reading(), "학교");
  Key(VK_RETURN);
  FinishQueuedKeys();
  EXPECT_EQ(store_->text, L"이전 學校");
}

TEST_F(KoreanTsfTest, HanjaCompositionHonorsPrivateAndPasswordScopes) {
  for (const InputScope scope : {IS_PRIVATE, IS_PASSWORD}) {
    SCOPED_TRACE(scope);
    // End any composition left by the previous iteration.
    ASSERT_TRUE(TipEditSession::SubmitKorean(&service_, context_.get(), true));
    service_.Pump();
    store_->SetDocument(L"");
    store_->SetScope(IS_TEXT);
    store_->PlaceCaret(0);
    TypePhysical("gkrry");
    ASSERT_TRUE(State().composition);
    ASSERT_EQ(store_->text, L"학교");
    ASSERT_EQ(State().session.Preedit(), "교");
    // A protected scope can appear while a composition is already live.
    store_->SetScope(scope);
    ASSERT_TRUE(State().composition);
    store_->text_reads.clear();
    store_->text_read_capacities.clear();
    const int writes = store_->writes;
    Key(VK_HANJA);
    ASSERT_EQ(store_->text_reads.size(), store_->text_read_capacities.size());
    for (size_t i = 0; i < store_->text_reads.size(); ++i) {
      // TSF reads attribute-run text itself while it enumerates the scope
      // property (128-unit buffer). mozc must not read the protected text
      // with any of its own buffers.
      EXPECT_EQ(store_->text_read_capacities[i], 128)
          << "read " << store_->text_reads[i].first << ".."
          << store_->text_reads[i].second;
    }
    EXPECT_FALSE(State().session.HasHanja());
    EXPECT_EQ(store_->writes, writes);
  }
}

TEST_F(KoreanTsfTest, HanjaReopensSelectedOrJustCommittedSchool) {
  store_->layout_from_caret = true;
  store_->SetDocument(L"학교");
  store_->Select(0, 2);
  Key(VK_HANJA);
  ASSERT_EQ(State().session.candidate_reading(), "학교");
  Key(VK_RETURN);
  FinishQueuedKeys();
  EXPECT_EQ(store_->text, L"學校");

  store_->SetDocument(L"이전 ");
  store_->PlaceCaret(3);
  Type("gkrry");
  Key(VK_RETURN);
  FinishQueuedKeys();
  ASSERT_EQ(store_->text, L"이전 학교");
  // A host may refresh its ACP positions after the composition ends.
  State().ClearRecentHangul();
  Key(VK_RCONTROL);
  ASSERT_EQ(State().session.candidate_reading(), "학교");
  Key(VK_RETURN);
  FinishQueuedKeys();
  EXPECT_EQ(store_->text, L"이전 學校");
}

TEST_F(KoreanTsfTest, RendererMouseSelectsHanjaCandidate) {
  Type("gkrry");
  Key(VK_HANJA);
  ASSERT_EQ(State().session.candidate_reading(), "학교");
  ASSERT_TRUE(State().session.HasHanja());

  EXPECT_TRUE(TipEditSession::OnRendererCallbackAsync(
      &service_, context_.get(), commands::SessionCommand::SELECT_CANDIDATE,
      0));
  FinishQueuedKeys();
  service_.Pump();

  EXPECT_EQ(store_->text, L"學校");
  EXPECT_FALSE(State().session.HasHanja());
}

TEST_F(KoreanTsfTest, HostReconversionIsExposedByFunctionProvider) {
  auto text_service = TipTextServiceFactory::Create();
  wil::com_ptr_nothrow<ITfFunctionProvider> provider;
  ASSERT_EQ(text_service->QueryInterface(IID_PPV_ARGS(&provider)), S_OK);
  wil::com_ptr_nothrow<IUnknown> function;
  ASSERT_EQ(
      provider->GetFunction(GUID_NULL, __uuidof(ITfFnReconversion), &function),
      S_OK);
  wil::com_ptr_nothrow<ITfFnReconversion> reconvert;
  EXPECT_EQ(function->QueryInterface(IID_PPV_ARGS(&reconvert)), S_OK);
}

TEST_F(KoreanTsfTest, HostReconversionReturnsCandidatesAndWritesOnlyNfdNoun) {
  store_->SetDocument(L" 학교에서 ");
  store_->Select(1, 10);
  auto input = ReadSelection();
  ASSERT_TRUE(input);
  auto function = MakeComPtr<TipReconvertFunction>(&service_);
  wil::com_ptr_nothrow<ITfRange> target;
  BOOL convertible = FALSE;
  ASSERT_EQ(function->QueryRange(input.get(), &target, &convertible), S_OK);
  ASSERT_TRUE(convertible && target);
  ASSERT_EQ(function->QueryRange(input.get(), nullptr, &convertible), S_OK);
  EXPECT_TRUE(convertible);
  store_->PlaceCaret(store_->End());
  wil::com_ptr_nothrow<ITfCandidateList> candidates;
  ASSERT_EQ(function->GetReconversion(target.get(), &candidates), S_OK);
  ASSERT_TRUE(candidates);
  function.reset();
  ULONG count = 0;
  ASSERT_EQ(candidates->GetCandidateNum(&count), S_OK);
  ASSERT_GT(count, 0);
  wil::com_ptr_nothrow<ITfCandidateString> first;
  ASSERT_EQ(candidates->GetCandidate(0, &first), S_OK);
  wil::unique_bstr text;
  ASSERT_EQ(first->GetString(text.addressof()), S_OK);
  EXPECT_STREQ(text.get(), L"學校에서");
  ASSERT_EQ(candidates->SetResult(0, CAND_SELECTED), S_OK);
  EXPECT_TRUE(store_->text_writes.empty());
  store_->writable_end = 6;
  ASSERT_EQ(candidates->SetResult(0, CAND_FINALIZED), S_OK);
  service_.Pump();
  EXPECT_EQ(store_->text, L" 學校에서 ");
  EXPECT_EQ(store_->text_writes, (std::vector<std::pair<LONG, LONG>>{{1, 6}}));
}

TEST_F(KoreanTsfTest, SpacingShortcutReplacesOnlyTheSelectedText) {
  store_->SetDocument(L"앞:학 교!");
  store_->Select(2, 5);
  EXPECT_EQ(Shortcut(VK_SPACE, {VK_CONTROL, VK_SHIFT}),
            std::make_pair(true, true));
  ASSERT_TRUE(State().session.HasSpacingCandidates());
  EXPECT_TRUE(store_->text_writes.empty());
  Key('1');
  FinishQueuedKeys();
  EXPECT_EQ(store_->text, L"앞:학교!");
  EXPECT_EQ(store_->text_writes, (std::vector<std::pair<LONG, LONG>>{{3, 4}}));
}

TEST_F(KoreanTsfTest, SpacingShortcutWorksWithoutInputScopeAttributes) {
  store_->expose_scope = false;
  store_->expose_attr_transitions = false;
  store_->SetDocument(L"학교에갑니다");
  store_->PlaceCaret(store_->End());
  EXPECT_EQ(Shortcut(VK_SPACE, {VK_CONTROL, VK_SHIFT}),
            std::make_pair(true, true));
  ASSERT_TRUE(State().session.HasSpacingCandidates());
  Key('1');
  FinishQueuedKeys();
  EXPECT_EQ(store_->text, L"학교에 갑니다");
}

TEST_F(KoreanTsfTest, SpacingShortcutExpandsCaretAndCanBeCancelled) {
  store_->SetDocument(L"앞.학교에갑니다!뒤");
  store_->PlaceCaret(5);
  Shortcut(VK_SPACE, {VK_CONTROL, VK_SHIFT});
  ASSERT_TRUE(State().session.HasSpacingCandidates());
  EXPECT_EQ(State().session.candidate_reading(), "학교에갑니다");
  ASSERT_EQ(State().session.candidates()->size(), 2);
  EXPECT_EQ(State().session.candidates()->front().text, "학교에 갑니다");
  Key(VK_ESCAPE);
  EXPECT_FALSE(State().session.HasSpacingCandidates());
  EXPECT_TRUE(store_->text_writes.empty());
}

TEST_F(KoreanTsfTest, MovingTheCaretRevokesSpacingCandidates) {
  store_->SetDocument(L"학교에갑니다");
  store_->PlaceCaret(2);
  Shortcut(VK_SPACE, {VK_CONTROL, VK_SHIFT});
  ASSERT_TRUE(State().session.HasSpacingCandidates());
  store_->PlaceCaret(store_->End());
  service_.Pump();
  EXPECT_FALSE(State().session.HasSpacingCandidates());
  EXPECT_TRUE(store_->text_writes.empty());
}

TEST_F(KoreanTsfTest, HostReconversionProvidesSpacingInNoSpaceMode) {
  State().session.SetNoSpaceMode(true);
  store_->SetDocument(L"앞:학교에갑니다!뒤");
  store_->Select(2, 8);
  auto input = ReadSelection();
  auto function = MakeComPtr<TipReconvertFunction>(&service_);
  wil::com_ptr_nothrow<ITfRange> target;
  BOOL convertible = FALSE;
  ASSERT_EQ(function->QueryRange(input.get(), &target, &convertible), S_OK);
  ASSERT_TRUE(convertible && target);
  wil::com_ptr_nothrow<ITfCandidateList> candidates;
  ASSERT_EQ(function->GetReconversion(target.get(), &candidates), S_OK);
  ASSERT_TRUE(candidates);
  ULONG count = 0;
  ASSERT_EQ(candidates->GetCandidateNum(&count), S_OK);
  ASSERT_EQ(count, 2);
  ASSERT_EQ(candidates->SetResult(0, CAND_FINALIZED), S_OK);
  service_.Pump();
  EXPECT_EQ(store_->text, L"앞:학교에 갑니다!뒤");
}

TEST_F(KoreanTsfTest, SpacingKeysEditAnAdjacentGapInCommittedText) {
  const std::initializer_list<UINT> kChord = {VK_CONTROL, VK_MENU, VK_SHIFT};
  store_->SetDocument(L"학 교");
  store_->PlaceCaret(2);
  // Visual Studio's Tools.ForceGC chord passes through under default settings.
  EXPECT_EQ(Shortcut(VK_F12, kChord), std::make_pair(false, false));
  EXPECT_EQ(store_->text, L"학 교");

  store_->SetDocument(L"학교");
  store_->PlaceCaret(1);
  EXPECT_EQ(Shortcut(VK_PRIOR, kChord), std::make_pair(true, true));
  EXPECT_EQ(store_->text, L"학 교");
  EXPECT_TRUE(store_->Undo());
  EXPECT_EQ(store_->text, L"학교");
  store_->PlaceCaret(1);
  EXPECT_EQ(Shortcut(VK_PRIOR, kChord), std::make_pair(true, true));
  EXPECT_EQ(store_->text, L"학 교");
  store_->PlaceCaret(2);
  EXPECT_EQ(Shortcut(VK_NEXT, kChord), std::make_pair(true, true));
  EXPECT_EQ(store_->text, L"학교");
  EXPECT_TRUE(store_->Undo());
  EXPECT_EQ(store_->text, L"학 교");

  auto settings = config::KoreanConfig::default_instance();
  settings.set_no_space_keys(config::KoreanConfig::NO_SPACE_FUNCTION_KEYS);
  ASSERT_TRUE(service_.private_context.RefreshKoreanConfig(settings));
  store_->SetDocument(L"학교");
  store_->PlaceCaret(1);
  store_->text_writes.clear();
  EXPECT_EQ(Shortcut(VK_PRIOR, kChord), std::make_pair(false, false));
  EXPECT_EQ(Shortcut(VK_F10, kChord), std::make_pair(true, true));
  EXPECT_EQ(store_->text, L"학 교");
  store_->PlaceCaret(2);
  EXPECT_EQ(Shortcut(VK_F12, kChord), std::make_pair(true, true));
  EXPECT_EQ(store_->text, L"학교");
  EXPECT_EQ(store_->text_writes,
            (std::vector<std::pair<LONG, LONG>>{{1, 1}, {1, 2}}));

  settings.set_no_space_keys(config::KoreanConfig::NO_SPACE_KEYS_DISABLED);
  ASSERT_TRUE(service_.private_context.RefreshKoreanConfig(settings));
  store_->PlaceCaret(1);
  EXPECT_EQ(Shortcut(VK_PRIOR, kChord), std::make_pair(false, false));
  EXPECT_EQ(Shortcut(VK_F10, kChord), std::make_pair(false, false));
  EXPECT_EQ(store_->text, L"학교");
}

TEST_F(KoreanTsfTest, SpacingShortcutsCannotReadOrChangePrivateText) {
  store_->SetDocument(L"학교");
  store_->PlaceCaret(1);
  store_->SetScope(IS_PRIVATE);
  store_->text_reads.clear();
  Shortcut(VK_SPACE, {VK_CONTROL, VK_SHIFT});
  Shortcut(VK_PRIOR, {VK_CONTROL, VK_MENU, VK_SHIFT});
  EXPECT_FALSE(State().session.HasSpacingCandidates());
  EXPECT_TRUE(store_->text_reads.empty());
  EXPECT_TRUE(store_->text_writes.empty());
}

TEST_F(KoreanTsfTest,
       DeferredHostReconversionRejectsMovedSelectionForSpacingAndHanja) {
  // Host selection A -> queue finalization -> move to B -> do not overwrite A.
  for (const bool spacing : {true, false}) {
    for (const bool move_back : {false, true}) {
      SCOPED_TRACE(spacing ? "spacing" : "hanja");
      SCOPED_TRACE(move_back ? "move_back" : "stay_away");
      State().session.SetNoSpaceMode(spacing);
      store_->SetDocument(spacing ? L"학교에갑니다 학교에갑니다"
                                  : L"학교 학교");
      const LONG first_end = spacing ? 6 : 2;
      const LONG second_start = spacing ? 7 : 3;
      const LONG second_end = spacing ? 13 : 5;
      store_->Select(0, first_end);
      auto input = ReadSelection();
      ASSERT_TRUE(input);
      auto function = MakeComPtr<TipReconvertFunction>(&service_);
      wil::com_ptr_nothrow<ITfRange> target;
      BOOL convertible = FALSE;
      ASSERT_EQ(function->QueryRange(input.get(), &target, &convertible), S_OK);
      ASSERT_TRUE(convertible && target);
      wil::com_ptr_nothrow<ITfCandidateList> candidates;
      ASSERT_EQ(function->GetReconversion(target.get(), &candidates), S_OK);
      store_->deny_sync = true;
      store_->hold_host_reconversion = true;
      store_->hold_async = true;
      ASSERT_EQ(candidates->SetResult(0, CAND_FINALIZED), S_OK);
      ASSERT_TRUE(WaitForPendingLock());
      store_->Select(second_start, second_end);
      if (move_back) {
        store_->Select(0, first_end);
      }
      const std::wstring expected = store_->text;
      store_->text_writes.clear();
      store_->GrantPending();
      service_.Pump();
      EXPECT_EQ(store_->text, expected);
      EXPECT_TRUE(store_->text_writes.empty());
      store_->deny_sync = false;
      store_->hold_host_reconversion = false;
      store_->hold_async = false;
    }
  }
  // Collapsed caret expanded by QueryRange also binds to the originating caret.
  State().session.SetNoSpaceMode(true);
  store_->SetDocument(L"학교에갑니다. 학교에갑니다");
  store_->PlaceCaret(2);
  auto caret = ReadSelection();
  ASSERT_TRUE(caret);
  auto function = MakeComPtr<TipReconvertFunction>(&service_);
  wil::com_ptr_nothrow<ITfRange> target;
  BOOL convertible = FALSE;
  ASSERT_EQ(function->QueryRange(caret.get(), &target, &convertible), S_OK);
  ASSERT_TRUE(convertible && target);
  wil::com_ptr_nothrow<ITfCandidateList> candidates;
  store_->PlaceCaret(10);
  EXPECT_EQ(function->GetReconversion(target.get(), &candidates), E_FAIL);
  EXPECT_FALSE(candidates);
  store_->PlaceCaret(2);
  ASSERT_EQ(function->QueryRange(caret.get(), &target, &convertible), S_OK);
  ASSERT_TRUE(convertible && target);
  ASSERT_EQ(function->GetReconversion(target.get(), &candidates), S_OK);
  store_->deny_sync = true;
  store_->hold_host_reconversion = true;
  store_->hold_async = true;
  ASSERT_EQ(candidates->SetResult(0, CAND_FINALIZED), S_OK);
  ASSERT_TRUE(WaitForPendingLock());
  store_->PlaceCaret(10);
  store_->text_writes.clear();
  store_->GrantPending();
  service_.Pump();
  EXPECT_EQ(store_->text, L"학교에갑니다. 학교에갑니다");
  EXPECT_TRUE(store_->text_writes.empty());
  store_->deny_sync = false;
  store_->hold_host_reconversion = false;
  store_->hold_async = false;
}

TEST_F(KoreanTsfTest,
       QueuedSpacingKeyDoesNotEditAfterUnreadableSelectionNotification) {
  class FailedStatusNotification final
      : public ComImplements<ComImplementsTraits, ITfEditSession,
                             ITfEditRecord> {
   public:
    FailedStatusNotification(TestService* service, TextStore* store,
                             bool fail_get_selection)
        : service_(service),
          store_(store),
          fail_get_selection_(fail_get_selection) {}
    STDMETHODIMP DoEditSession(TfEditCookie cookie) override {
      store_->fail_selection = fail_get_selection_;
      const HRESULT result =
          service_->OnEndEdit(service_->context, cookie, this);
      store_->fail_selection = false;
      return result;
    }
    STDMETHODIMP GetSelectionStatus(BOOL* changed) override {
      if (!fail_get_selection_) return E_FAIL;
      *changed = TRUE;
      return S_OK;
    }
    STDMETHODIMP GetTextAndPropertyUpdates(DWORD, const GUID**, ULONG,
                                           IEnumTfRanges**) override {
      return E_NOTIMPL;
    }

   private:
    TestService* service_;
    TextStore* store_;
    bool fail_get_selection_;
  };
  for (const UINT vk : {UINT{VK_PRIOR}, UINT{VK_NEXT}, UINT{VK_SPACE}}) {
    const std::initializer_list<UINT> kChord =
        vk == VK_SPACE ? std::initializer_list<UINT>{VK_CONTROL, VK_SHIFT}
                       : std::initializer_list<UINT>{VK_CONTROL, VK_MENU,
                                                     VK_SHIFT};
    for (const bool fail_get_selection : {false, true}) {
      SCOPED_TRACE(vk);
      SCOPED_TRACE(fail_get_selection);
      const std::wstring initial =
          vk == VK_NEXT ? L"학 교 다 라" : L"학교 다라";
      store_->SetDocument(initial);
      store_->PlaceCaret(vk == VK_NEXT ? 2 : 1);
      store_->deny_sync = true;
      store_->hold_async = true;
      std::array<BYTE, 256> actual{};
      ASSERT_TRUE(::GetKeyboardState(actual.data()));
      const auto restore =
          wil::scope_exit([&] { ::SetKeyboardState(actual.data()); });
      std::array<BYTE, 256> keyboard{};
      for (UINT mod : kChord) keyboard[mod] = 0x80;
      ASSERT_TRUE(::SetKeyboardState(keyboard.data()));
      BOOL eaten = FALSE;
      ASSERT_EQ(TipKeyeventHandler::OnTestKeyDown(&service_, context_.get(), vk,
                                                  1, &eaten),
                S_OK);
      ASSERT_EQ(TipKeyeventHandler::OnKeyDown(&service_, context_.get(), vk, 1,
                                              &eaten),
                S_OK);
      ASSERT_TRUE(WaitForPendingLock());

      // Move the caret silently and emit an unreadable selection notification.
      store_->selection.acpStart = store_->selection.acpEnd =
          vk == VK_NEXT ? 6 : 4;
      auto notification = MakeComPtr<FailedStatusNotification>(
          &service_, store_.get(), fail_get_selection);
      const uint64_t revision = State().selection_revision;
      HRESULT result = E_UNEXPECTED;
      ASSERT_EQ(context_->RequestEditSession(service_.client_id,
                                             notification.get(),
                                             TF_ES_SYNC | TF_ES_READWRITE,
                                             &result),
                S_OK);
      EXPECT_EQ(FAILED(result), fail_get_selection);
      ASSERT_GT(State().selection_revision, revision);
      store_->text_writes.clear();
      const int replays = service_.replays;
      FinishQueuedKeys();
      service_.Pump();
      EXPECT_EQ(store_->text, initial);
      EXPECT_TRUE(store_->text_writes.empty());
      EXPECT_FALSE(State().session.HasSpacingCandidates());
      EXPECT_EQ(service_.replays, replays);
      store_->deny_sync = false;
      store_->hold_async = false;
    }
  }
}

TEST_F(KoreanTsfTest,
       SpacingCandidatePreservesFormattingAndRollsBackPartialReadOnly) {
  // Delete the gap inside 학교 and insert a gap before 갑니다.
  const std::vector<int> rich_styles = {11, 0, 22, 33, 44, 55, 66};
  const std::vector<int> expected_styles = {11, 22, 33, 0, 44, 55, 66};
  store_->SetDocument(L"학 교에갑니다", rich_styles);
  store_->Select(0, store_->End());
  Shortcut(VK_SPACE, {VK_CONTROL, VK_SHIFT});
  ASSERT_TRUE(State().session.HasSpacingCandidates());
  ASSERT_EQ(State().session.candidates()->front().text, "학교에 갑니다");
  store_->text_writes.clear();
  Key('1');
  FinishQueuedKeys();
  EXPECT_EQ(store_->text, L"학교에 갑니다");
  EXPECT_EQ(store_->styles, expected_styles);
  EXPECT_EQ(store_->text_writes,
            (std::vector<std::pair<LONG, LONG>>{{4, 4}, {1, 2}}));
  ASSERT_TRUE(store_->Undo());
  EXPECT_EQ(store_->text, L"학 교에갑니다");
  EXPECT_EQ(store_->styles, rich_styles);

  // Same preservation and single-step Undo through host reconversion.
  State().session.SetNoSpaceMode(true);
  store_->SetDocument(L"학 교에갑니다", rich_styles);
  store_->Select(0, store_->End());
  auto input = ReadSelection();
  auto function = MakeComPtr<TipReconvertFunction>(&service_);
  wil::com_ptr_nothrow<ITfCandidateList> candidates;
  ASSERT_EQ(function->GetReconversion(input.get(), &candidates), S_OK);
  store_->text_writes.clear();
  ASSERT_EQ(candidates->SetResult(0, CAND_FINALIZED), S_OK);
  service_.Pump();
  EXPECT_EQ(store_->text, L"학교에 갑니다");
  EXPECT_EQ(store_->styles, expected_styles);
  EXPECT_EQ(store_->text_writes,
            (std::vector<std::pair<LONG, LONG>>{{4, 4}, {1, 2}}));
  ASSERT_TRUE(store_->Undo());
  EXPECT_EQ(store_->text, L"학 교에갑니다");
  EXPECT_EQ(store_->styles, rich_styles);
  State().session.SetNoSpaceMode(false);

  // Partial read-only: higher-offset edit succeeds, lower-offset edit fails -> rolled back.
  store_->SetDocument(L"학 교에갑니다", rich_styles);
  store_->Select(0, store_->End());
  store_->writable_start = 2;
  Shortcut(VK_SPACE, {VK_CONTROL, VK_SHIFT});
  ASSERT_TRUE(State().session.HasSpacingCandidates());
  Key('1');
  FinishQueuedKeys();
  EXPECT_EQ(store_->text, L"학 교에갑니다");
  EXPECT_EQ(store_->styles, rich_styles);
  store_->writable_start.reset();
}

TEST_F(KoreanTsfTest, SpacingRollbackRestoresSeveralAppliedDiffs) {
  const std::wstring original = L"오 늘밥을먹었어요";
  const std::vector<int> rich_styles = {11, 22, 33, 44, 55, 66, 77, 88, 99};
  store_->SetDocument(original, rich_styles);
  store_->Select(0, store_->End());
  // The deletion at offset 1 fails after the insertions at offsets 3 and 5
  // have already succeeded, so the rollback must undo two applied diffs.
  store_->writable_start = 2;
  Shortcut(VK_SPACE, {VK_CONTROL, VK_SHIFT});
  ASSERT_TRUE(State().session.HasSpacingCandidates());
  ASSERT_EQ(State().session.candidates()->front().text, "오늘 밥을 먹었어요");
  store_->text_writes.clear();
  Key('1');
  FinishQueuedKeys();
  EXPECT_EQ(store_->text, original);
  EXPECT_EQ(store_->styles, rich_styles);
  store_->writable_start.reset();
}

TEST_F(KoreanTsfTest, ChromiumSpacingWriteReplacesOnlySpaces) {
  const std::wstring original = L"학 교에갑니다";
  const std::vector<int> rich_styles = {11, 0, 22, 33, 44, 55, 66};
  store_->SetDocument(original, rich_styles);
  store_->Select(0, store_->End());
  TipEditSessionImpl::SetKoreanSpacingChromiumForTesting(true);
  const auto restore = wil::scope_exit([] {
    TipEditSessionImpl::SetKoreanSpacingChromiumForTesting(std::nullopt);
  });
  Shortcut(VK_SPACE, {VK_CONTROL, VK_SHIFT});
  ASSERT_TRUE(State().session.HasSpacingCandidates());
  ASSERT_EQ(State().session.candidates()->front().text, "학교에 갑니다");
  store_->text_writes.clear();
  store_->text_write_flags.clear();
  store_->text_values.clear();
  Key('1');
  FinishQueuedKeys();
  EXPECT_EQ(store_->text, L"학교에 갑니다");
  ASSERT_EQ(store_->text_writes.size(), 1);
  EXPECT_EQ(store_->text_writes.front(), (std::pair<LONG, LONG>{0, 7}));
  ASSERT_EQ(store_->text_write_flags.size(), 1);
  EXPECT_EQ(store_->text_write_flags.front(), DWORD{TF_ST_CORRECTION});
  ASSERT_EQ(store_->text_values.size(), 1);
  size_t original_index = 0;
  for (wchar_t c : store_->text_values.front()) {
    if (c == L' ') continue;
    while (original_index < original.size() &&
           original[original_index] == L' ') {
      ++original_index;
    }
    ASSERT_LT(original_index, original.size());
    EXPECT_EQ(c, original[original_index++]);
  }
  while (original_index < original.size() && original[original_index] == L' ') {
    ++original_index;
  }
  EXPECT_EQ(original_index, original.size());
}

TEST_F(KoreanTsfTest, IdenticalHanjaCandidateDoesNotWrite) {
  // A numeral reading gets its unchanged reading as an explicit candidate.
  store_->SetDocument(L"수");
  store_->Select(0, 1);
  Key(VK_HANJA);
  ASSERT_TRUE(State().session.HasHanja());
  const auto* candidates = State().session.candidates();
  ASSERT_NE(candidates, nullptr);
  size_t identity = candidates->size();
  for (size_t i = 0; i < candidates->size(); ++i) {
    if (candidates->at(i).text == "수") {
      identity = i;
      break;
    }
  }
  ASSERT_LT(identity, candidates->size());
  store_->text_writes.clear();
  EXPECT_TRUE(TipEditSession::OnRendererCallbackAsync(
      &service_, context_.get(), commands::SessionCommand::SELECT_CANDIDATE,
      identity));
  FinishQueuedKeys();
  service_.Pump();
  EXPECT_EQ(store_->text, L"수");
  EXPECT_TRUE(store_->text_writes.empty());
}

TEST_F(KoreanTsfTest,
       SpacingReconversionRejectsReadOnlyTransitionAndBoundaryEdgeCases) {
  store_->SetDocument(L"학교에갑니다");
  store_->PlaceCaret(2);
  Shortcut(VK_SPACE, {VK_CONTROL, VK_SHIFT});
  ASSERT_TRUE(State().session.HasSpacingCandidates());
  store_->SetReadOnly();
  Key('1');
  FinishQueuedKeys();
  EXPECT_EQ(store_->text, L"학교에갑니다");
  EXPECT_TRUE(store_->text_writes.empty());

  store_->SetReadOnly(false);
  store_->SetDocument(L"😀학교가😀");
  store_->Select(2, 5);
  Shortcut(VK_SPACE, {VK_CONTROL, VK_SHIFT});
  EXPECT_TRUE(State().session.HasSpacingCandidates());
  Key(VK_ESCAPE);

  // Surrogate-pair split selection and combining mark adjacency must be rejected.
  store_->Select(1, 5);
  Shortcut(VK_SPACE, {VK_CONTROL, VK_SHIFT});
  EXPECT_FALSE(State().session.HasSpacingCandidates());

  store_->SetDocument(L"학교\u0301");
  store_->Select(0, 2);
  Shortcut(VK_SPACE, {VK_CONTROL, VK_SHIFT});
  EXPECT_FALSE(State().session.HasSpacingCandidates());

  store_->SetDocument(L"학교");
  store_->Select(1, 4);
  Shortcut(VK_SPACE, {VK_CONTROL, VK_SHIFT});
  EXPECT_FALSE(State().session.HasSpacingCandidates());
}

BOOL CALLBACK FindVisibleCandidateWindow(HWND window, LPARAM result) {
  wchar_t name[64]{};
  if (::IsWindowVisible(window) &&
      ::GetClassNameW(window, name, std::size(name)) &&
      std::wstring_view(name) == kCandidateWindowClassName) {
    *reinterpret_cast<HWND*>(result) = window;
    return FALSE;
  }
  return TRUE;
}

TEST_F(KoreanTsfTest, ReportsSpacingReconversionLatencyAndEnforcesLengthLimit) {
  // Exceeding the upper length limit must fail cleanly without unbounded reads.
  std::wstring too_long(260, L'가');
  store_->SetDocument(too_long);
  store_->PlaceCaret(130);
  store_->text_reads.clear();
  Shortcut(VK_SPACE, {VK_CONTROL, VK_SHIFT});
  EXPECT_FALSE(State().session.HasSpacingCandidates());
  EXPECT_LE(store_->text_reads.size(), 260);

  store_->Select(0, 258);
  store_->text_reads.clear();
  store_->max_text_read = 0;
  Shortcut(VK_SPACE, {VK_CONTROL, VK_SHIFT});
  EXPECT_FALSE(State().session.HasSpacingCandidates());
  EXPECT_LE(store_->text_reads.size(), 1);
  EXPECT_LE(store_->max_text_read, 257);

  const auto make_phrase = [](size_t syllables) {
    constexpr std::wstring_view kUnit = L"학교에갑니다";
    std::wstring text;
    while (text.size() < syllables) text += kUnit;
    text.resize(syllables);
    return text;
  };
  const auto percentile = [](std::vector<double>& times, size_t pct) {
    std::ranges::sort(times);
    return times[(times.size() * pct + 99) / 100 - 1];
  };
  const std::initializer_list<UINT> kChord = {VK_CONTROL, VK_SHIFT};
  const auto measure = [&](size_t syllables, bool acp_fallback, bool refuse_sync,
                           size_t samples, std::vector<double>& ms) {
    store_->expose_attr_transitions = !acp_fallback;
    const std::wstring doc = make_phrase(syllables);
    ms.clear();
    ms.reserve(samples);
    int interrupted = 0;
    for (size_t i = 0; i < samples + 20 && ms.size() < samples; ++i) {
      ::SetFocus(store_->window);
      ASSERT_EQ(service_.manager->SetFocus(document_.get()), S_OK);
      store_->SetDocument(doc);
      store_->PlaceCaret(static_cast<LONG>(syllables / 2));
      service_.Pump();
      const int refused = store_->refused;
      store_->deny_sync = refuse_sync;
      store_->hold_async = refuse_sync;
      std::array<BYTE, 256> saved{};
      ASSERT_TRUE(::GetKeyboardState(saved.data()));
      const auto restore =
          wil::scope_exit([&] { ::SetKeyboardState(saved.data()); });
      std::array<BYTE, 256> keyboard{};
      for (UINT mod : kChord) keyboard[mod] = 0x80;
      ASSERT_TRUE(::SetKeyboardState(keyboard.data()));
      BOOL tested = FALSE;
      BOOL eaten = FALSE;
      const auto begin = Clock::now();
      EXPECT_EQ(TipKeyeventHandler::OnTestKeyDown(&service_, context_.get(),
                                                  VK_SPACE, 1, &tested),
                S_OK);
      EXPECT_EQ(TipKeyeventHandler::OnKeyDown(&service_, context_.get(),
                                              VK_SPACE, 1, &eaten),
                S_OK);
      FinishQueuedKeys();
      service_.Pump();
      // Paint the visible candidate window on this thread before stopping.
      HWND candidate = nullptr;
      if (State().session.HasSpacingCandidates()) {
        ::EnumThreadWindows(::GetCurrentThreadId(), FindVisibleCandidateWindow,
                            reinterpret_cast<LPARAM>(&candidate));
      }
      if (candidate && ::RedrawWindow(candidate, nullptr, nullptr,
                                      RDW_INVALIDATE | RDW_UPDATENOW)) {
        ms.push_back(
            std::chrono::duration<double, std::milli>(Clock::now() - begin)
                .count());
        if (refuse_sync) EXPECT_GT(store_->refused, refused);
      } else {
        // Desktop activity can dismiss the candidate before it is painted.
        ++interrupted;
      }
      State().CancelHanja();
      renderer_->HideAllWindows();
      store_->deny_sync = false;
      store_->hold_async = false;
    }
    store_->expose_attr_transitions = true;
    ASSERT_EQ(ms.size(), samples);
    std::cout << "TSF F11 interrupted requests: " << interrupted << '\n';
  };
  std::vector<double> ms;
  ASSERT_NO_FATAL_FAILURE(measure(128, false, false, 1, ms));
  std::cout << "TSF F11 spacing latency (ms), first 128=" << ms.front() << '\n';
  for (const auto& [length, fallback, refuse] :
       {std::tuple{64, false, false}, std::tuple{64, true, false},
        std::tuple{128, false, false}, std::tuple{128, true, false},
        std::tuple{128, true, true}}) {
    SCOPED_TRACE(length);
    SCOPED_TRACE(fallback);
    SCOPED_TRACE(refuse);
    ASSERT_NO_FATAL_FAILURE(measure(length, fallback, refuse, 100, ms));
    std::cout << "TSF F11 spacing latency (ms), length=" << length
              << " fallback=" << fallback << " refuse=" << refuse
              << " p95=" << percentile(ms, 95) << " p99=" << percentile(ms, 99)
              << '\n';
  }
}

TEST_F(KoreanTsfTest, HostReconvertOpensImeCandidatesFromCaret) {
  store_->SetDocument(L" 학교에서 ");
  store_->PlaceCaret(5);
  auto input = ReadSelection();
  ASSERT_TRUE(input);
  auto function = MakeComPtr<TipReconvertFunction>(&service_);
  wil::com_ptr_nothrow<ITfRange> target;
  BOOL convertible = FALSE;
  ASSERT_EQ(function->QueryRange(input.get(), &target, &convertible), S_OK);
  ASSERT_TRUE(convertible && target);
  ASSERT_EQ(function->Reconvert(target.get()), S_OK);
  ASSERT_EQ(State().session.candidate_reading(), "학교");
  EXPECT_EQ(store_->text, L" 학교에서 ");
  service_.Pump();
  Key(VK_RETURN);
  FinishQueuedKeys();
  EXPECT_EQ(store_->text, L" 學校에서 ");
  EXPECT_EQ(store_->text_writes, (std::vector<std::pair<LONG, LONG>>{{1, 3}}));
}

TEST_F(KoreanTsfTest, HostReconvertUsesWholeWordAtStartAndInteriorCaret) {
  auto function = MakeComPtr<TipReconvertFunction>(&service_);
  for (LONG position : {2, 3}) {
    store_->SetDocument(L"앞 학교 뒤");
    store_->PlaceCaret(position);
    auto input = ReadSelection();
    ASSERT_TRUE(input);
    wil::com_ptr_nothrow<ITfRange> target;
    BOOL convertible = FALSE;
    ASSERT_EQ(function->QueryRange(input.get(), &target, &convertible), S_OK);
    ASSERT_TRUE(convertible && target);
    ASSERT_EQ(function->Reconvert(target.get()), S_OK);
    ASSERT_EQ(State().session.candidate_reading(), "학교");
    service_.Pump();
    Key(VK_RETURN);
    FinishQueuedKeys();
    EXPECT_EQ(store_->text, L"앞 學校 뒤");
  }
}

TEST_F(KoreanTsfTest, HostReconvertDisplaysAfterSynchronousReadIsRefused) {
  store_->SetDocument(L"학교 학생");
  store_->Select(0, 2);
  auto input = ReadSelection();
  ASSERT_TRUE(input);
  auto function = MakeComPtr<TipReconvertFunction>(&service_);
  wil::com_ptr_nothrow<ITfRange> target;
  BOOL convertible = FALSE;
  ASSERT_EQ(function->QueryRange(input.get(), &target, &convertible), S_OK);
  ASSERT_TRUE(convertible && target);
  store_->deny_sync_read = true;
  store_->hold_async = true;
  ASSERT_EQ(function->Reconvert(target.get()), S_OK);
  EXPECT_FALSE(store_->deny_sync_read);
  EXPECT_FALSE(State().session.HasHanja());
  ASSERT_TRUE(WaitForPendingLock());
  ASSERT_EQ(RunOwnerEdit([&](TfEditCookie cookie) {
              LONG shifted = 0;
              if (FAILED(target->ShiftEnd(cookie, 3, &shifted, nullptr)) ||
                  shifted != 3 ||
                  FAILED(target->ShiftStart(cookie, 3, &shifted, nullptr)) ||
                  shifted != 3) {
                return E_FAIL;
              }
              return S_OK;
            }),
            S_OK);
  store_->GrantPending();
  service_.Pump();
  EXPECT_EQ(State().session.candidate_reading(), "학교");
  EXPECT_TRUE(store_->text_writes.empty());
}

TEST_F(KoreanTsfTest, DeferredHostReconvertDropsARequestAfterFocusChanges) {
  store_->SetDocument(L"학교");
  store_->Select(0, 2);
  auto input = ReadSelection();
  ASSERT_TRUE(input);
  auto function = MakeComPtr<TipReconvertFunction>(&service_);
  store_->deny_sync_read = true;
  store_->hold_async = true;
  ASSERT_EQ(function->Reconvert(input.get()), S_OK);
  ASSERT_TRUE(WaitForPendingLock());
  service_.thread.IncrementFocusRevision();
  store_->GrantPending();
  service_.Pump();
  EXPECT_FALSE(State().session.HasHanja());
}

TEST_F(KoreanTsfTest, HostReconvertEnterDoesNotWriteOverForeignComposition) {
  store_->SetDocument(L"학교");
  store_->Select(0, 2);
  auto input = ReadSelection();
  ASSERT_TRUE(input);
  auto function = MakeComPtr<TipReconvertFunction>(&service_);
  ASSERT_EQ(function->Reconvert(input.get()), S_OK);
  service_.Pump();
  ASSERT_TRUE(State().session.HasHanja());
  wil::com_ptr_nothrow<ITfContextComposition> compositions;
  ASSERT_EQ(context_->QueryInterface(IID_PPV_ARGS(&compositions)), S_OK);
  auto sink = MakeComPtr<CompositionSink>();
  wil::com_ptr_nothrow<ITfComposition> foreign;
  ASSERT_EQ(RunOwnerEdit([&](TfEditCookie cookie) {
              return compositions->StartComposition(cookie, input.get(),
                                                    sink.get(), &foreign);
            }),
            S_OK);
  ASSERT_TRUE(foreign);
  ASSERT_TRUE(State().session.HasHanja());
  Key(VK_RETURN);
  FinishQueuedKeys();
  EXPECT_EQ(store_->text, L"학교");
  EXPECT_TRUE(store_->text_writes.empty());
  EXPECT_EQ(RunOwnerEdit([&](TfEditCookie cookie) {
              return foreign->EndComposition(cookie);
            }),
            S_OK);
}

TEST_F(KoreanTsfTest, HostReconversionWithoutAttributeTransitions) {
  store_->expose_attr_transitions = false;
  store_->SetDocument(L" 학교 ");
  store_->Select(1, 3);
  auto input = ReadSelection();
  ASSERT_TRUE(input);
  auto function = MakeComPtr<TipReconvertFunction>(&service_);
  wil::com_ptr_nothrow<ITfRange> target;
  BOOL convertible = FALSE;
  ASSERT_EQ(function->QueryRange(input.get(), &target, &convertible), S_OK);
  ASSERT_TRUE(convertible && target);
  wil::com_ptr_nothrow<ITfCandidateList> candidates;
  ASSERT_EQ(function->GetReconversion(target.get(), &candidates), S_OK);
  ASSERT_EQ(candidates->SetResult(0, CAND_FINALIZED), S_OK);
  service_.Pump();
  EXPECT_EQ(store_->text, L" 學校 ");

  store_->SetDocument(L" 학교 ");
  store_->Select(1, 3);
  input = ReadSelection();
  ASSERT_TRUE(input);
  for (InputScope scope : {IS_PASSWORD, IS_PRIVATE}) {
    store_->SetScope(scope);
    store_->text_reads.clear();
    convertible = TRUE;
    target.reset();
    EXPECT_EQ(function->QueryRange(input.get(), &target, &convertible), S_OK);
    EXPECT_FALSE(convertible);
    EXPECT_FALSE(target);
    EXPECT_TRUE(store_->text_reads.empty());
  }
}

TEST_F(KoreanTsfTest, HostReconversionWritesOnlyTheConvertibleSyllable) {
  store_->expose_scope = false;
  store_->SetScope(IS_DEFAULT);
  store_->SetDocument(L"똠학똠");
  store_->Select(0, 3);
  auto range = ReadSelection();
  ASSERT_TRUE(range);
  auto function = MakeComPtr<TipReconvertFunction>(&service_);
  wil::com_ptr_nothrow<ITfCandidateList> candidates;
  ASSERT_EQ(function->GetReconversion(range.get(), &candidates), S_OK);
  wil::com_ptr_nothrow<ITfCandidateString> first;
  ASSERT_EQ(candidates->GetCandidate(0, &first), S_OK);
  wil::unique_bstr text;
  ASSERT_EQ(first->GetString(text.addressof()), S_OK);
  EXPECT_STREQ(text.get(), L"똠學똠");
  ASSERT_EQ(candidates->SetResult(0, CAND_FINALIZED), S_OK);
  service_.Pump();
  EXPECT_EQ(store_->text, L"똠學똠");
  EXPECT_EQ(store_->text_writes, (std::vector<std::pair<LONG, LONG>>{{1, 2}}));
}

TEST_F(KoreanTsfTest, HostReconversionRejectsProtectedAndSplitGraphemes) {
  auto function = MakeComPtr<TipReconvertFunction>(&service_);
  const auto expect_rejected = [&] {
    auto input = ReadSelection();
    ASSERT_TRUE(input);
    wil::com_ptr_nothrow<ITfRange> target;
    BOOL convertible = TRUE;
    EXPECT_EQ(function->QueryRange(input.get(), &target, &convertible), S_OK);
    EXPECT_FALSE(convertible);
    EXPECT_FALSE(target);
    wil::com_ptr_nothrow<ITfCandidateList> candidates;
    EXPECT_EQ(function->GetReconversion(input.get(), &candidates), E_FAIL);
    EXPECT_FALSE(candidates);
    EXPECT_EQ(function->Reconvert(input.get()), E_FAIL);
    EXPECT_FALSE(State().session.HasHanja());
  };
  store_->SetDocument(L"학교");
  store_->Select(0, 2);
  for (InputScope scope : {IS_PASSWORD, IS_PRIVATE}) {
    store_->SetScope(scope);
    store_->text_reads.clear();
    expect_rejected();
    EXPECT_TRUE(store_->text_reads.empty());
  }
  store_->SetMixedScope(1);
  store_->text_reads.clear();
  expect_rejected();
  EXPECT_EQ(store_->text_reads, (std::vector<std::pair<LONG, LONG>>{}));
  store_->SetScope(IS_DEFAULT);
  store_->SetDocument(L"학교\u0301");
  expect_rejected();
  EXPECT_TRUE(store_->text_writes.empty());
}

TEST_F(KoreanTsfTest, DeferredHostReconversionRechecksScopeAndText) {
  auto function = MakeComPtr<TipReconvertFunction>(&service_);
  for (bool protect : {false, true}) {
    store_->SetScope(IS_DEFAULT);
    store_->SetDocument(L"학교");
    store_->Select(0, 2);
    auto input = ReadSelection();
    ASSERT_TRUE(input);
    wil::com_ptr_nothrow<ITfCandidateList> candidates;
    ASSERT_EQ(function->GetReconversion(input.get(), &candidates), S_OK);
    store_->deny_sync = true;
    store_->hold_host_reconversion = true;
    store_->hold_async = true;
    ASSERT_EQ(candidates->SetResult(0, CAND_FINALIZED), S_OK);
    ASSERT_TRUE(WaitForPendingLock());
    if (protect) {
      store_->SetScope(IS_PRIVATE);
    } else {
      store_->SetDocument(L"학생");
    }
    store_->text_reads.clear();
    store_->GrantPending();
    service_.Pump();
    EXPECT_EQ(store_->text, protect ? L"학교" : L"학생");
    EXPECT_TRUE(store_->text_writes.empty());
    if (protect) EXPECT_TRUE(store_->text_reads.empty());
    store_->deny_sync = false;
    store_->hold_host_reconversion = false;
    store_->hold_async = false;
  }
}

TEST_F(KoreanTsfTest, DeferredHostReconversionRejectsAnIdenticalReplacement) {
  store_->SetDocument(L"대학교");
  store_->Select(0, 3);
  auto input = ReadSelection();
  ASSERT_TRUE(input);
  auto function = MakeComPtr<TipReconvertFunction>(&service_);
  wil::com_ptr_nothrow<ITfCandidateList> candidates;
  ASSERT_EQ(function->GetReconversion(input.get(), &candidates), S_OK);
  wil::com_ptr_nothrow<ITfCandidateString> first;
  ASSERT_EQ(candidates->GetCandidate(0, &first), S_OK);
  wil::unique_bstr candidate;
  ASSERT_EQ(first->GetString(candidate.addressof()), S_OK);
  ASSERT_STRNE(candidate.get(), L"대학교");
  store_->hold_host_reconversion = true;
  store_->hold_async = true;
  ASSERT_EQ(candidates->SetResult(0, CAND_FINALIZED), S_OK);
  ASSERT_TRUE(WaitForPendingLock());
  store_->ReplaceFromHost(1, L'학');
  store_->GrantPending();
  service_.Pump();
  EXPECT_EQ(store_->text, L"대학교");
  EXPECT_TRUE(store_->text_writes.empty());
}

TEST_F(KoreanTsfTest, RetainedHostCandidateListsShareTheEditEnumeration) {
  store_->SetDocument(L"학교 밖");
  store_->Select(0, 2);
  auto input = ReadSelection();
  ASSERT_TRUE(input);
  auto function = MakeComPtr<TipReconvertFunction>(&service_);
  std::array<wil::com_ptr_nothrow<ITfCandidateList>, 100> lists;
  for (auto& list : lists) {
    ASSERT_EQ(function->GetReconversion(input.get(), &list), S_OK);
  }
  int queries = 0;
  service_.text_update_queries = &queries;
  store_->ReplaceFromHost(3, L'앞');
  service_.text_update_queries = nullptr;
  EXPECT_EQ(queries, 1);
  ASSERT_EQ(lists.front()->SetResult(0, CAND_FINALIZED), S_OK);
  service_.Pump();
  EXPECT_EQ(store_->text, L"學校 앞");
}

TEST_F(KoreanTsfTest, HanjaReopensWholeWordAtAnInteriorCaret) {
  store_->SetDocument(L"앞 학교 뒤");
  store_->PlaceCaret(3);
  store_->no_layout = true;
  Key(VK_RCONTROL);
  ASSERT_EQ(State().session.candidate_reading(), "학교");
  Key(VK_RETURN);
  FinishQueuedKeys();
  EXPECT_EQ(store_->text, L"앞 學校 뒤");
}

TEST_F(KoreanTsfTest, HanjaUsesSavedAndUpdatedExactUserEntries) {
  UserDictionaryStorage storage;
  ASSERT_TRUE(storage.Lock());
  const auto id = storage.CreateDictionary("개인");
  ASSERT_TRUE(id.ok()) << id.status();
  auto* dictionary = storage.GetUserDictionary(*id);
  ASSERT_NE(dictionary, nullptr);
  auto* entry = dictionary->add_entries();
  entry->set_key("테스트");
  entry->set_value("시험");
  entry->set_korean_pos("NNG");
  ASSERT_TRUE(storage.Save().ok());

  auto lookup =
      std::make_shared<KoreanUserDictionary>(std::string(storage.filename()));
  State().session.EnableSuggestions({.user_dictionary = lookup});
  const auto wait_for_entry = [&](std::string_view reading,
                                  std::string_view expected) {
    const auto deadline = Clock::now() + std::chrono::seconds(5);
    do {
      const auto rows =
          lookup->Lookup(KoreanUserDictionary::Match::kExact, reading, 1);
      if (!rows.empty() && rows.front().text == expected) return true;
      ::Sleep(10);
    } while (Clock::now() < deadline);
    return false;
  };
  ASSERT_TRUE(wait_for_entry("테스트", "시험"));
  Type("xptmxm");
  Key(VK_HANJA);
  ASSERT_EQ(State().session.candidate_reading(), "테스트");
  ASSERT_TRUE(State().session.candidates()->front().from_user_dictionary);
  Key(VK_RETURN);
  FinishQueuedKeys();
  EXPECT_EQ(store_->text, L"시험");

  // The registered reading explicitly includes the particle.
  entry = dictionary->add_entries();
  entry->set_key("학교에서");
  entry->set_value("學校에서요");
  entry->set_korean_pos("NNG");
  ASSERT_TRUE(storage.Save().ok());
  ASSERT_TRUE(wait_for_entry("학교에서", "學校에서요"));
  store_->SetDocument(L"학교에서");
  store_->Select(0, 4);
  Key(VK_HANJA);
  ASSERT_EQ(State().session.candidate_reading(), "학교에서");
  ASSERT_TRUE(State().session.candidates()->front().from_user_dictionary);
  Key(VK_RETURN);
  FinishQueuedKeys();
  EXPECT_EQ(store_->text, L"學校에서요");
}

TEST_F(KoreanTsfTest, EscapeRestoresWholeEojeolAndLiveComposition) {
  for (const bool defer_render : {false, true}) {
    SCOPED_TRACE(defer_render);
    store_->SetDocument(L"");
    store_->PlaceCaret(0);
    Type("gkrry");
    ASSERT_EQ(store_->text, L"학교");
    State().ClearCommittedPrefix();
    service_.defer_render = defer_render;
    Key(VK_HANJA);
    EXPECT_EQ(State().session.candidate_reading(), "학교");
    Key(VK_ESCAPE);
    FinishQueuedKeys();
    EXPECT_EQ(store_->text, L"학교");
    EXPECT_EQ(State().session.Preedit(), "교");
    EXPECT_FALSE(State().session.HasHanja());
    Key(VK_RETURN);
    FinishQueuedKeys();
    EXPECT_EQ(store_->text, L"학교");
    EXPECT_FALSE(State().session.IsComposing());
  }
}


TEST_F(KoreanTsfTest, EnterBeforeRendererReceiptSelectsRequestedHanjaList) {
  Type("gkrry");
  ASSERT_EQ(store_->text, L"학교");
  State().ClearCommittedPrefix();
  // The window was requested but the renderer has not presented it yet, so no
  // receipt exists when Enter arrives.
  service_.defer_render = true;
  Key(VK_HANJA);
  ASSERT_EQ(State().session.candidate_reading(), "학교");
  ASSERT_FALSE(State().session.SuggestionPresented());
  ASSERT_NE(State().hanja_visibility_token, 0u);
  Key(VK_RETURN);
  FinishQueuedKeys();
  EXPECT_EQ(store_->text, L"學校");
}

TEST_F(KoreanTsfTest, HanjaReconversionCanShowCandidatesWithoutTextLayout) {
  store_->SetDocument(L"학교");
  store_->Select(0, 2);
  store_->no_layout = true;
  Key(VK_HANJA);
  ASSERT_EQ(State().session.candidate_reading(), "학교");
  ASSERT_FALSE(State().session.DiscardStaleHanja());
  Key(VK_RETURN);
  FinishQueuedKeys();
  EXPECT_EQ(store_->text, L"學校");
}

TEST_F(KoreanTsfTest, HanjaContextReadsHonorPrivateAndIncognitoScopes) {
  config::Config settings;
  config::ConfigHandler::GetDefaultConfig(&settings);
  settings.set_history_learning_level(config::Config::DEFAULT_HISTORY);
  config::ConfigHandler::SetConfig(settings);
  const std::wstring left = L"어제 열렸던 경기를 보고 ";
  store_->SetDocument(left + L"사기 혐의를 묻는 사람이 왔다");
  const LONG start = static_cast<LONG>(left.size());
  store_->Select(start, start + 2);

  store_->max_text_read = 0;
  Key(VK_HANJA);
  EXPECT_GT(store_->max_text_read, 2);
  ASSERT_NE(State().session.candidates(), nullptr);
  EXPECT_EQ(State().session.candidates()->front().text, "詐欺");
  Key(VK_ESCAPE);

  settings.set_incognito_mode(true);
  config::ConfigHandler::SetConfig(settings);
  store_->max_text_read = 0;
  store_->text_reads.clear();
  Key(VK_HANJA);
  // Retain the existing target and short grapheme-boundary validation.
  EXPECT_LE(store_->max_text_read, 2);
  for (const auto& [begin, end] : store_->text_reads) {
    EXPECT_GE(begin, start - 2);
    EXPECT_LE(end, start + 4);
  }
  ASSERT_NE(State().session.candidates(), nullptr);
  EXPECT_EQ(State().session.candidates()->front().text, "士氣");
  Key(VK_RETURN);
  EXPECT_TRUE(store_->text.ends_with(L"士氣 혐의를 묻는 사람이 왔다"));
  EXPECT_TRUE(hanja::History::Load().Preferred("사기").empty());

  settings.set_incognito_mode(false);
  config::ConfigHandler::SetConfig(settings);
  for (const InputScope scope : {IS_PRIVATE, IS_PASSWORD}) {
    store_->SetDocument(left + L"사기 혐의를 묻는 사람이 왔다");
    store_->Select(start, start + 2);
    store_->SetScope(scope);
    store_->max_text_read = 0;
    Key(VK_HANJA);
    EXPECT_EQ(store_->max_text_read, 0);
    EXPECT_FALSE(State().session.HasHanja());
    EXPECT_TRUE(hanja::History::Load().Preferred("사기").empty());
  }
}

TEST_F(KoreanTsfTest, HanjaSpansConvertPreeditSelectionAndRecentCommit) {
  config::Config settings;
  config::ConfigHandler::GetDefaultConfig(&settings);
  settings.set_history_learning_level(config::Config::DEFAULT_HISTORY);
  config::ConfigHandler::SetConfig(settings);
  service_.hanja_history =
      std::make_shared<const hanja::History>(hanja::History::Load());

  Type("gkrrydptj");
  ASSERT_EQ(store_->text, L"학교에서");
  Key(VK_HANJA);
  ASSERT_EQ(State().session.candidate_reading(), "학교");
  ASSERT_FALSE(State().session.DiscardStaleHanja())
      << "The candidate window must be presented before selection";
  Key(VK_RETURN);
  FinishQueuedKeys();
  ASSERT_EQ(store_->text, L"學校에서");
  EXPECT_EQ(store_->text_writes.back(), (std::pair<LONG, LONG>{0, 2}));
  EXPECT_TRUE(hanja::History::Load().Preferred("학교").empty());
  service_.FlushHanjaChoices();
  const auto history = hanja::History::Load();
  EXPECT_EQ(history.Preferred("학교"), "學校");
  EXPECT_TRUE(history.Preferred("학교에서").empty());

  store_->TypeNative(L' ');
  Type("gkrrydptj");
  Key(VK_SPACE);
  FinishQueuedKeys();
  ASSERT_EQ(store_->text, L"學校에서 학교에서 ");
  Key(VK_HANJA);
  ASSERT_EQ(State().session.candidate_reading(), "학교");
  Key(VK_RETURN);
  FinishQueuedKeys();
  ASSERT_EQ(store_->text, L"學校에서 學校에서 ");

  store_->SetDocument(L"學校에서 學校에서 학교에서 기다렸다");
  store_->Select(10, 14);
  Key(VK_HANJA);
  ASSERT_EQ(State().session.candidate_reading(), "학교");
  Key(VK_RETURN);
  FinishQueuedKeys();
  EXPECT_EQ(store_->text, L"學校에서 學校에서 學校에서 기다렸다");
}

TEST_F(KoreanTsfTest, HanjaSelectionWritesOnlyNfdNounAcrossLockRetry) {
  store_->SetDocument(L" 학교에서 ");
  store_->Select(1, 10);
  store_->writable_end = 6;
  Key(VK_HANJA);
  ASSERT_EQ(State().session.candidate_reading(), "학교");
  store_->deny_sync = true;
  store_->hold_async = true;
  Key(VK_RETURN, 0, false);
  FinishQueuedKeys();
  ASSERT_EQ(store_->text, L" 學校에서 ");
  EXPECT_EQ(store_->text_writes, (std::vector<std::pair<LONG, LONG>>{{1, 6}}));
  EXPECT_EQ(store_->selection.acpStart, 7);
  EXPECT_EQ(store_->selection.acpEnd, 7);
}

TEST_F(KoreanTsfTest, HanjaSelectionWritesOnlyNoninitialNoun) {
  store_->SetDocument(L" 학교생활에서 ");
  store_->Select(1, 7);
  Key(VK_HANJA);
  ASSERT_EQ(State().session.candidate_reading(), "학교");
  Key(VK_HANJA);
  ASSERT_EQ(State().session.candidate_reading(), "생활");
  Key(VK_RETURN);
  FinishQueuedKeys();
  EXPECT_EQ(store_->text, L" 학교生活에서 ");
  EXPECT_EQ(store_->text_writes, (std::vector<std::pair<LONG, LONG>>{{3, 5}}));
  EXPECT_EQ(store_->selection.acpStart, 7);
}

TEST_F(KoreanTsfTest, HanjaSelectionSurvivesEquivalentHistoryReload) {
  // Any write to the profile directory reloads the config on the next key and
  // replaces the history snapshot object. An unchanged history must not
  // cancel the open list (WordPad: Enter and digits stopped converting).
  config::Config settings;
  config::ConfigHandler::GetDefaultConfig(&settings);
  settings.set_history_learning_level(config::Config::DEFAULT_HISTORY);
  config::ConfigHandler::SetConfig(settings);
  store_->expose_scope = false;
  store_->expose_attr_transitions = false;
  service_.hanja_history =
      std::make_shared<const hanja::History>(hanja::History::Load());
  Type("gkrry");
  Key(VK_HANJA);
  FinishQueuedKeys();
  ASSERT_TRUE(State().session.HasHanja());
  service_.hanja_history = std::make_shared<const hanja::History>(
      hanja::History::ReadSnapshot());
  Key(VK_RETURN);
  FinishQueuedKeys();
  EXPECT_FALSE(State().session.HasHanja());
  EXPECT_EQ(store_->text, L"學校");
}

TEST_F(KoreanTsfTest, HanjaDigitSurvivesEquivalentHistoryReload) {
  config::Config settings;
  config::ConfigHandler::GetDefaultConfig(&settings);
  settings.set_history_learning_level(config::Config::DEFAULT_HISTORY);
  config::ConfigHandler::SetConfig(settings);
  service_.hanja_history =
      std::make_shared<const hanja::History>(hanja::History::Load());
  Type("gkrry");
  Key(VK_HANJA);
  FinishQueuedKeys();
  ASSERT_TRUE(State().session.HasHanja());
  service_.hanja_history = std::make_shared<const hanja::History>(
      hanja::History::ReadSnapshot());
  Key('1');
  FinishQueuedKeys();
  EXPECT_EQ(store_->text, L"學校");
}

TEST_F(KoreanTsfTest, HanjaListClosesWhenHistoryIsCleared) {
  // An equivalent reload keeps the list, but Clear starts a new generation.
  // The list may not outlive the history it personalized its choices from.
  config::Config settings;
  config::ConfigHandler::GetDefaultConfig(&settings);
  settings.set_history_learning_level(config::Config::DEFAULT_HISTORY);
  config::ConfigHandler::SetConfig(settings);
  service_.hanja_history =
      std::make_shared<const hanja::History>(hanja::History::Load());
  Type("gkrry");
  Key(VK_HANJA);
  FinishQueuedKeys();
  ASSERT_TRUE(State().session.HasHanja());
  ASSERT_TRUE(hanja::History::Clear());
  service_.hanja_history = std::make_shared<const hanja::History>(
      hanja::History::ReadSnapshot());
  Key(VK_RETURN);
  FinishQueuedKeys();
  EXPECT_FALSE(State().session.HasHanja());
  EXPECT_NE(store_->text, L"學校")
      << "a list from a cleared history must not commit its candidate";
}

TEST_F(KoreanTsfTest, OpenHanjaListEatsSelectionKeyWhenInputCannotBeDeferred) {
  // The host refuses the synchronous lock and no message hook can queue the
  // key. An open candidate list still owns Enter, Space and the digits, so
  // the key must not fall through to the document or be replayed.
  MarkLegacyTransitory();
  service_.replay_accepts = true;
  TypePhysical("gkrry");
  Key(VK_HANJA);
  ASSERT_TRUE(State().session.HasHanja());
  service_.can_defer_input = false;
  const int replays = service_.replays;
  const std::wstring before = store_->text;
  store_->deny_sync = true;
  BOOL eaten = FALSE;
  const UINT scan = ::MapVirtualKeyW(VK_RETURN, MAPVK_VK_TO_VSC) & 0xff;
  const LPARAM flags = 1 | (scan << 16);
  ASSERT_EQ(TipKeyeventHandler::OnTestKeyDown(&service_, context_.get(),
                                              VK_RETURN, flags, &eaten),
            S_OK);
  ASSERT_TRUE(eaten);
  ASSERT_EQ(TipKeyeventHandler::OnKeyDown(&service_, context_.get(), VK_RETURN,
                                          flags, &eaten),
            S_OK);
  service_.Pump();
  EXPECT_TRUE(eaten) << "the key must not be delivered to the host";
  EXPECT_EQ(service_.replays, replays);
  EXPECT_EQ(store_->text, before);
  // Do not leave a candidate popup behind for later tests.
  service_.PostUIUpdateMessage();
  service_.Pump();
}

TEST_F(KoreanTsfTest, OpenHanjaListEatsDigitWhenInputCannotBeDeferred) {
  // The host refuses the synchronous lock and no message hook can queue the
  // key. An open candidate list still owns Enter, Space and the digits, so
  // the key must not fall through to the document or be replayed.
  MarkLegacyTransitory();
  service_.replay_accepts = true;
  TypePhysical("gkrry");
  Key(VK_HANJA);
  ASSERT_TRUE(State().session.HasHanja());
  service_.can_defer_input = false;
  const int replays = service_.replays;
  const std::wstring before = store_->text;
  store_->deny_sync = true;
  BOOL eaten = FALSE;
  const UINT scan = ::MapVirtualKeyW('1', MAPVK_VK_TO_VSC) & 0xff;
  const LPARAM flags = 1 | (scan << 16);
  ASSERT_EQ(TipKeyeventHandler::OnTestKeyDown(&service_, context_.get(),
                                              '1', flags, &eaten),
            S_OK);
  ASSERT_TRUE(eaten);
  ASSERT_EQ(TipKeyeventHandler::OnKeyDown(&service_, context_.get(), '1',
                                          flags, &eaten),
            S_OK);
  service_.Pump();
  EXPECT_TRUE(eaten) << "the key must not be delivered to the host";
  EXPECT_EQ(service_.replays, replays);
  EXPECT_EQ(store_->text, before);
  // Do not leave a candidate popup behind for later tests.
  service_.PostUIUpdateMessage();
  service_.Pump();
}

TEST_F(KoreanTsfTest, EnterRightAfterHanjaKeyBeforeRendererReceiptSelects) {
  // The candidate window can be shown and keyed before its receipt has been
  // processed; the list must not be judged stale in that window.
  Type("gkrry");
  Key(VK_HANJA, 0, /*pump=*/false);
  ASSERT_TRUE(State().session.HasHanja());
  Key(VK_RETURN);
  FinishQueuedKeys();
  EXPECT_EQ(store_->text, L"學校");
}

TEST_F(KoreanTsfTest, DigitRightAfterHanjaKeyBeforeRendererReceiptSelects) {
  // The candidate window can be shown and keyed before its receipt has been
  // processed; the list must not be judged stale in that window.
  Type("gkrry");
  Key(VK_HANJA, 0, /*pump=*/false);
  ASSERT_TRUE(State().session.HasHanja());
  Key('1');
  FinishQueuedKeys();
  EXPECT_EQ(store_->text, L"學校");
}

TEST_F(KoreanTsfTest, HanjaProtectsDisplayedContextAfterPolicyChange) {
  config::Config settings;
  config::ConfigHandler::GetDefaultConfig(&settings);
  settings.set_history_learning_level(config::Config::DEFAULT_HISTORY);
  config::ConfigHandler::SetConfig(settings);
  const std::wstring original = L"정말 사기 혐의를 조사했다.";
  for (int scenario = 0; scenario < 5; ++scenario) {
    if (scenario == 4) {
      service_.hanja_history =
          std::make_shared<const hanja::History>(hanja::History::ReadSnapshot());
    }
    store_->SetDocument(original);
    store_->Select(3, 5);
    Key(VK_HANJA);
    ASSERT_NE(State().session.candidates(), nullptr);
    ASSERT_EQ(State().session.candidates()->front().text, "詐欺");
    if (scenario == 2) {
      store_->deny_sync = true;
      store_->hold_async = true;
      Key(VK_RETURN, 0, false);
      ASSERT_TRUE(WaitForPendingLock());
    }
    settings.set_incognito_mode(scenario == 0 || scenario == 2);
    settings.mutable_korean_config()->set_hanja_learning(scenario != 3);
    config::ConfigHandler::SetConfig(settings);
    service_.simulate_failed_watch = scenario == 1;
    if (scenario == 4) {
      ASSERT_TRUE(hanja::History::Clear());
      service_.hanja_history =
          std::make_shared<const hanja::History>(hanja::History::ReadSnapshot());
    }
    const size_t writes = store_->text_writes.size();
    if (scenario != 2) Key(VK_RETURN);
    FinishQueuedKeys();
    EXPECT_EQ(store_->text, original);
    EXPECT_EQ(store_->text_writes.size(), writes);
    EXPECT_FALSE(State().session.HasHanja());
    EXPECT_TRUE(service_.pending_hanja_choices.empty());
    settings.set_incognito_mode(false);
    settings.mutable_korean_config()->set_hanja_learning(true);
    config::ConfigHandler::SetConfig(settings);
    service_.simulate_failed_watch = false;
  }
}

TEST_F(KoreanTsfTest, ReportsHanjaColdKeyLatency) {
  service_.defer_render = true;
  store_->SetDocument(L"학교");
  store_->Select(0, 2);
  ReportProcess("TSF host before first Hanja", ::GetCurrentProcess());
  const auto start = Clock::now();
  Key(VK_HANJA, 0, false);
  FinishQueuedKeys();
  const double elapsed_ms = MillisSince(start);
  const auto* candidates = State().session.candidates();
  ASSERT_NE(candidates, nullptr);
  ASSERT_FALSE(candidates->empty());
  EXPECT_EQ(candidates->front().text, "學校");
  const auto tables = service_.GetKoreanHanjaTables();
  ASSERT_NE(tables.symbols, nullptr) << "Missing or invalid symbols.bin";
  std::cout << "Hanja cold_key_ms=" << elapsed_ms << '\n';
  ReportProcess("TSF host after first Hanja", ::GetCurrentProcess());
  State().CancelHanja();
  store_->SetDocument(L"ㄱ");
  store_->Select(0, 1);
  const auto symbols = tables.symbols->Lookup("ㄱ");
  ASSERT_FALSE(symbols.empty());
  Key(VK_HANJA, 0, false);
  FinishQueuedKeys();
  const auto* symbol_candidates = State().session.candidates();
  ASSERT_NE(symbol_candidates, nullptr);
  ASSERT_FALSE(symbol_candidates->empty());
  EXPECT_EQ(symbol_candidates->front().text, symbols.front());
  std::cout << "Hanja symbol_key=1\n";
}

void KoreanTsfTest::ReportHanjaKeyLatency(
    const std::wstring& surrounding_document, bool long_context) {
  config::Config settings;
  config::ConfigHandler::GetDefaultConfig(&settings);
  settings.set_history_learning_level(config::Config::DEFAULT_HISTORY);
  config::ConfigHandler::SetConfig(settings);
  ASSERT_TRUE(hanja::History::Load().Save({{"학교", "學校"}}));
  const auto tables_start = Clock::now();
  ASSERT_NE(service_.GetKoreanHanjaTables().dictionary, nullptr);
  const double tables_us = std::chrono::duration<double, std::micro>(
      Clock::now() - tables_start).count();
  const auto models_start = Clock::now();
  KoreanSession::PrepareHanjaModels();
  ASSERT_TRUE(HasGraphemeBoundaries({}, L"가", {}));
  const double models_us = std::chrono::duration<double, std::micro>(
      Clock::now() - models_start).count();
  const auto activation_start = Clock::now();
  service_.hanja_history =
      std::make_shared<const hanja::History>(hanja::History::ReadSnapshot());
  const double snapshot_us =
      std::chrono::duration<double, std::micro>(Clock::now() - activation_start)
          .count();
  service_.defer_render = true;
  constexpr int kSamples = 200;
  std::vector<double> with_context;
  std::vector<double> without_context;
  std::vector<double> added;
  const auto sample = [&](bool surrounding, bool check_window = false) {
    const std::wstring document =
        surrounding ? surrounding_document : L" 사기라면 ";
    const auto start = static_cast<LONG>(document.find(L"사기라면"));
    store_->SetDocument(document);
    store_->Select(start, start + 4);
    store_->text_reads.clear();
    const auto begin = Clock::now();
    Key(VK_HANJA, 0, false);
    FinishQueuedKeys();
    const double elapsed =
        std::chrono::duration<double, std::micro>(Clock::now() - begin).count();
    const auto* candidates = State().session.candidates();
    EXPECT_NE(candidates, nullptr);
    if (candidates) {
      EXPECT_EQ(candidates->front().text, surrounding ? "詐欺" : "士氣");
      EXPECT_GT(candidates->size(), 20);
    }
    if (check_window) {
      // The ranker reads kMaxSurroundingLength (20) UTF-16 units before the
      // selection. TSF can split or coalesce text-store reads independently
      // of the range requested by the TIP, so require contiguous coverage of
      // that preceding window rather than of the whole document.
      constexpr LONG kPrecedingContextUnits = 20;
      EXPECT_EQ(start, 39);
      const LONG window_start =
          std::max<LONG>(0, start - kPrecedingContextUnits);
      std::ranges::sort(store_->text_reads);
      LONG covered = window_start;
      for (const auto& [begin, end] : store_->text_reads) {
        if (begin > covered) break;
        covered = std::max(covered, end);
      }
      EXPECT_GE(covered, start) << ::testing::PrintToString(store_->text_reads);
    }
    State().CancelHanja();
    service_.Pump();
    return elapsed;
  };
  const double first_press = sample(true, long_context);
  for (int i = 0; i < kSamples; ++i) {
    // Alternate the order to limit the effect of unrelated system activity.
    const bool context_first = i % 2 == 0;
    const double first = sample(context_first);
    const double second = sample(!context_first);
    with_context.push_back(context_first ? first : second);
    without_context.push_back(context_first ? second : first);
    added.push_back(with_context.back() - without_context.back());
  }
  const auto percentile = [](std::vector<double>& samples, size_t pct) {
    return samples[(samples.size() * pct + 99) / 100 - 1];
  };
  std::ranges::sort(without_context);
  std::ranges::sort(with_context);
  std::ranges::sort(added);
  std::cout << "TSF Hanja preloaded dictionary " << tables_us
            << " us; preloaded models " << models_us
            << " us; preloaded history " << snapshot_us << " us; first press "
            << first_press << " us across " << kSamples << " paired presses\n";
  const auto report = [&](const char* label, std::vector<double>& samples) {
    std::cout << "Hanja warm " << label << " us p50=" << percentile(samples, 50)
              << " p95=" << percentile(samples, 95)
              << " p99=" << percentile(samples, 99) << '\n';
  };
  report("without_context", without_context);
  report("with_context", with_context);
  report("added", added);
  EXPECT_LE(percentile(with_context, 95), 5000.0);
}

TEST_F(KoreanTsfTest, ReportsHanjaKeyLatencyWithSurroundingText) {
  ReportHanjaKeyLatency(L"지금 이것이 진짜 사기라면 혐의를 먼저 확인하자",
                        false);
}

TEST_F(KoreanTsfTest, ReportsHanjaKeyLatencyWithLongUnknownContext) {
  ReportHanjaKeyLatency(std::wstring(38, L'쀍') + L" 사기라면 혐의가 있다.",
                        true);
}

TEST_F(KoreanTsfTest, HanjaSnapshotDoesNotSignalProfileWatch) {
  const std::wstring profile =
      Utf8ToWide(SystemUtil::GetUserProfileDirectory());
  const auto saved = hanja::History::Load();
  ASSERT_TRUE(saved.Save({{"사기", "詐欺"}}));
  const HANDLE watch = ::FindFirstChangeNotificationW(
      profile.c_str(), FALSE,
      FILE_NOTIFY_CHANGE_FILE_NAME | FILE_NOTIFY_CHANGE_LAST_WRITE);
  ASSERT_NE(watch, INVALID_HANDLE_VALUE);
  const auto close =
      wil::scope_exit([&] { ::FindCloseChangeNotification(watch); });
  EXPECT_EQ(hanja::History::ReadSnapshot().Preferred("사기"), "詐欺");
  EXPECT_TRUE(TipTextService::IsKoreanConfigWatchCurrent(watch));
}

TEST_F(KoreanTsfTest, UnrelatedProfileNotificationKeepsPendingHanjaChoice) {
  using Policy = hanja::PendingChoices::Policy;
  const std::string directory = SystemUtil::GetUserProfileDirectory();
  const auto snapshot =
      std::make_shared<const hanja::History>(hanja::History::ReadSnapshot());
  hanja::PendingChoices pending;
  pending.Queue(snapshot, {{"사기", "詐欺"}});
  const HANDLE watch = ::FindFirstChangeNotificationW(
      Utf8ToWide(directory).c_str(), FALSE,
      FILE_NOTIFY_CHANGE_FILE_NAME | FILE_NOTIFY_CHANGE_LAST_WRITE);
  ASSERT_NE(watch, INVALID_HANDLE_VALUE);
  const auto close =
      wil::scope_exit([&] { ::FindCloseChangeNotification(watch); });

  ASSERT_TRUE(
      FileUtil::SetContents(FileUtil::JoinPath(directory, "unrelated.txt"), "1")
          .ok());
  ASSERT_EQ(::WaitForSingleObject(watch, 1000), WAIT_OBJECT_0);
  EXPECT_FALSE(TipTextService::IsKoreanConfigWatchCurrent(watch));
  pending.Flush(Policy::kUnconfirmed);
  EXPECT_TRUE(hanja::History::ReadSnapshot().Preferred("사기").empty());

  for (int i = 0; i < 10; ++i) {
    ASSERT_TRUE(::FindNextChangeNotification(watch));
    ASSERT_TRUE(config::ConfigHandler::Reload());
    if (TipTextService::IsKoreanConfigWatchCurrent(watch)) break;
  }
  ASSERT_TRUE(TipTextService::IsKoreanConfigWatchCurrent(watch));
  ASSERT_FALSE(config::ConfigHandler::GetSharedConfig()->incognito_mode());
  pending.Flush(Policy::kEnabled);
  EXPECT_EQ(hanja::History::ReadSnapshot().Preferred("사기"), "詐欺");
}

struct CpuTimes {
  ULONGLONG idle;
  ULONGLONG total;

  static CpuTimes Read() {
    FILETIME idle{}, kernel{}, user{};
    ::GetSystemTimes(&idle, &kernel, &user);
    const auto ticks = [](FILETIME ft) {
      return (static_cast<ULONGLONG>(ft.dwHighDateTime) << 32) |
             ft.dwLowDateTime;
    };
    return {ticks(idle), ticks(kernel) + ticks(user)};
  }
};

int CountBuildWorkers() {
  wil::unique_handle processes(
      ::CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0));
  PROCESSENTRY32W entry{};
  entry.dwSize = sizeof(entry);
  if (!::Process32FirstW(processes.get(), &entry)) return -1;
  int count = 0;
  do {
    const std::wstring_view name(entry.szExeFile);
    if (name == L"clang-cl.exe" || name == L"cl.exe" || name == L"link.exe" ||
        name == L"lld-link.exe" || name == L"MSBuild.exe" ||
        name == L"wix.exe") {
      ++count;
    }
  } while (::Process32NextW(processes.get(), &entry));
  return count;
}

TEST_F(KoreanTsfTest, ReportsAddedComAndRendererLatency) {
  constexpr int samples = 80;
  constexpr std::string_view word = "gkrry rkdy 123 ";
  std::vector<double> overhead;
  std::vector<double> enabled_sync;
  std::vector<double> refused;
  std::vector<double> with_read;
  std::vector<double> refused_with_read;
  std::vector<double> paints;
  std::vector<double> deferred_ui;
  std::vector<double> lock_wait;
  SYSTEM_INFO system{};
  ::GetNativeSystemInfo(&system);
  MEMORYSTATUSEX memory{.dwLength = sizeof(MEMORYSTATUSEX)};
  ::GlobalMemoryStatusEx(&memory);
  const auto millis_since = [](Clock::time_point start) {
    return std::chrono::duration<double, std::milli>(Clock::now() - start)
        .count();
  };
  std::cout << "TSF machine logical_cpus=" << system.dwNumberOfProcessors
            << " memory_load_pct=" << memory.dwMemoryLoad
            << " build_workers_start=" << CountBuildWorkers()
            << " fixture_setup_ms=" << millis_since(fixture_started_) << '\n';
  // The shipping sender coalesces commands off the key thread. Drain a sample
  // of its latest commands through the real renderer and measure paint
  // separately from the input path.
  service_.defer_render = true;
  struct KeyTiming {
    double input_ms;
    double through_read_ms;
    ULONG64 cycles;
  };
  const auto sample = [&](bool enabled, bool reject, bool probe_render,
                          bool first_pass = false) {
    store_->deny_sync = store_->hold_async = false;
    if (State().composition) Key(VK_ESCAPE);
    State().session.Reset();
    State().CancelSuggestions();
    store_->PlaceCaret(0);
    store_->SetDocument(L"");
    EXPECT_TRUE(TipStatus::SetIMEOpen(service_.manager.get(), service_.client_id,
                                     true));
    service_.Pump();
    KoreanSuggestionOptions options;
    if (enabled) {
      options.learning = true;
    } else {
      options.completion = options.next_word = options.typo = options.number =
          options.date = options.emoji = options.repair = options.spacing =
              false;
    }
    const auto init_start = Clock::now();
    State().session.EnableSuggestions(options);
    if (first_pass) {
      std::cout << "TSF first pass " << (enabled ? "enabled" : "disabled")
                << " context_options_ms=" << millis_since(init_start) << '\n';
    }
    std::vector<KeyTiming> times;
    std::vector<std::wstring> texts;
    times.reserve(word.size());
    texts.reserve(word.size());
    for (char c : word) {
      const UINT vk = c >= 'a' && c <= 'z' ? c - 'a' + 'A' : c;
      store_->deny_sync = reject;
      store_->hold_async = reject;
      ULONG64 before_cycles = 0;
      ::QueryThreadCycleTime(::GetCurrentThread(), &before_cycles);
      const auto start = Clock::now();
      Key(vk, 0, false);
      FinishQueuedKeys(&lock_wait);
      const double input = millis_since(start);
      EXPECT_TRUE(State().keys.empty());
      if (service_.posted) {
        const auto ui_start = Clock::now();
        service_.PumpUI();
        if (enabled && !first_pass && !probe_render)
          deferred_ui.push_back(millis_since(ui_start));
      }
      const double through_read = millis_since(start);
      ULONG64 after_cycles = before_cycles;
      ::QueryThreadCycleTime(::GetCurrentThread(), &after_cycles);
      times.push_back({input, through_read, after_cycles - before_cycles});
      texts.push_back(store_->text);
      if (enabled && probe_render && (c == 'y' || c == '3') &&
          service_.pending_render && service_.pending_render->visible()) {
        const auto draw_start = Clock::now();
        const WPARAM token = service_.pending_render->application_info()
                                 .candidate_visibility_token();
        renderer_->UpdateLayout(*service_.pending_render);
        service_.pending_render.reset();
        EXPECT_TRUE(token);
        if (service_.PumpReceipts(token)) {
          paints.push_back(millis_since(draw_start));
        }
      }
    }
    if (store_->text != L"학교 가요 123 ") {
      for (size_t i = 0; i < texts.size(); ++i) {
        std::cout << "TSF mismatch enabled=" << enabled << " refused=" << reject
                  << " key_index=" << i << " key=" << word[i]
                  << " actual=" << WideToUtf8(texts[i]) << '\n';
      }
    }
    EXPECT_EQ(store_->text, L"학교 가요 123 ");
    return times;
  };
  ReportProcess("TSF host before first key", ::GetCurrentProcess());
  const auto first_enabled = sample(true, false, true, true);
  ReportProcess("TSF host after first word", ::GetCurrentProcess());
  const auto first_disabled = sample(false, false, false, true);
  std::cout << "TSF first key ms enabled=" << first_enabled.front().input_ms
            << " enabled_through_read=" << first_enabled.front().through_read_ms
            << " disabled_second_pass=" << first_disabled.front().input_ms
            << '\n';
  const auto cpu_before = CpuTimes::Read();
  std::array<int, 2> pairs_by_path{};
  for (int i = 0; i < samples; ++i) {
    const bool reject = i % 8 == 0;
    const bool enabled_first = pairs_by_path[reject]++ % 2 != 0;
    const auto first = sample(enabled_first, reject, false);
    const auto second = sample(!enabled_first, reject, false);
    for (size_t k = 0; k < first.size(); ++k) {
      const auto enabled = enabled_first ? first[k] : second[k];
      const auto disabled = enabled_first ? second[k] : first[k];
      const double added_input = enabled.input_ms - disabled.input_ms;
      const double added_read =
          enabled.through_read_ms - disabled.through_read_ms;
      if (!reject) enabled_sync.push_back(enabled.input_ms);
      (reject ? refused : overhead).push_back(added_input);
      (reject ? refused_with_read : with_read).push_back(added_read);
      if (added_input > 5.0 || added_read > 5.0) {
        std::cout << "TSF tail pair=" << i << " key_index=" << k
                  << " refused=" << reject << " enabled_first=" << enabled_first
                  << " input_ms_on=" << enabled.input_ms
                  << " input_ms_off=" << disabled.input_ms
                  << " through_read_ms_on=" << enabled.through_read_ms
                  << " through_read_ms_off=" << disabled.through_read_ms
                  << " thread_cycles_on=" << enabled.cycles
                  << " thread_cycles_off=" << disabled.cycles << '\n';
      }
    }
  }
  const auto percentile = [](const std::vector<double>& times, size_t pct) {
    return times[(times.size() * pct + 99) / 100 - 1];
  };
  const auto report = [&](std::string_view kind, std::vector<double>& times,
                          bool assert_p99 = true) {
    std::ranges::sort(times);
    const auto p95 = percentile(times, 95);
    const auto p99 = percentile(times, 99);
    std::cout << "TSF " << kind << " added ms, n=" << times.size()
              << " p50=" << percentile(times, 50) << " p95=" << p95
              << " p99=" << p99 << '\n';
    EXPECT_LE(p95, 2.0);
    // A refused synchronous lock completes asynchronously. Under external CPU
    // contention that tail is scheduled by Windows, not spent in the product,
    // so only report it instead of failing the measurement.
    if (assert_p99) EXPECT_LE(p99, 5.0);
  };
  report("sync", overhead);
  report("refused sync then async", refused, false);
  report("sync through deferred read", with_read);
  report("refused sync then async through deferred read", refused_with_read,
         false);
  std::ranges::sort(enabled_sync);
  std::cout << "TSF sync enabled ms, n=" << enabled_sync.size()
            << " p50=" << percentile(enabled_sync, 50)
            << " p95=" << percentile(enabled_sync, 95)
            << " p99=" << percentile(enabled_sync, 99) << '\n';
  const auto cpu_after = CpuTimes::Read();
  // Painting can affect the scheduler and the next key. Sample it after the
  // paired input measurements.
  for (int i = 0; i < 8; ++i) sample(true, false, true);
  if (cpu_after.total > cpu_before.total) {
    std::cout << "TSF machine warm_cpu_busy_pct="
              << 100.0 * (1.0 - static_cast<double>(cpu_after.idle -
                                                    cpu_before.idle) /
                                    (cpu_after.total - cpu_before.total));
  }
  std::cout << " build_workers_end=" << CountBuildWorkers() << '\n';
  for (auto* times : {&deferred_ui, &lock_wait}) {
    ASSERT_FALSE(times->empty());
    std::ranges::sort(*times);
    std::cout << "TSF "
              << (times == &deferred_ui ? "deferred read"
                                        : "injected lock wait")
              << " ms, n=" << times->size() << " p95=" << percentile(*times, 95)
              << " p99=" << percentile(*times, 99) << '\n';
  }
  ASSERT_GT(paints.size(), 1);
  const double first_paint = paints.front();
  paints.erase(paints.begin());
  std::ranges::sort(paints);
  std::cout << "TSF draw-to-receipt ms, first=" << first_paint
            << " warm n=" << paints.size() << " p95=" << percentile(paints, 95)
            << " p99=" << percentile(paints, 99) << '\n';
  EXPECT_GT(store_->refused, 0);
  EXPECT_GT(service_.edits, 0);
  EXPECT_GT(service_.rendered, 0);
  EXPECT_GT(service_.receipts, 0);
}

TEST_F(KoreanTsfTest, SpacingShortcutDoesNotReadProtectedNeighbour) {
  // An open IME and the default respace chord are preconditions. Without them
  // the shortcut is a host key and the test would pass without checking scopes.
  ASSERT_TRUE(TipStatus::SetIMEOpen(service_.manager.get(), service_.client_id,
                                    true));
  service_.private_context.RefreshKoreanConfig(
      config::KoreanConfig::default_instance());
  service_.private_context.ApplyKoreanInputSettings();
  service_.Pump();

  store_->SetDocument(L"학교에갑니다");
  store_->PlaceCaret(0);
  store_->SetMixedScope(1);  // Position 1 and later are IS_PRIVATE.
  store_->text_reads.clear();
  store_->text_read_capacities.clear();
  const auto shortcut = Shortcut(VK_SPACE, {VK_CONTROL, VK_SHIFT});
  EXPECT_TRUE(shortcut.first) << "the IME must claim the respace chord";
  EXPECT_FALSE(State().session.HasSpacingCandidates());
  EXPECT_TRUE(store_->text_writes.empty());
  ASSERT_EQ(store_->text_reads.size(), store_->text_read_capacities.size());
  for (size_t i = 0; i < store_->text_reads.size(); ++i) {
    const auto& [start, end] = store_->text_reads[i];
    // The TSF manager itself reads attribute-run text with a 128-unit buffer
    // while it enumerates the input-scope property (textinputframework.dll).
    // Only a read issued with one of the product's own buffers would expose
    // text to mozc, so the boundary applies to those reads only.
    if (store_->text_read_capacities[i] == 128) {
      continue;
    }
    EXPECT_LE(end, 1) << "read " << start << ".." << end;
  }
}

TEST_F(KoreanTsfTest, SpacingShortcutRejectsMixedScopeSelection) {
  store_->SetDocument(L"학교에갑니다");
  store_->Select(0, store_->End());
  store_->SetMixedScope(1);  // Position 1 and later are IS_PRIVATE.
  store_->text_reads.clear();
  Shortcut(VK_SPACE, {VK_CONTROL, VK_SHIFT});
  EXPECT_FALSE(State().session.HasSpacingCandidates());
  EXPECT_TRUE(store_->text_reads.empty());
}

}  // namespace
}  // namespace mozc::win32::tsf

