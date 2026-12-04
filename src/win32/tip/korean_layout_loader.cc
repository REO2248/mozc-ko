// Copyright 2026, mozc-ko contributors.
// SPDX-License-Identifier: BSD-3-Clause

#include "win32/tip/korean_layout_loader.h"

#include <windows.h>

#include <atomic>
#include <memory>
#include <string>
#include <string_view>
#include <utility>

#include "absl/log/log.h"
#include "hangul/user_layouts.h"

namespace mozc::win32::tsf {
namespace {
const int kModuleAnchor = 0;
}  // namespace

struct KoreanLayoutLoader::Work {
  std::string layout_id;
  Loader load;
  HMODULE module = nullptr;
  std::shared_ptr<const hangul::CompiledLayout> result;
  std::atomic<bool> done = false;

  static void CALLBACK Run(PTP_CALLBACK_INSTANCE instance, void* context) {
    std::unique_ptr<std::shared_ptr<Work>> owner(
        static_cast<std::shared_ptr<Work>*>(context));
    Work& work = **owner;
    ::FreeLibraryWhenCallbackReturns(instance, work.module);
    work.result = work.load(work.layout_id);
    work.done.store(true, std::memory_order_release);
  }
};

KoreanLayoutLoader::KoreanLayoutLoader(Loader load,
                                       std::chrono::milliseconds timeout)
    : load_(std::move(load)), timeout_(timeout) {}

std::shared_ptr<const hangul::CompiledLayout> KoreanLayoutLoader::Load(
    std::string_view id) {
  return hangul::LoadUserLayouts().Find(id);
}

void KoreanLayoutLoader::Select(std::string_view id) {
  if (!hangul::IsValidUserLayoutId(id)) id = {};
  if (id == selected_) return;
  selected_ = id;
  refresh_ = !selected_.empty();
  // Keep the last verified mapping while another custom layout loads. With
  // no snapshot yet, TSF continues to handle keys with the built-in layout.
  if (!refresh_) layout_.reset();
  Poll();
}

bool KoreanLayoutLoader::Poll() {
  bool changed = false;
  if (work_) {
    if (!work_->done.load(std::memory_order_acquire)) {
      // A newer selection would discard this result anyway, so do not make it
      // wait for the old read. Otherwise only a read that never returns is
      // abandoned; the previous snapshot stays active.
      const bool superseded = refresh_ && work_->layout_id != selected_;
      if (!superseded &&
          std::chrono::steady_clock::now() - work_started_ < timeout_) {
        return false;
      }
      if (!superseded) {
        LOG(WARNING) << "custom Hangul layout load for \"" << selected_
                     << "\" timed out; keeping the previous layout";
      }
      work_.reset();
      if (!refresh_) return false;
    } else {
      if (work_->layout_id == selected_ && !refresh_) {
        changed = layout_ != work_->result;
        layout_ = std::move(work_->result);
      }
      work_.reset();
    }
  }
  if (refresh_) Start();
  return changed;
}

void KoreanLayoutLoader::Reset() { Select({}); }

void KoreanLayoutLoader::Start() {
  auto work = std::make_shared<Work>();
  work->layout_id = selected_;
  work->load = load_;
  // The TIP DLL can be unloaded while the user-profile read is in flight.
  // Let the thread pool release this reference after the callback returns.
  if (!::GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS,
                            reinterpret_cast<LPCWSTR>(&kModuleAnchor),
                            &work->module)) {
    return;
  }
  auto* context = new std::shared_ptr<Work>(work);
  if (!::TrySubmitThreadpoolCallback(Work::Run, context, nullptr)) {
    delete context;
    ::FreeLibrary(work->module);
    return;
  }
  work_ = std::move(work);
  work_started_ = std::chrono::steady_clock::now();
  refresh_ = false;
}

}  // namespace mozc::win32::tsf
