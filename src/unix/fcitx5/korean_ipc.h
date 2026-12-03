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

  // Sends a ping and transfers ownership of the nonblocking socket on success.
  int StartHealthProbe() const;
  // An empty result means the reply has not arrived yet.
  static std::optional<bool> PollHealthProbe(int fd);

  int Serve(
      const std::function<void(const Request&, Response&)>& dispatch) const;

 private:
  sockaddr_un address_{};
  unsigned int address_size_ = 0;
  std::chrono::milliseconds key_timeout_{15};

  int SendRequest(const Request& request,
                 std::chrono::steady_clock::time_point deadline) const;

  friend int ServeUntilForTest(
      const Endpoint& endpoint,
      const std::function<void(const Request&, Response&)>& dispatch,
      int stop_fd, const std::function<void()>& on_ready);
};

namespace testing {

struct IpcHooks {
  std::function<std::chrono::steady_clock::time_point()> client_now;
  std::function<void()> before_client_receive;
  std::function<void()> on_client_poll_timeout;
  std::function<void()> before_server_send;
  std::function<void(bool sent, int send_errno)> after_server_send;
};

void SetIpcHooks(const IpcHooks* hooks);

int ServeUntil(const Endpoint& endpoint,
               const std::function<void(const Request&, Response&)>& dispatch,
               int stop_fd, const std::function<void()>& on_ready = {});

}  // namespace testing

int RunKoreanServer();

}  // namespace mozc::fcitx5ko

#endif  // MOZC_UNIX_FCITX5_KOREAN_IPC_H_
