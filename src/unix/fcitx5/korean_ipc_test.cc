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
    std::promise<void> ready;
    auto ready_future = ready.get_future();
    thread_ = std::thread([this, dispatch = std::move(dispatch),
                           ready = std::move(ready)]() mutable {
      testing::ServeUntil(*endpoint_, dispatch, stop_fd_,
                          [&ready] { ready.set_value(); });
    });
    ready_future.wait();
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
  std::promise<void> reply_queued;
  auto reply_queued_future = reply_queued.get_future();
  bool reply_sent = false;

  TestServer server([](const Request&, Response& response) {
    response.set_session_id(42);
    response.set_consumed(true);
    response.set_preedit("가");
  });

  testing::IpcHooks hooks{
      .before_client_receive =
          [&] {
            reply_queued_future.wait();
            std::this_thread::sleep_for(std::chrono::milliseconds(30));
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
  std::promise<void> poll_timed_out;
  auto poll_timed_out_future = poll_timed_out.get_future();
  std::promise<void> reply_queued;
  auto reply_queued_future = reply_queued.get_future();
  bool reply_sent = false;

  TestServer server([](const Request&, Response& response) {
    response.set_session_id(77);
    response.set_consumed(true);
    response.set_preedit("있");
  });

  testing::IpcHooks hooks{
      .on_client_poll_timeout =
          [&] {
            poll_timed_out.set_value();
            reply_queued_future.wait();
          },
      .before_server_send = [&] { poll_timed_out_future.wait(); },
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
  std::atomic<int> dispatch_count{0};
  std::promise<void> dispatched;
  auto dispatched_future = dispatched.get_future();
  std::promise<void> client_done;
  auto client_done_future = client_done.get_future();
  std::promise<std::pair<bool, int>> server_send_result;
  auto server_send_future = server_send_result.get_future();

  TestServer server([&](const Request&, Response& response) {
    const int n = ++dispatch_count;
    response.set_session_id(100 + n);
    response.set_consumed(true);
    response.set_preedit(n == 1 ? "ㄱ" : "ㅏ");
  });

  testing::IpcHooks hooks{
      .before_server_send =
          [&] {
            dispatched.set_value();
            client_done_future.wait();
          },
      .after_server_send =
          [&](bool sent, int send_errno) {
            server_send_result.set_value({sent, send_errno});
          },
  };
  testing::SetIpcHooks(&hooks);

  Response first;
  EXPECT_FALSE(server.endpoint().Exchange(MakeKeyRequest(), &first));
  dispatched_future.wait();
  EXPECT_EQ(dispatch_count.load(), 1);
  client_done.set_value();

  const auto [sent, send_errno] = server_send_future.get();
  EXPECT_FALSE(sent);
  EXPECT_EQ(send_errno, EPIPE);

  testing::SetIpcHooks(nullptr);
  Response second;
  EXPECT_TRUE(server.endpoint().Exchange(MakeKeyRequest(), &second));
  EXPECT_EQ(dispatch_count.load(), 2);
  EXPECT_EQ(second.session_id(), 102);
  EXPECT_EQ(second.preedit(), "ㅏ");
}

TEST(KoreanIpcTest, ProductionBudgetAccommodatesTenMillisecondReplySpike) {
  TestServer server([](const Request&, Response& response) {
    response.set_session_id(91);
    response.set_consumed(true);
    response.set_preedit("있");
  });

  testing::IpcHooks hooks{
      .before_server_send =
          [] { std::this_thread::sleep_for(std::chrono::milliseconds(10)); },
  };
  testing::SetIpcHooks(&hooks);
  absl::Cleanup clear_hooks = [] { testing::SetIpcHooks(nullptr); };

  Response response;
  EXPECT_TRUE(server.endpoint().Exchange(MakeKeyRequest(), &response));
  EXPECT_EQ(response.session_id(), 91);
  EXPECT_EQ(response.preedit(), "있");
}

}  // namespace
}  // namespace mozc::fcitx5ko
