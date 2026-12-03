// Copyright 2026, mozc-ko contributors.
// SPDX-License-Identifier: BSD-3-Clause

#ifndef MOZC_UNIX_FCITX5_KEY_EVENT_H_
#define MOZC_UNIX_FCITX5_KEY_EVENT_H_

#include <string_view>

#include "unix/fcitx5/korean_ipc.pb.h"

namespace fcitx {
class KeyEvent;
}

namespace mozc::fcitx5ko {

std::string_view PhysicalCode(unsigned int xkb_code);
bool TranslateKey(const fcitx::KeyEvent& event, Key& key);

}  // namespace mozc::fcitx5ko

#endif  // MOZC_UNIX_FCITX5_KEY_EVENT_H_
