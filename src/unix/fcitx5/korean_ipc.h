// Copyright 2026, mozc-ko contributors.
// SPDX-License-Identifier: BSD-3-Clause

#ifndef MOZC_UNIX_FCITX5_KOREAN_IPC_H_
#define MOZC_UNIX_FCITX5_KOREAN_IPC_H_

#include <sys/un.h>

#include <chrono>
#include <functional>
#include <optional>

namespace mozc::fcitx5ko {

inline constexpr int kPageSize = 9;
inline constexpr int kMaxReadingCharacters = 32;
inline constexpr int kMaxDocumentBytes = kMaxReadingCharacters * 9;

// The headless functional suite allows extra time for guest scheduling.
bool UseRelaxedTestTiming();

class Request;
class Response;

class Endpoint {
 public:
  static std::optional<Endpoint> ForProfile();

  // A null response sends a notification without waiting for a reply.
  bool Exchange(const Request& request, Response* response) const;

  int Serve(
      const std::function<void(const Request&, Response&)>& dispatch) const;

 private:
  sockaddr_un address_{};
  unsigned int address_size_ = 0;
  std::chrono::milliseconds key_timeout_{5};
};

int RunKoreanServer();

}  // namespace mozc::fcitx5ko

#endif  // MOZC_UNIX_FCITX5_KOREAN_IPC_H_
