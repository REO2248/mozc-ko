// Copyright 2026, mozc-ko contributors.
// SPDX-License-Identifier: BSD-3-Clause

#ifndef MOZC_UNIX_FCITX5_KOREAN_IPC_H_
#define MOZC_UNIX_FCITX5_KOREAN_IPC_H_

namespace mozc::fcitx5ko {

inline constexpr char kEndpoint[] = "mozc-ko-fcitx5-v1";
inline constexpr int kPageSize = 9;
inline constexpr int kMaxReadingCharacters = 32;
inline constexpr int kMaxDocumentBytes = kMaxReadingCharacters * 9;

bool ConfigureProfile();
int RunKoreanServer();

}  // namespace mozc::fcitx5ko

#endif  // MOZC_UNIX_FCITX5_KOREAN_IPC_H_
