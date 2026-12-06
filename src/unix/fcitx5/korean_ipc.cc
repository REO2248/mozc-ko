// Copyright 2026, mozc-ko contributors.
// SPDX-License-Identifier: BSD-3-Clause

#include "unix/fcitx5/korean_ipc.h"

#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cerrno>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <utility>

#include "absl/log/log.h"
#include "base/file_util.h"
#include "base/system_util.h"
#include "unix/fcitx5/korean_ipc.pb.h"
#include "unix/fcitx5/profile_dir.h"

namespace mozc::fcitx5ko {
namespace {

using Clock = std::chrono::steady_clock;
constexpr int kMaxRequest = 4096;
constexpr int kMaxResponse = 16384;
std::atomic<const testing::IpcHooks*> g_hooks{nullptr};

Clock::time_point ClientNow() {
  const auto* hooks = g_hooks.load(std::memory_order_acquire);
  return hooks && hooks->client_now ? hooks->client_now() : Clock::now();
}

class Socket {
 public:
  explicit Socket(int fd) : fd_(fd) {}
  ~Socket() {
    if (fd_ >= 0) {
      close(fd_);
    }
  }
  Socket(const Socket&) = delete;
  Socket& operator=(const Socket&) = delete;
  int get() const { return fd_; }
  int release() { return std::exchange(fd_, -1); }

 private:
  int fd_;
};

bool SameUser(int fd) {
  ucred peer{};
  socklen_t length = sizeof(peer);
  return getsockopt(fd, SOL_SOCKET, SO_PEERCRED, &peer, &length) == 0 &&
         length == sizeof(peer) && peer.uid == geteuid();
}

bool Send(int fd, std::string_view bytes) {
  return send(fd, bytes.data(), bytes.size(), MSG_NOSIGNAL | MSG_DONTWAIT) ==
         static_cast<ssize_t>(bytes.size());
}

template <size_t kSize, typename Message>
bool Receive(int fd, Clock::time_point deadline, Message& message,
             bool invoke_client_hooks = false) {
  std::array<char, kSize> buffer;
  for (;;) {
    const auto now = invoke_client_hooks ? ClientNow() : Clock::now();
    const auto remaining = std::max(deadline - now, Clock::duration::zero());
    pollfd ready{fd, POLLIN, 0};
    const auto ns =
        std::chrono::duration_cast<std::chrono::nanoseconds>(remaining).count();
    const timespec timeout{static_cast<time_t>(ns / 1'000'000'000),
                           static_cast<long>(ns % 1'000'000'000)};
    const int result = ppoll(&ready, 1, &timeout, nullptr);
    if (result < 0 && errno == EINTR) {
      continue;
    }
    if (result < 0 || (result > 0 && !(ready.revents & POLLIN))) {
      return false;
    }
    if (invoke_client_hooks && result == 0) {
      if (const auto* hooks = g_hooks.load(std::memory_order_acquire);
          hooks && hooks->on_client_poll_timeout) {
        hooks->on_client_poll_timeout();
      }
    }
    // The caller may have been descheduled around expiry. Take any packet
    // already queued on this exchange without waiting beyond the deadline.
    const ssize_t length =
        recv(fd, buffer.data(), buffer.size(), MSG_TRUNC | MSG_DONTWAIT);
    if (length < 0 && errno == EINTR) {
      continue;
    }
    return length > 0 && length <= buffer.size() &&
           message.ParseFromArray(buffer.data(), static_cast<int>(length));
  }
}

}  // namespace

bool UseRelaxedTestTiming() {
  const char* value = std::getenv("MOZC_KO_TEST_RELAXED_TIMING");
  return value && std::string_view(value) == "1";
}

std::optional<Endpoint> Endpoint::ForProfile() {
  std::error_code error;
  const bool custom_profile = std::getenv("MOZC_KO_PROFILE_DIR") != nullptr;
  std::filesystem::path profile = ConfiguredProfileDirectory();
  if (profile.empty()) {
    LOG(ERROR) << (custom_profile
                      ? "MOZC_KO_PROFILE_DIR must be absolute"
                      : "Could not resolve the Korean profile directory");
    return std::nullopt;
  }
  std::filesystem::create_directories(profile.parent_path(), error);
  if (error) {
    LOG(ERROR) << "Could not create the Korean profile parent: "
               << error.message();
    return std::nullopt;
  }
  if (auto status = FileUtil::CreateDirectory(profile.string()); !status.ok()) {
    LOG(ERROR) << "Could not create the Korean profile: " << status;
    return std::nullopt;
  }
  if (!custom_profile) {
    MigrateLegacyProfile(profile, LegacyProfileDirectory());
  }
  profile = std::filesystem::canonical(profile, error);
  if (error) {
    LOG(ERROR) << "Could not resolve the Korean profile: " << error.message();
    return std::nullopt;
  }
  SystemUtil::SetUserProfileDirectory(profile.string());

  // Abstract sockets keep profile paths of any length out of sockaddr_un
  // and are automatically removed when the owning process exits.
  uint64_t hash = 14695981039346656037ULL;
  for (unsigned char byte : profile.string()) {
    hash = (hash ^ byte) * 1099511628211ULL;
  }
  const std::string name = "mozc-ko-fcitx5-v4-" + std::to_string(geteuid()) +
                           "-" + std::to_string(hash);
  Endpoint endpoint;
  if (UseRelaxedTestTiming()) {
    endpoint.key_timeout_ = std::chrono::milliseconds(50);
  }
  endpoint.address_.sun_family = AF_UNIX;
  std::memcpy(endpoint.address_.sun_path + 1, name.data(), name.size());
  endpoint.address_size_ = offsetof(sockaddr_un, sun_path) + 1 + name.size();
  return endpoint;
}

int Endpoint::SendRequest(const Request& request,
                         Clock::time_point deadline) const {
  Socket socket_fd(
      socket(AF_UNIX, SOCK_SEQPACKET | SOCK_NONBLOCK | SOCK_CLOEXEC, 0));
  const int fd = socket_fd.get();
  std::string bytes;
  if (fd < 0 || !request.SerializeToString(&bytes) ||
      bytes.size() > kMaxRequest ||
      connect(fd, reinterpret_cast<const sockaddr*>(&address_),
              address_size_) != 0 ||
      !SameUser(fd) || ClientNow() >= deadline || !Send(fd, bytes)) {
    return -1;
  }
  return socket_fd.release();
}

bool Endpoint::Exchange(const Request& request, Response* response) const {
  const bool clearing = request.operation() == Request::CLEAR_HISTORY;
  // History writes are explicitly requested from the config dialog.
  const auto timeout = clearing ? std::chrono::milliseconds(500) : key_timeout_;
  const auto deadline = ClientNow() + timeout;
  const Socket socket_fd(SendRequest(request, deadline));
  const int fd = socket_fd.get();
  if (fd < 0) {
    return false;
  }
  if (!response) {
    return true;
  }
  if (const auto* hooks = g_hooks.load(std::memory_order_acquire);
      hooks && hooks->before_client_receive) {
    hooks->before_client_receive();
  }
  if (!Receive<kMaxResponse>(fd, deadline, *response,
                             /*invoke_client_hooks=*/true)) {
    return false;
  }
  return clearing ? response->has_history_cleared()
                  : response->session_id() != 0 &&
                        (request.session_id() == 0 ||
                         request.session_id() == response->session_id());
}

int Endpoint::StartHealthProbe() const {
  Request request;
  request.set_operation(Request::PING);
  return SendRequest(request, Clock::time_point::max());
}

std::optional<bool> Endpoint::PollHealthProbe(int fd) {
  std::array<char, kMaxResponse> buffer;
  const ssize_t length =
      recv(fd, buffer.data(), buffer.size(), MSG_TRUNC | MSG_DONTWAIT);
  if (length < 0 && (errno == EAGAIN || errno == EINTR)) {
    return std::nullopt;
  }
  Response response;
  return length > 0 && length <= buffer.size() &&
         response.ParseFromArray(buffer.data(), static_cast<int>(length)) &&
         response.server_ready();
}

int ServeUntilForTest(
    const Endpoint& endpoint,
    const std::function<void(const Request&, Response&)>& dispatch,
    int stop_fd, const std::function<void()>& on_ready) {
  const Socket listener(socket(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC, 0));
  if (listener.get() < 0 ||
      bind(listener.get(), reinterpret_cast<const sockaddr*>(&endpoint.address_),
           endpoint.address_size_) != 0) {
    const int error = errno;
    if (error == EADDRINUSE) {
      LOG(ERROR) << "The Korean Fcitx5 server is already running";
    } else {
      LOG(ERROR) << "Could not bind the Korean Fcitx5 socket: "
                 << std::strerror(error);
    }
    return 1;
  }
  if (listen(listener.get(), 16) != 0) {
    LOG(ERROR) << "Could not listen on the Korean Fcitx5 socket: "
               << std::strerror(errno);
    return 1;
  }

  LOG(INFO) << "Korean Fcitx5 endpoint ready";
  if (on_ready) {
    on_ready();
  }
  for (;;) {
    if (stop_fd >= 0) {
      pollfd fds[2]{{listener.get(), POLLIN, 0}, {stop_fd, POLLIN, 0}};
      const int ready = poll(fds, 2, -1);
      if (ready < 0) {
        if (errno == EINTR) {
          continue;
        }
        return 1;
      }
      if (fds[1].revents & POLLIN) {
        return 0;
      }
    }
    const Socket client(accept4(listener.get(), nullptr, nullptr,
                                SOCK_NONBLOCK | SOCK_CLOEXEC));
    if (client.get() < 0) {
      if (errno == EINTR) {
        continue;
      }
      LOG(ERROR) << "Could not accept a Korean Fcitx5 client: "
                 << std::strerror(errno);
      return 1;
    }
    Request request;
    if (!SameUser(client.get()) ||
        !Receive<kMaxRequest>(client.get(),
                              Clock::now() + endpoint.key_timeout_, request)) {
      continue;
    }
    const bool ping = request.operation() == Request::PING;
    const bool reply = ping || request.operation() == Request::KEY ||
                       request.operation() == Request::CLEAR_HISTORY;
    if (reply) {
      pollfd peer{client.get(), 0, 0};
      if (poll(&peer, 1, 0) > 0 && (peer.revents & POLLHUP)) {
        continue;  // The caller timed out before we could start this request.
      }
    }
    Response response;
    if (ping) {
      response.set_server_ready(true);
    } else {
      dispatch(request, response);
    }
    if (reply) {
      if (const auto* hooks = g_hooks.load(std::memory_order_acquire);
          hooks && hooks->before_server_send) {
        hooks->before_server_send();
      }
      std::string bytes;
      if (response.SerializeToString(&bytes) && bytes.size() <= kMaxResponse) {
        const bool sent = Send(client.get(), bytes);
        if (const auto* hooks = g_hooks.load(std::memory_order_acquire);
            hooks && hooks->after_server_send) {
          hooks->after_server_send(sent, errno);
        }
      }
    }
  }
}

int Endpoint::Serve(
    const std::function<void(const Request&, Response&)>& dispatch) const {
  return ServeUntilForTest(*this, dispatch, -1, {});
}

namespace testing {

void SetIpcHooks(const IpcHooks* hooks) {
  g_hooks.store(hooks, std::memory_order_release);
}

int ServeUntil(const Endpoint& endpoint,
               const std::function<void(const Request&, Response&)>& dispatch,
               int stop_fd, const std::function<void()>& on_ready) {
  return ServeUntilForTest(endpoint, dispatch, stop_fd, on_ready);
}

}  // namespace testing

}  // namespace mozc::fcitx5ko
