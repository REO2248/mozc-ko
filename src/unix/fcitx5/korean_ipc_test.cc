// Copyright 2026, mozc-ko contributors.
// SPDX-License-Identifier: BSD-3-Clause

#include "unix/fcitx5/korean_ipc.h"

#include <sys/eventfd.h>
#include <unistd.h>

#include <atomic>
#include <cerrno>
#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <future>
#include <string>
#include <thread>
#include <utility>

#include "absl/cleanup/cleanup.h"
#include "testing/gunit.h"
#include "unix/fcitx5/korean_ipc.pb.h"

namespace mozc::fcitx5ko {
namespace {

using Clock = std::chrono::steady_clock;
using namespace std::chrono_literals;
constexpr auto kTestWait = 2s;

class TestServer {
 public:
  explicit TestServer(
      std::function<void(const Request&, Response&)> dispatch) {
    static std::atomic<int> counter{0};
    dir_ = std::filesystem::temp_directory_path() /
           ("mozc-ko-ipc-test-" + std::to_string(getpid()) + "-" +
            std::to_string(++counter));
    std::filesystem::create_directories(dir_);
    setenv("MOZC_KO_PROFILE_DIR", dir_.c_str(), 1);
    unsetenv("MOZC_KO_TEST_RELAXED_TIMING");
    endpoint_ = Endpoint::ForProfile();
    EXPECT_TRUE(endpoint_.has_value());
    stop_fd_ = eventfd(0, EFD_CLOEXEC);
    EXPECT_GE(stop_fd_, 0);
    std::promise<bool> ready;
    auto ready_future = ready.get_future();
    thread_ = std::thread([this, dispatch = std::move(dispatch),
                           ready = std::move(ready)]() mutable {
      bool listening = false;
      testing::ServeUntil(*endpoint_, dispatch, stop_fd_, [&] {
        listening = true;
        ready.set_value(true);
      });
      if (!listening) {
        ready.set_value(false);
      }
    });
    if (ready_future.wait_for(kTestWait) == std::future_status::ready) {
      EXPECT_TRUE(ready_future.get());
    } else {
      ADD_FAILURE() << "IPC test server did not start";
    }
  }

  ~TestServer() {
    testing::SetIpcHooks(nullptr);
    if (stop_fd_ >= 0) {
      const uint64_t one = 1;
      [[maybe_unused]] const ssize_t written = write(stop_fd_, &one, sizeof(one));
      if (thread_.joinable()) {
        thread_.join();
      }
      close(stop_fd_);
    }
    unsetenv("MOZC_KO_PROFILE_DIR");
    std::error_code ec;
    std::filesystem::remove_all(dir_, ec);
  }

  const Endpoint& endpoint() const { return *endpoint_; }

 private:
  std::filesystem::path dir_;
  std::optional<Endpoint> endpoint_;
  int stop_fd_ = -1;
  std::thread thread_;
};

Request MakeKeyRequest(uint64_t session_id = 0) {
  Request request;
  request.set_operation(Request::KEY);
  request.set_session_id(session_id);
  request.set_active(true);
  request.mutable_key()->set_kind(Key::PHYSICAL);
  request.mutable_key()->set_physical_code("KeyR");
  return request;
}

TEST(KoreanIpcTest, AppliesQueuedReplyWhenClientReceiveStartsAfterDeadline) {
  auto now = Clock::now();
  std::promise<void> reply_queued;
  auto reply_queued_future = reply_queued.get_future();
  bool reply_sent = false;

  testing::IpcHooks hooks;
  TestServer server([](const Request&, Response& response) {
    response.set_session_id(42);
    response.set_consumed(true);
    response.set_preedit("가");
  });

  hooks = testing::IpcHooks{
      .client_now = [&] { return now; },
      .before_client_receive =
          [&] {
            EXPECT_EQ(reply_queued_future.wait_for(kTestWait),
                      std::future_status::ready);
            now += 1s;
          },
      .after_server_send =
          [&](bool sent, int) {
            reply_sent = sent;
            reply_queued.set_value();
          },
  };
  testing::SetIpcHooks(&hooks);
  absl::Cleanup clear_hooks = [] { testing::SetIpcHooks(nullptr); };

  Response response;
  EXPECT_TRUE(server.endpoint().Exchange(MakeKeyRequest(), &response));
  EXPECT_TRUE(reply_sent);
  EXPECT_EQ(response.session_id(), 42);
  EXPECT_EQ(response.preedit(), "가");
}

TEST(KoreanIpcTest, AppliesQueuedReplyWhenPollTimesOutAtDeadline) {
  auto now = Clock::now();
  std::promise<void> dispatched;
  auto dispatched_future = dispatched.get_future();
  std::promise<void> poll_timed_out;
  auto poll_timed_out_future = poll_timed_out.get_future();
  std::promise<void> reply_queued;
  auto reply_queued_future = reply_queued.get_future();
  bool reply_sent = false;

  testing::IpcHooks hooks;
  TestServer server([](const Request&, Response& response) {
    response.set_session_id(77);
    response.set_consumed(true);
    response.set_preedit("있");
  });

  hooks = testing::IpcHooks{
      .client_now = [&] { return now; },
      .before_client_receive =
          [&] {
            EXPECT_EQ(dispatched_future.wait_for(kTestWait),
                      std::future_status::ready);
            now += 1s;
          },
      .on_client_poll_timeout =
          [&] {
            poll_timed_out.set_value();
            EXPECT_EQ(reply_queued_future.wait_for(kTestWait),
                      std::future_status::ready);
          },
      .before_server_send =
          [&] {
            dispatched.set_value();
            EXPECT_EQ(poll_timed_out_future.wait_for(kTestWait),
                      std::future_status::ready);
          },
      .after_server_send =
          [&](bool sent, int) {
            reply_sent = sent;
            reply_queued.set_value();
          },
  };
  testing::SetIpcHooks(&hooks);
  absl::Cleanup clear_hooks = [] { testing::SetIpcHooks(nullptr); };

  Response response;
  EXPECT_TRUE(server.endpoint().Exchange(MakeKeyRequest(), &response));
  EXPECT_TRUE(reply_sent);
  EXPECT_EQ(response.session_id(), 77);
  EXPECT_EQ(response.preedit(), "있");
}

TEST(KoreanIpcTest, DropsLateReplyAfterDispatchAndIsolatesNextExchange) {
  auto now = Clock::now();
  bool first_exchange = true;
  std::atomic<int> dispatch_count{0};
  std::promise<void> dispatched;
  auto dispatched_future = dispatched.get_future();
  std::promise<void> client_done;
  auto client_done_future = client_done.get_future();
  std::promise<std::pair<bool, int>> server_send_result;
  auto server_send_future = server_send_result.get_future();
  std::promise<void> second_reply;
  auto second_reply_future = second_reply.get_future();

  testing::IpcHooks hooks;
  TestServer server([&](const Request&, Response& response) {
    const int n = ++dispatch_count;
    response.set_session_id(100 + n);
    response.set_consumed(true);
    response.set_preedit(n == 1 ? "ㄱ" : "ㅏ");
  });

  hooks = testing::IpcHooks{
      .client_now = [&] { return now; },
      .before_client_receive =
          [&] {
            if (first_exchange) {
              EXPECT_EQ(dispatched_future.wait_for(kTestWait),
                        std::future_status::ready);
              now += 1s;
            } else {
              EXPECT_EQ(second_reply_future.wait_for(kTestWait),
                        std::future_status::ready);
            }
          },
      .before_server_send =
          [&] {
            if (dispatch_count == 1) {
              dispatched.set_value();
              EXPECT_EQ(client_done_future.wait_for(kTestWait),
                        std::future_status::ready);
            }
          },
      .after_server_send =
          [&](bool sent, int send_errno) {
            if (dispatch_count == 1) {
              server_send_result.set_value({sent, send_errno});
            } else {
              second_reply.set_value();
            }
          },
  };
  testing::SetIpcHooks(&hooks);
  absl::Cleanup clear_hooks = [] { testing::SetIpcHooks(nullptr); };

  Response first;
  EXPECT_FALSE(server.endpoint().Exchange(MakeKeyRequest(), &first));
  EXPECT_EQ(dispatch_count.load(), 1);
  client_done.set_value();

  ASSERT_EQ(server_send_future.wait_for(kTestWait), std::future_status::ready);
  const auto [sent, send_errno] = server_send_future.get();
  EXPECT_FALSE(sent);
  EXPECT_EQ(send_errno, EPIPE);

  first_exchange = false;
  Response second;
  EXPECT_TRUE(server.endpoint().Exchange(MakeKeyRequest(), &second));
  EXPECT_EQ(dispatch_count.load(), 2);
  EXPECT_EQ(second.session_id(), 102);
  EXPECT_EQ(second.preedit(), "ㅏ");
}

TEST(KoreanIpcTest, HealthProbeRequiresServerReplyWithoutDispatchingAKey) {
  std::promise<void> allow_reply;
  auto allow_reply_future = allow_reply.get_future();
  std::promise<void> reply_sent;
  auto reply_sent_future = reply_sent.get_future();
  testing::IpcHooks hooks;
  TestServer server([](const Request&, Response&) {
    ADD_FAILURE() << "Health probe dispatched a request";
  });

  hooks = testing::IpcHooks{
      .before_server_send =
          [&] {
            EXPECT_EQ(allow_reply_future.wait_for(kTestWait),
                      std::future_status::ready);
          },
      .after_server_send =
          [&](bool sent, int) {
            EXPECT_TRUE(sent);
            reply_sent.set_value();
          },
  };
  testing::SetIpcHooks(&hooks);
  absl::Cleanup clear_hooks = [] { testing::SetIpcHooks(nullptr); };

  const int fd = server.endpoint().StartHealthProbe();
  ASSERT_GE(fd, 0);
  absl::Cleanup close_probe = [fd] { close(fd); };
  EXPECT_EQ(Endpoint::PollHealthProbe(fd), std::nullopt);
  allow_reply.set_value();
  ASSERT_EQ(reply_sent_future.wait_for(kTestWait), std::future_status::ready);
  EXPECT_EQ(Endpoint::PollHealthProbe(fd), true);
}

}  // namespace
}  // namespace mozc::fcitx5ko
