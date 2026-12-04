// Copyright 2026, mozc-ko contributors.
// SPDX-License-Identifier: BSD-3-Clause

#ifndef MOZC_WIN32_TIP_KOREAN_LAYOUT_LOADER_H_
#define MOZC_WIN32_TIP_KOREAN_LAYOUT_LOADER_H_

#include <functional>
#include <memory>
#include <string>
#include <string_view>

namespace mozc::hangul {
struct CompiledLayout;
}

namespace mozc::win32::tsf {

// Owned by the TSF thread. One job at a time discovers and validates layouts
// off-thread. The active snapshot is shared by all contexts on this thread.
class KoreanLayoutLoader {
 public:
  using Loader = std::function<std::shared_ptr<const hangul::CompiledLayout>(
      std::string_view)>;

  explicit KoreanLayoutLoader(Loader load = Load);
  KoreanLayoutLoader(const KoreanLayoutLoader&) = delete;
  KoreanLayoutLoader& operator=(const KoreanLayoutLoader&) = delete;

  void Select(std::string_view id);
  bool Poll();
  void Reset();
  const std::shared_ptr<const hangul::CompiledLayout>& layout() const {
    return layout_;
  }

 private:
  struct Work;

  static std::shared_ptr<const hangul::CompiledLayout> Load(
      std::string_view id);
  void Start();

  const Loader load_;
  std::string selected_;
  bool refresh_ = false;
  std::shared_ptr<Work> work_;
  std::shared_ptr<const hangul::CompiledLayout> layout_;
};

}  // namespace mozc::win32::tsf

#endif  // MOZC_WIN32_TIP_KOREAN_LAYOUT_LOADER_H_
