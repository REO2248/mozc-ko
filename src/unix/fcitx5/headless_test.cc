// Copyright 2026, mozc-ko contributors.
// SPDX-License-Identifier: BSD-3-Clause

#include <linux/input-event-codes.h>
#include <poll.h>
#include <signal.h>
#include <sys/stat.h>
#include <sys/eventfd.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>

#include <algorithm>
#include <array>
#include <cerrno>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <functional>
#include <future>
#include <initializer_list>
#include <iostream>
#include <memory>
#include <mutex>
#include <numeric>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

#include "fcitx-config/configuration.h"
#include "fcitx-config/iniparser.h"
#include "fcitx-module/notifications/notifications_public.h"
#include "fcitx-module/testfrontend/testfrontend_public.h"
#include "fcitx-utils/dbus/objectvtable.h"
#include "fcitx-utils/event.h"
#include "fcitx-utils/eventdispatcher.h"
#include "fcitx-utils/key.h"
#include "fcitx/addonfactory.h"
#include "fcitx/addoninstance.h"
#include "fcitx/addonmanager.h"
#include "fcitx/candidatelist.h"
#include "fcitx/inputcontext.h"
#include "fcitx/inputcontextmanager.h"
#include "fcitx/inputmethodengine.h"
#include "fcitx/inputpanel.h"
#include "fcitx/instance.h"
#include "fcitx/surroundingtext.h"
#include "fcitx/userinterface.h"

namespace {

using Clock = std::chrono::steady_clock;
using Capability = fcitx::CapabilityFlag;
namespace TestFrontend = fcitx::ITestFrontend;

void Require(bool condition, std::string_view description) {
  if (!condition) {
    throw std::runtime_error(std::string(description));
  }
}

void PauseServer(pid_t pid) {
  Require(kill(pid, SIGSTOP) == 0, "could not pause isolated server");
  const auto deadline = Clock::now() + std::chrono::seconds(1);
  const std::string status = "/proc/" + std::to_string(pid) + "/status";
  do {
    std::ifstream input(status);
    std::string line;
    while (std::getline(input, line)) {
      if (line.starts_with("State:\tT")) {
        return;
      }
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(1));
  } while (Clock::now() < deadline);
  Require(false, "server did not stop");
}

// A display addon can accept an update while having no window for the
// context. Exercise both that path and the path that reads the displayed rows.
class TestUi final : public fcitx::UserInterface {
 public:
  explicit TestUi(const bool& draw) : draw_(draw) {}

  void update(fcitx::UserInterfaceComponent component,
              fcitx::InputContext* ic) override {
    if (!draw_ || !ic ||
        component != fcitx::UserInterfaceComponent::InputPanel) {
      return;
    }
    if (const auto list = ic->inputPanel().candidateList()) {
      for (int row = 0; row < list->size(); ++row) {
        list->candidate(row).text().toString();
      }
    }
  }

  bool available() override { return true; }
  void suspend() override {}
  void resume() override {}

 private:
  const bool& draw_;
};

class TestUiFactory final : public fcitx::AddonFactory {
 public:
  fcitx::AddonInstance* create(fcitx::AddonManager*) override {
    return new TestUi(draw);
  }

  bool draw = true;
};

class Notifications final : public fcitx::AddonInstance {
 public:
  Notifications(fcitx::Instance& instance, std::vector<std::string>& messages,
                std::function<void()>& on_message)
      : instance_(instance), messages_(messages), on_message_(on_message) {}

  uint32_t sendNotification(
      const std::string&, uint32_t, const std::string&, const std::string&,
      const std::string& body, const std::vector<std::string>&, int32_t,
      fcitx::NotificationActionCallback, fcitx::NotificationClosedCallback) {
    std::cout << "Test desktop notification: " << body << '\n';
    messages_.push_back(body);
    if (on_message_) {
      instance_.eventDispatcher().schedule(on_message_);
    }
    return 1;
  }

  FCITX_ADDON_EXPORT_FUNCTION(Notifications, sendNotification);

 private:
  fcitx::Instance& instance_;
  std::vector<std::string>& messages_;
  std::function<void()>& on_message_;
};

// The fcitx5 binary links its built-in keyboard addon, which a standalone test
// binary cannot load. Supply the keyboard-us entry that the test profile names.
class TestKeyboard final : public fcitx::InputMethodEngine {
 public:
  std::vector<fcitx::InputMethodEntry> listInputMethods() override {
    std::vector<fcitx::InputMethodEntry> entries;
    entries.emplace_back("keyboard-us", "English (US)", "en", "keyboard");
    return entries;
  }
  void keyEvent(const fcitx::InputMethodEntry&, fcitx::KeyEvent&) override {}
};

class TestKeyboardFactory final : public fcitx::AddonFactory {
 public:
  fcitx::AddonInstance* create(fcitx::AddonManager*) override {
    return new TestKeyboard;
  }
};

class TestNotificationsFactory final : public fcitx::AddonFactory {
 public:
  fcitx::AddonInstance* create(fcitx::AddonManager* manager) override {
    return new Notifications(*manager->instance(), messages, on_message);
  }

  std::vector<std::string> messages;
  std::function<void()> on_message;
};

template <typename Callback>
void Check(fcitx::Instance& instance, Callback callback) {
  try {
    callback();
  } catch (const std::exception& error) {
    std::cerr << "FAIL " << error.what() << '\n';
    instance.exit(1);
  }
}

class IpcRaceProxy {
 public:
  struct HeldReply {
    std::future<void> reply_applied_on_server;
    std::promise<void> release;
    std::future<bool> send_epipe;
  };

  IpcRaceProxy(const std::filesystem::path& real_profile,
               const std::filesystem::path& proxy_profile)
      : proxy_profile_(proxy_profile) {
    std::filesystem::create_directories(proxy_profile_);
    const auto legacy = real_profile / "korean-fcitx5.textproto";
    if (std::filesystem::exists(legacy)) {
      std::filesystem::copy_file(
          legacy, proxy_profile_ / "korean-fcitx5.textproto",
          std::filesystem::copy_options::overwrite_existing);
    }
    real_addr_ = AddressForProfile(real_profile, real_addr_size_);
    proxy_addr_ = AddressForProfile(proxy_profile_, proxy_addr_size_);

    listener_fd_ = socket(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC, 0);
    Require(listener_fd_ >= 0 &&
                bind(listener_fd_,
                     reinterpret_cast<const sockaddr*>(&proxy_addr_),
                     proxy_addr_size_) == 0 &&
                listen(listener_fd_, 16) == 0,
            "could not bind IPC race proxy socket");
    stop_fd_ = eventfd(0, EFD_CLOEXEC);
    Require(stop_fd_ >= 0, "could not create IPC race proxy stop eventfd");
    accept_thread_ = std::thread([this] { AcceptLoop(); });
  }

  ~IpcRaceProxy() {
    if (stop_fd_ >= 0) {
      const uint64_t one = 1;
      [[maybe_unused]] const ssize_t written = write(stop_fd_, &one, sizeof(one));
      if (accept_thread_.joinable()) {
        accept_thread_.join();
      }
      close(stop_fd_);
    }
    if (listener_fd_ >= 0) {
      close(listener_fd_);
    }
    std::vector<std::thread> workers;
    {
      std::lock_guard lock(mutex_);
      workers = std::move(workers_);
    }
    for (auto& worker : workers) {
      if (worker.joinable()) {
        worker.join();
      }
    }
    std::error_code ec;
    std::filesystem::remove_all(proxy_profile_, ec);
  }

  void DelayNextReply(std::chrono::milliseconds delay) {
    std::lock_guard lock(mutex_);
    next_action_ = Action{.delay = delay};
  }

  std::shared_ptr<HeldReply> HoldNextReply(bool health_probe = false) {
    auto held = std::make_shared<HeldReply>();
    auto applied = std::make_shared<std::promise<void>>();
    auto send_epipe = std::make_shared<std::promise<bool>>();
    held->reply_applied_on_server = applied->get_future();
    held->send_epipe = send_epipe->get_future();
    std::lock_guard lock(mutex_);
    auto& slot = health_probe ? next_probe_action_ : next_action_;
    slot = Action{.held = held,
                  .applied = std::move(applied),
                  .send_epipe = std::move(send_epipe)};
    return held;
  }

 private:
  struct Action {
    std::chrono::milliseconds delay{0};
    std::shared_ptr<HeldReply> held;
    std::shared_ptr<std::promise<void>> applied;
    std::shared_ptr<std::promise<bool>> send_epipe;
  };

  static sockaddr_un AddressForProfile(const std::filesystem::path& profile,
                                       unsigned int& size) {
    const auto canonical = std::filesystem::canonical(profile);
    uint64_t hash = 14695981039346656037ULL;
    for (unsigned char byte : canonical.string()) {
      hash = (hash ^ byte) * 1099511628211ULL;
    }
    const std::string name = "mozc-ko-fcitx5-v4-" + std::to_string(geteuid()) +
                             "-" + std::to_string(hash);
    sockaddr_un addr{};
    addr.sun_family = AF_UNIX;
    std::memcpy(addr.sun_path + 1, name.data(), name.size());
    size = offsetof(sockaddr_un, sun_path) + 1 + name.size();
    return addr;
  }

  void AcceptLoop() {
    for (;;) {
      pollfd fds[2]{{listener_fd_, POLLIN, 0}, {stop_fd_, POLLIN, 0}};
      if (poll(fds, 2, -1) < 0) {
        if (errno == EINTR) {
          continue;
        }
        return;
      }
      if (fds[1].revents & POLLIN) {
        return;
      }
      const int client = accept4(listener_fd_, nullptr, nullptr, SOCK_CLOEXEC);
      if (client < 0) {
        if (errno == EINTR) {
          continue;
        }
        return;
      }
      std::lock_guard lock(mutex_);
      workers_.emplace_back(&IpcRaceProxy::ForwardConnection, this, client);
    }
  }

  void ForwardConnection(int client) {
    struct FdGuard {
      int fd;
      ~FdGuard() {
        if (fd >= 0) close(fd);
      }
    } client_guard{client};
    std::array<char, 16384> buffer;
    const ssize_t req_len = recv(client, buffer.data(), buffer.size(), 0);
    if (req_len <= 0) {
      return;
    }
    std::optional<Action> action;
    // Operation is field 1 (varint) and serialized first. Arm injections
    // for KEY (2) or PING (6) only; CLOSE and ACK can arrive between keys.
    if (req_len >= 2 && buffer[0] == 0x08 &&
        (buffer[1] == 2 || buffer[1] == 6)) {
      std::lock_guard lock(mutex_);
      auto& slot = buffer[1] == 6 ? next_probe_action_ : next_action_;
      action = std::exchange(slot, std::nullopt);
    }
    const int upstream = socket(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC, 0);
    FdGuard upstream_guard{upstream};
    if (upstream < 0 ||
        connect(upstream, reinterpret_cast<const sockaddr*>(&real_addr_),
                real_addr_size_) != 0 ||
        send(upstream, buffer.data(), static_cast<size_t>(req_len),
             MSG_NOSIGNAL) != req_len) {
      return;
    }
    const ssize_t resp_len = recv(upstream, buffer.data(), buffer.size(), 0);
    if (resp_len <= 0) {
      return;
    }
    if (action && action->held) {
      action->applied->set_value();
      action->held->release.get_future().wait_for(std::chrono::seconds(2));
      const ssize_t sent = send(client, buffer.data(),
                                static_cast<size_t>(resp_len), MSG_NOSIGNAL);
      action->send_epipe->set_value(sent < 0 && errno == EPIPE);
      return;
    }
    if (action && action->delay.count() > 0) {
      std::this_thread::sleep_for(action->delay);
    }
    send(client, buffer.data(), static_cast<size_t>(resp_len), MSG_NOSIGNAL);
  }

  std::filesystem::path proxy_profile_;
  sockaddr_un real_addr_{};
  unsigned int real_addr_size_ = 0;
  sockaddr_un proxy_addr_{};
  unsigned int proxy_addr_size_ = 0;
  int listener_fd_ = -1;
  int stop_fd_ = -1;
  std::thread accept_thread_;
  std::mutex mutex_;
  std::optional<Action> next_action_;
  std::optional<Action> next_probe_action_;
  std::vector<std::thread> workers_;
};

void Run(fcitx::Instance& instance, bool& draw,
         TestNotificationsFactory& notifications, IpcRaceProxy* proxy,
         std::unique_ptr<fcitx::EventSourceTime>& restart_timer) {
  auto* frontend = instance.addonManager().addon("testfrontend", true);
  Require(frontend, "Fcitx testfrontend could not be loaded");
  const auto uuid = frontend->call<TestFrontend::createInputContext>("test");
  auto* ic = instance.inputContextManager().findByUUID(uuid);
  Require(ic, "missing Fcitx input context");
  const auto capabilities =
      fcitx::CapabilityFlags(Capability::Preedit) | Capability::SurroundingText;
  ic->setCapabilityFlags(capabilities);
  ic->focusIn();
  instance.setCurrentInputMethod(ic, "mozc-ko", true);
  Require(instance.inputMethod(ic) == "mozc-ko",
          "the Korean input method did not activate");

  auto* addon = instance.addonManager().addon("mozc-ko", true);
  Require(addon && addon->getConfig(), "missing addon configuration");
  const auto set_settings =
      [&](std::initializer_list<std::pair<std::string, std::string>> values) {
        fcitx::RawConfig raw;
        for (const auto& [name, value] : values) {
          raw.setValueByPath(name, value);
        }
        addon->setConfig(raw);
      };
  const auto setting = [&](const std::string& name) {
    fcitx::RawConfig raw;
    addon->getConfig()->save(raw);
    auto value = raw.get(name);
    Require(value != nullptr, "missing config option: " + name);
    return value->value();
  };
  const auto send = [frontend, uuid](
                        fcitx::KeySym sym, unsigned evdev = 0,
                        fcitx::KeyStates states = fcitx::KeyStates()) {
    return frontend->call<TestFrontend::sendKeyEvent>(
        uuid, fcitx::Key(sym, states, evdev ? evdev + 8 : 0), false);
  };
  if (const char* dir = std::getenv("MOZC_KO_TEST_RESTART_DIR")) {
    const std::filesystem::path control(dir);
    if (std::getenv("MOZC_KO_TEST_RESTART_DURING_COMPOSITION")) {
      Require(proxy != nullptr,
              "restart during composition needs the IPC race proxy");
      const auto preedit = [ic] {
        return ic->inputPanel().clientPreedit().toString();
      };
      const auto expect_commit = [frontend](std::string text) {
        frontend->call<TestFrontend::pushCommitExpectation>(std::move(text));
      };
      // Compose 가 so the server restart happens with a live session.
      Require(send(FcitxKey_x, KEY_R) && preedit() == "ㄱ",
              "restart check could not compose an onset");
      Require(send(FcitxKey_k, KEY_K) && preedit() == "가",
              "restart check could not compose a syllable");
      Require(std::ofstream(control / "request").good(),
              "could not request a server restart");
      // Keep the Fcitx event loop running while waiting for the replacement
      // listener. The addon answers a lost exchange with an asynchronous PING
      // polled from a timer, so blocking this thread would stall recovery.
      struct RestartState {
        int phase = 0;  // 0: wait for ready, 1: first key, 2: normal key
        int retries = 0;
        Clock::time_point deadline = Clock::now() + std::chrono::seconds(30);
      };
      auto state = std::make_shared<RestartState>();
      restart_timer = instance.eventLoop().addTimeEvent(
          CLOCK_MONOTONIC, fcitx::now(CLOCK_MONOTONIC), 1'000,
          [&instance, frontend, uuid, ic, control, send, preedit,
           expect_commit, proxy, state](fcitx::EventSourceTime* timer,
                                        uint64_t) {
            Check(instance, [&] {
              if (state->phase == 0) {
                if (!std::filesystem::exists(control / "ready")) {
                  Require(Clock::now() < state->deadline,
                          "replacement converter did not start");
                  timer->setNextInterval(5'000);
                  timer->setOneShot();
                  return;
                }
                // Session creation still happens on the first key, so give
                // recovery its own generous ceiling from the moment the
                // listener accepts connections.
                state->deadline =
                    Clock::now() + std::chrono::seconds(20);
                Require(preedit() == "가",
                        "restart changed frontend preedit without a key");
                // Exactly one silenced key: the stale session commits its
                // preedit and Space passes through instead of reaching the new
                // session.
                expect_commit("가");
                Require(!send(FcitxKey_space, KEY_SPACE) && preedit().empty(),
                        "stale session must commit cached preedit and forward "
                        "Space");
                state->phase = 1;
                timer->setNextInterval(1'000);
                timer->setOneShot();
                return;
              }
              if (state->phase == 1) {
                // Retry only the first key of a fresh session. It pays for
                // session creation, so under the production IPC deadline it may
                // pass through once. A timed-out first key has no cached
                // preedit to commit, so retrying cannot surprise the frontend.
                if (!send(FcitxKey_x, KEY_R)) {
                  Require(preedit().empty(),
                          "timed-out first key left stale preedit");
                  ++state->retries;
                  Require(Clock::now() < state->deadline,
                          "replacement converter did not recover in the same "
                          "context");
                  timer->setNextInterval(5'000);
                  timer->setOneShot();
                  return;
                }
                Require(preedit() == "ㄱ",
                        "replacement converter lost the onset");
                // A normal key must fit the production budget, but a spike
                // still recovers in place by committing the cached onset once.
                // Hold the reply to reproduce that path deterministically and
                // register the commit the addon will emit.
                auto held = proxy->HoldNextReply();
                expect_commit("ㄱ");
                Require(!send(FcitxKey_k, KEY_K) && preedit().empty(),
                        "held normal key did not commit the cached onset once");
                Require(held->reply_applied_on_server.wait_for(
                            std::chrono::seconds(1)) ==
                            std::future_status::ready,
                        "server did not apply the held normal key");
                held->release.set_value();
                state->phase = 2;
                timer->setNextInterval(1'000);
                timer->setOneShot();
                return;
              }
              if (!send(FcitxKey_x, KEY_R)) {
                Require(preedit().empty(),
                        "timed-out first key left stale preedit");
                ++state->retries;
                Require(Clock::now() < state->deadline,
                        "replacement converter did not recover in the same "
                        "context");
                timer->setNextInterval(5'000);
                timer->setOneShot();
                return;
              }
              Require(preedit() == "ㄱ", "replacement converter lost the onset");
              Require(send(FcitxKey_k, KEY_K) && preedit() == "가",
                      "replacement converter lost the syllable");
              ic->reset();
              std::cout
                  << "PASS converter restart during composition recovers in "
                     "place ("
                  << state->retries << " retries)\n";
              frontend->call<TestFrontend::destroyInputContext>(uuid);
              instance.exit(0);
            });
            return true;
          });
      restart_timer->setOneShot();
      return;
    }
    Require(!send(FcitxKey_r, KEY_R), "key consumed with no server listening");
    Require(std::ofstream(control / "request").good(),
            "could not request a server restart");
    restart_timer = instance.eventLoop().addTimeEvent(
        CLOCK_MONOTONIC, fcitx::now(CLOCK_MONOTONIC), 1'000,
        [&instance, frontend, uuid, ic, control, send, ready = false](
            fcitx::EventSourceTime* timer, uint64_t) mutable {
          Check(instance, [&] {
            if (!ready) {
              ready = std::filesystem::exists(control / "ready");
              timer->setNextInterval(ready ? 150'000 : 10'000);
              timer->setOneShot();
              return;
            }
            Require(send(FcitxKey_r, KEY_R) &&
                        ic->inputPanel().clientPreedit().toString() == "ㄱ",
                    "first key 150 ms after server restart did not compose");
            std::cout << "PASS first key after idle server restart composes\n";
            frontend->call<TestFrontend::destroyInputContext>(uuid);
            instance.exit(0);
          });
          return true;
        });
    restart_timer->setOneShot();
    return;
  }
  if (const char* legacy_layout = std::getenv("MOZC_KO_TEST_LEGACY_LAYOUT")) {
    Require(setting("Layout") == legacy_layout, "legacy layout was not imported");
    set_settings({{"Completion", "False"}});
    fcitx::RawConfig saved;
    fcitx::readAsIni(saved, "conf/mozc-ko.conf");
    const auto saved_layout = saved.get("Layout");
    Require(saved_layout && saved_layout->value() == legacy_layout,
            "imported layout was not written to INI");
    const auto legacy_path =
        std::filesystem::path(std::getenv("MOZC_KO_PROFILE_DIR")) /
        "korean-fcitx5.textproto";
    Require(std::filesystem::remove(legacy_path), "missing legacy test file");
    addon->reloadConfig();
    Require(setting("Layout") == legacy_layout && setting("Completion") == "False" &&
                notifications.messages.empty(),
            "imported layout did not reload from INI");
    std::cout << "PASS legacy layout migrated and reloaded from INI: "
              << legacy_layout << '\n';
    frontend->call<TestFrontend::destroyInputContext>(uuid);
    instance.exit(0);
    return;
  }
  if (const char* bad_config = std::getenv("MOZC_KO_BAD_CONFIG_AT_STARTUP")) {
    Require(setting("Incognito") == "True" &&
                setting("HanjaLearning") == "False" &&
                setting("HistoryPolicy") == "disabled" &&
                !notifications.messages.empty() &&
                notifications.messages.back().find("Started in incognito") !=
                    std::string::npos,
            "unreadable config at startup enabled history or missed notice");
    std::cout << "PASS " << bad_config
              << " config at startup keeps history disabled\n";
    instance.exit(0);
    return;
  }
  Require(setting("HanjaLearning") == "False" && setting("Typo") == "False" &&
              setting("Learning") == "False",
          "legacy settings or conservative defaults were not loaded");

  if (std::getenv("MOZC_KO_TEST_KEY_DEADLINE")) {
    const auto started = Clock::now();
    const bool accepted = send(FcitxKey_r, KEY_R);
    const auto wait = Clock::now() - started;
    Require(!accepted && wait >= std::chrono::milliseconds(13) &&
                wait < std::chrono::milliseconds(60),
            "unresponsive IPC did not pass the key through near the 15 ms deadline");
    std::cout << "PASS unresponsive server honors the default key IPC deadline\n";
    frontend->call<TestFrontend::destroyInputContext>(uuid);
    instance.exit(0);
    return;
  }
  const auto expect_commit = [&](std::string text) {
    frontend->call<TestFrontend::pushCommitExpectation>(std::move(text));
  };
  const auto preedit = [&]() {
    return ic->inputPanel().clientPreedit().toString();
  };
  const auto surrounding = [&](std::string text, unsigned cursor,
                               unsigned anchor) {
    ic->surroundingText().setText(text, cursor, anchor);
    ic->updateSurroundingText();
  };
  const auto ga = [&]() {
    Require(send(FcitxKey_x, KEY_R) && preedit() == "ㄱ",
            "composition did not use the physical R position");
    Require(send(FcitxKey_k, KEY_K) && preedit() == "가",
            "Hangul syllable did not compose");
  };
  if (std::getenv("MOZC_KO_TEST_SWITCH_COMMIT")) {
    ga();
    Require(send(FcitxKey_r, KEY_R) && preedit() == "각",
            "could not form 각 before switching input methods");
    expect_commit("가");
    expect_commit("기");
    std::vector<std::string> commits;
    auto commit_conn = instance.connect<fcitx::Instance::CommitFilter>(
        [&](fcitx::InputContext* target, std::string& text) {
          if (target == ic) {
            commits.push_back(text);
            if (commits.size() == 1) {
              instance.setCurrentInputMethod(ic, "mozc-ko-test-im", true);
            }
          }
        });
    Require(send(FcitxKey_l, KEY_L) && ic->hasFocus() && preedit().empty() &&
                instance.inputMethod(ic) == "mozc-ko-test-im" &&
                commits == std::vector<std::string>{"가", "기"},
            "switch during split commit changed or lost 가기");
    std::cout << "PASS input method switch during split commit delivers 가 before 기\n";
    frontend->call<TestFrontend::destroyInputContext>(uuid);
    instance.exit(0);
    return;
  }
  const auto recover = [&] {
    const auto deadline = Clock::now() + std::chrono::seconds(1);
    while (!send(FcitxKey_r, KEY_R)) {
      Require(Clock::now() < deadline, "IPC health probe did not recover");
      std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
    Require(preedit() == "ㄱ", "server recovery did not start a fresh session");
  };
  if (proxy) {
    ic->setCapabilityFlags(fcitx::CapabilityFlags(Capability::Preedit));
    std::vector<std::string> commits;
    auto commit_conn = instance.connect<fcitx::Instance::CommitFilter>(
        [&](fcitx::InputContext* target, std::string& text) {
          if (target == ic) {
            commits.push_back(text);
          }
        });
    Require(send(FcitxKey_d, KEY_D) && send(FcitxKey_l, KEY_L) &&
                send(FcitxKey_T, KEY_T, fcitx::KeyState::Shift) &&
                preedit() == "있",
            "could not compose 있 before 10 ms spike");
    proxy->DelayNextReply(std::chrono::milliseconds(10));
    for (const auto& key :
         {fcitx::Key(FcitxKey_t, fcitx::KeyStates(), KEY_T + 8),
          fcitx::Key(FcitxKey_m, fcitx::KeyStates(), KEY_M + 8),
          fcitx::Key(FcitxKey_q, fcitx::KeyStates(), KEY_Q + 8),
          fcitx::Key(FcitxKey_s, fcitx::KeyStates(), KEY_S + 8),
          fcitx::Key(FcitxKey_l, fcitx::KeyStates(), KEY_L + 8)}) {
      Require(frontend->call<TestFrontend::sendKeyEvent>(uuid, key, false),
              "10 ms IPC spike broke 있습니 composition");
    }
    const std::string composition =
        std::accumulate(commits.begin(), commits.end(), std::string()) +
        preedit();
    Require(composition == "있습니",
            "10 ms IPC spike lost or duplicated 있습니 composition");
    ic->reset();
    std::cout << "PASS 10 ms IPC spike preserves 있습니 composition under production budget\n";

    ic->setCapabilityFlags(capabilities);
    for (const std::string_view mode : {"direct", "focus", "reset"}) {
      ga();
      auto held = proxy->HoldNextReply();
      auto probe = proxy->HoldNextReply(/*health_probe=*/true);
      expect_commit("가");
      const bool accepted = send(FcitxKey_r, KEY_R);
      Require(!accepted && preedit().empty(),
              "late reply did not commit preedit and pass R");
      Require(held->reply_applied_on_server.wait_for(std::chrono::seconds(1)) ==
                  std::future_status::ready,
              "server did not apply R before reply hold");
      held->release.set_value();
      Require(held->send_epipe.wait_for(std::chrono::seconds(1)) ==
                      std::future_status::ready &&
                  held->send_epipe.get(),
              "late reply did not fail with EPIPE on closed socket");
      Require(probe->reply_applied_on_server.wait_for(std::chrono::seconds(1)) ==
                  std::future_status::ready,
              "server did not answer the health probe");
      if (mode == "focus") {
        ic->focusOut();
        ic->focusIn();
      } else if (mode == "reset") {
        ic->reset();
      }
      for (int i = 0; i < 7; ++i) {
        Require(!send(FcitxKey_r, KEY_R) && preedit().empty(),
                "key touched the server while the health reply was held");
      }
      probe->release.set_value();
      recover();
      Require(send(FcitxKey_k, KEY_K) && preedit() == "가",
              "late reply contaminated the recovered composition");
      ic->reset();
    }
    std::cout << "PASS late reply after server dispatch hits EPIPE and isolates next key, focus, and reset\n";
    frontend->call<TestFrontend::destroyInputContext>(uuid);
    instance.exit(0);
    return;
  }
  const auto han = [&]() {
    Require(send(FcitxKey_g, KEY_G) && send(FcitxKey_k, KEY_K) &&
                send(FcitxKey_s, KEY_S) && preedit() == "한",
            "completion source text");
  };
  const auto candidate = [&](int index) {
    auto list = ic->inputPanel().candidateList();
    Require(list && list->size() > index, "candidate list is missing");
    auto text = list->candidate(index).text().toString();
    return text.substr(0, text.find("  "));
  };

  ga();
  Require(send(FcitxKey_BackSpace, KEY_BACKSPACE) && preedit() == "ㄱ",
          "Backspace did not edit the composition");
  Require(send(FcitxKey_k, KEY_K) && preedit() == "가", "preedit restoration");
  expect_commit("가 ");
  Require(send(FcitxKey_space, KEY_SPACE) && preedit().empty(),
          "Space did not commit Hangul and a space");
  std::cout << "PASS physical positions, composition, Backspace and commit\n";

  ga();
  expect_commit("가");
  Require(send(FcitxKey_Return, KEY_ENTER) && preedit().empty(),
          "first Enter did not commit the preedit without a newline");
  Require(!send(FcitxKey_Return, KEY_ENTER),
          "second Enter should reach the application");
  std::cout << "PASS composing Enter commits and the next Enter passes through\n";

  ga();
  expect_commit("가");
  ic->focusOut();
  ic->focusIn();
  Require(preedit().empty() && !ic->inputPanel().candidateList(),
          "focus-out left composition state live");
  std::cout << "PASS focus-out commits once and clears the session\n";

  ic->reset();
  ga();
  Require(send(FcitxKey_Hangul_Hanja), "Hanja key was not handled");
  const std::string first_hanja = candidate(0);
  Require(first_hanja != "가", "Hanja dictionary result must differ");
  expect_commit(first_hanja);
  auto first_page = ic->inputPanel().candidateList();
  first_page->candidate(0).select(ic);
  Require(preedit().empty() && !ic->inputPanel().candidateList(),
          "mouse selection did not complete Hanja conversion");
  std::cout << "PASS preedit-only Hanja and mouse selection\n";

  ga();
  Require(send(FcitxKey_Hangul_Hanja) && candidate(0) == first_hanja,
          "Hanja candidate was not displayed before Enter");
  expect_commit(first_hanja);
  Require(send(FcitxKey_Return, KEY_ENTER) && preedit().empty() &&
              !ic->inputPanel().candidateList(),
          "Enter did not commit the displayed Hanja candidate");
  Require(!send(FcitxKey_Return, KEY_ENTER),
          "Enter after Hanja commit should reach the application");
  std::cout << "PASS Hanja Enter selects the candidate and the next Enter passes through\n";

  for (const auto cursor : {1u, 2u}) {
    surrounding("🙂가끝", cursor, 3u - cursor);
    Require(send(FcitxKey_Hangul_Hanja), "selection Hanja key");
    Require(candidate(0) == first_hanja, "Hanja selection with UTF-8 prefix");
    expect_commit(first_hanja);
    Require(send(FcitxKey_1, KEY_1), "Hanja numeric selection");
    Require(ic->surroundingText().text() == "🙂가끝",
            "candidate must not fake a host document update");
  }
  std::cout << "PASS Hanja selection with either anchor orientation\n";

  surrounding("🙂가끝", 2, 2);
  Require(send(FcitxKey_Hangul_Hanja), "surrounding Hanja key");
  Require(candidate(0) == first_hanja, "trailing Hangul Hanja result");
  surrounding("🙂가끝", 1, 1);
  Require(
      !send(FcitxKey_Return, KEY_ENTER) && !ic->inputPanel().candidateList(),
      "stale Hanja target accepted after a cursor move");
  std::cout << "PASS Hanja suffix and stale target rejection\n";

  ic->reset();
  surrounding("", 0, 0);
  han();
  const auto completion = candidate(0);
  Require(completion.starts_with("한") && completion != "한",
          "expected a Korean completion");
  expect_commit(completion);
  Require(send(FcitxKey_Tab, KEY_TAB) && preedit() == "한",
          "Tab did not arm the Korean completion");
  Require(send(FcitxKey_Return, KEY_ENTER) && preedit().empty(),
          "Enter did not accept the armed Korean completion");
  std::cout << "PASS Korean completion via IPC\n";

  surrounding("", 0, 0);
  han();
  Require(ic->inputPanel().candidateList() != nullptr,
          "missing Space test offer");
  surrounding("", 0, 0);
  Require(!ic->inputPanel().candidateList(), "old generation remained visible");
  expect_commit("한 ");
  Require(send(FcitxKey_space, KEY_SPACE) && preedit().empty(),
          "stale offer stole the regular Space commit");
  std::cout
      << "PASS re-notified surrounding text preserves plain Space commit\n";

  surrounding("", 0, 0);
  draw = false;
  han();
  Require(candidate(0) != "한", "unread UI offer was not installed");
  // This test-side row access is outside UI dispatch and gives no receipt.
  expect_commit("한");
  Require(!send(FcitxKey_Tab, KEY_TAB) && preedit().empty(),
          "UI that never read the generation accepted Tab");
  draw = true;
  std::cout << "PASS undrawn generation cannot accept Tab\n";

  ic->setCapabilityFlags(capabilities | Capability::NoSpellCheck);
  ga();
  Require(!ic->inputPanel().candidateList(), "plain Tab had a candidate");
  expect_commit("가");
  Require(!send(FcitxKey_Tab, KEY_TAB) && preedit().empty(),
          "plain Tab did not commit before focus navigation");
  ic->setCapabilityFlags(capabilities);
  std::cout << "PASS plain Tab commits before passing through\n";

  surrounding("2026-12-0", 9, 9);
  Require(!send(FcitxKey_3, KEY_3) && !ic->inputPanel().candidateList(),
          "date candidates appeared before the raw digit reached the app");
  surrounding("2026-12-03", 10, 10);
  const auto date = candidate(0);
  Require(date != "2026-12-03", "expected a date rewrite");
  expect_commit(date);
  Require(send(FcitxKey_Tab, KEY_TAB), "date rewrite did not arm Tab");
  Require(send(FcitxKey_Return, KEY_ENTER),
          "date rewrite did not accept the armed Tab");
  std::cout << "PASS date rewrite waits for client text\n";

  surrounding("2026-12-0 2026-12-03", 9, 9);
  Require(!send(FcitxKey_3, KEY_3), "raw date digit should pass to the app");
  surrounding("2026-12-03 2026-12-03", 10, 10);
  Require(candidate(0) == date, "first date did not produce its offer");
  auto stale_date = ic->inputPanel().candidateList();
  surrounding("2026-12-03 2026-12-03", 21, 21);
  stale_date->candidate(0).select(ic);
  Require(!ic->inputPanel().candidateList() && !send(FcitxKey_Tab, KEY_TAB),
          "stale date offer accepted at the duplicate date");
  std::cout << "PASS date range invalidates on a move to identical text\n";

  ic->reset();
  surrounding("기존", 0, 0);
  han();
  expect_commit("한 ");
  Require(send(FcitxKey_space, KEY_SPACE), "Space must commit Hangul");
  surrounding("한 기존", 2, 2);
  Require(!ic->inputPanel().candidateList() && !send(FcitxKey_Tab, KEY_TAB),
          "next word would be glued to existing text");
  surrounding("", 0, 0);
  han();
  expect_commit("한 ");
  Require(send(FcitxKey_space, KEY_SPACE) && !ic->inputPanel().candidateList(),
          "next word appeared before Space reached the app");
  surrounding("한 ", 2, 2);
  const auto next_word = candidate(0);
  expect_commit(next_word);
  Require(send(FcitxKey_Tab, KEY_TAB), "Tab did not arm the next word");
  Require(send(FcitxKey_Return, KEY_ENTER),
          "could not accept next word after verified space");
  std::cout << "PASS next word requires confirmed space and a right boundary\n";

  ic->reset();
  ic->setCapabilityFlags(fcitx::CapabilityFlags(Capability::Preedit));
  expect_commit("있");
  expect_commit("습");
  for (const auto& key :
       {fcitx::Key(FcitxKey_d, fcitx::KeyStates(), KEY_D + 8),
        fcitx::Key(FcitxKey_l, fcitx::KeyStates(), KEY_L + 8),
        fcitx::Key(FcitxKey_T, fcitx::KeyState::Shift, KEY_T + 8),
        fcitx::Key(FcitxKey_t, fcitx::KeyStates(), KEY_T + 8),
        fcitx::Key(FcitxKey_m, fcitx::KeyStates(), KEY_M + 8),
        fcitx::Key(FcitxKey_q, fcitx::KeyStates(), KEY_Q + 8),
        fcitx::Key(FcitxKey_s, fcitx::KeyStates(), KEY_S + 8),
        fcitx::Key(FcitxKey_l, fcitx::KeyStates(), KEY_L + 8)}) {
    Require(frontend->call<TestFrontend::sendKeyEvent>(uuid, key, false),
            "multi-syllable completion source");
  }
  Require(preedit() == "니" && !ic->inputPanel().candidateList(),
          "unreplaceable completion was shown");
  expect_commit("니");
  Require(!send(FcitxKey_Tab, KEY_TAB) && preedit().empty(),
          "completion without surrounding text stole Tab");
  ic->reset();
  ga();
  Require(send(FcitxKey_Hangul_Hanja) && candidate(0) == first_hanja,
          "preedit-only Hanja requires no surrounding text");
  ic->reset();
  ic->setCapabilityFlags(capabilities);
  std::cout
      << "PASS missing surrounding text preserves Tab and preedit-only Hanja\n";

  for (const auto anchor : {0u, 1u}) {
    surrounding("가\u0301", 1, anchor);
    Require(!send(FcitxKey_Hangul_Hanja) && !ic->inputPanel().candidateList(),
            "Hanja could split a combining sequence");
  }
  std::string overlong;
  for (int i = 0; i < 97; ++i) {
    overlong += "가";
  }
  surrounding(overlong, 97, 97);
  Require(!send(FcitxKey_Hangul_Hanja),
          "Hanja accepted a truncated Hangul suffix");
  surrounding("가", 2, 2);
  Require(send(FcitxKey_Hangul_Hanja) && candidate(0) == first_hanja,
          "complete NFD grapheme did not match its NFC reading");
  ic->reset();
  std::cout
      << "PASS grapheme boundaries, NFD reading and overlong Hanja checks\n";

  surrounding("", 0, 0);
  han();
  Require(ic->inputPanel().candidateList() != nullptr, "missing visible offer");
  ic->inputPanel().setCandidateList(nullptr);
  expect_commit("한");
  Require(!send(FcitxKey_Tab, KEY_TAB) && preedit().empty(),
          "invisible candidate stole Tab");
  ic->reset();
  han();
  Require(ic->inputPanel().candidateList() != nullptr,
          "missing sensitive test offer");
  ic->setCapabilityFlags(capabilities | Capability::Sensitive);
  Require(!ic->inputPanel().candidateList() && preedit().empty(),
          "candidate or preedit remained immediately after protection");
  for (const auto flag :
       {Capability::Sensitive, Capability::Password, Capability::Url,
        Capability::Email, Capability::Number, Capability::Digit,
        Capability::Dialable}) {
    ic->setCapabilityFlags(capabilities | flag);
    Require(!send(FcitxKey_g, KEY_G) && !send(FcitxKey_Hangul_Hanja) &&
                !ic->inputPanel().candidateList() && preedit().empty(),
            "protected field consumed input or displayed candidates");
  }
  ic->setCapabilityFlags(capabilities);
  std::cout
      << "PASS hidden and protected candidates lose selection immediately\n";

  for (const auto flag : {Capability::Password, Capability::Disable}) {
    surrounding("", 0, 0);
    han();
    Require(ic->inputPanel().candidateList() != nullptr,
            "missing offer before capability-triggered deactivation");
    // The test frontend aborts if deactivation commits unannounced text.
    ic->setCapabilityFlags(capabilities | flag);
    Require(preedit().empty() && !ic->inputPanel().candidateList(),
            "protected deactivation did not discard preedit and candidates");
    ic->setCapabilityFlags(capabilities);
  }
  std::cout << "PASS Password and Disable discard preedit on deactivation\n";

  set_settings({{"HanjaLearning", "True"}});
  ic->reset();
  const auto history =
      std::filesystem::path(std::getenv("MOZC_KO_PROFILE_DIR")) /
      "hanja-history.db";
  surrounding("가", 1, 1);
  Require(send(FcitxKey_Hangul_Hanja), "Hanja learning source");
  const auto learned = candidate(1);
  expect_commit(learned);
  Require(send(FcitxKey_2, KEY_2) && !std::filesystem::exists(history),
          "history written without a confirmed edit");
  ic->setCapabilityFlags(capabilities | Capability::Sensitive);
  ic->setCapabilityFlags(capabilities);
  surrounding(learned, 1, 1);
  Require(!std::filesystem::exists(history),
          "history write survived a protection change");

  surrounding("가", 1, 1);
  Require(send(FcitxKey_Hangul_Hanja) && candidate(1) == learned,
          "unconfirmed choice changed Hanja ranking");
  expect_commit(learned);
  Require(send(FcitxKey_2, KEY_2), "Hanja learning acceptance");
  surrounding(learned, 1, 1);
  for (int attempt = 0; attempt < 50 && !std::filesystem::exists(history);
       ++attempt) {
    std::this_thread::sleep_for(std::chrono::milliseconds(2));
  }
  Require(std::filesystem::exists(history), "confirmed edit was not learned");
  std::cout << "PASS learning waits for the client and expires on protection\n";

  set_settings({{"RightAltToggles", "False"}, {"Completion", "False"}});
  ic->reset();
  Require(!send(FcitxKey_Alt_R, KEY_RIGHTALT), "Right Alt setting ignored");
  ga();
  expect_commit("가");
  Require(send(FcitxKey_Hangul), "internal Korean toggle");
  Require(!send(FcitxKey_a, KEY_A) && preedit().empty(),
          "direct mode did not pass raw input");
  ic->focusOut();
  ic->focusIn();
  Require(!send(FcitxKey_r, KEY_R), "focus regain reset the direct mode");
  ic->reset();
  Require(!send(FcitxKey_r, KEY_R), "reset changed the direct mode");
  const auto repeat = fcitx::KeyStates(fcitx::KeyState::Repeat);
  send(FcitxKey_Hangul, KEY_HANGEUL, repeat);
  Require(!send(FcitxKey_r, KEY_R), "repeat changed the direct mode");
  std::cout << "PASS direct mode survives focus changes, reset and repeat\n";
  surrounding("gksrmf", 6, 6);
  const auto repair_modifiers =
      fcitx::KeyStates(fcitx::KeyState::Ctrl) | fcitx::KeyState::Shift;
  Require(
      send(FcitxKey_F12, KEY_F12, repair_modifiers) && candidate(0) == "한글",
      "mode repair did not offer Hangul");
  expect_commit("한글");
  Require(send(FcitxKey_Tab, KEY_TAB), "mode repair did not arm Tab");
  Require(send(FcitxKey_Return, KEY_ENTER),
          "mode repair did not accept the armed Tab");
  Require(send(FcitxKey_Hangul), "could not return to Korean mode");
  std::cout << "PASS direct-mode repair via surrounding text\n";
  Require(send(FcitxKey_r, KEY_R) && preedit() == "ㄱ",
          "missing preedit before layout change");
  expect_commit("ㄱ");
  set_settings({{"Layout", "세벌식 390"}});
  Require(preedit().empty(), "old composition did not finish at layout change");
  Require(send(FcitxKey_4, KEY_4) && preedit() == "ㅛ",
          "Sebeolsik 390 layout setting ignored");
  ic->reset();
  set_settings({{"Layout", "두벌식"}, {"Completion", "False"}});
  std::cout << "PASS settings reload, Sebeolsik and direct-mode pass-through\n";

  const char* config_home = std::getenv("XDG_CONFIG_HOME");
  Require(config_home, "missing isolated Fcitx config home");
  const auto layouts =
      std::filesystem::path(config_home) / "mozc-ko" / "layouts";
  fcitx::RawConfig description;
  addon->getConfig()->dumpDescription(description);
  const auto* choice = description.valueByPath("Settings/CustomLayout/Enum/1");
  const auto* tooltip = description.valueByPath("Settings/CustomLayout/Tooltip");
  Require(
      choice && *choice == "demo" && tooltip &&
          tooltip->find("keymap_bad.textproto") != std::string::npos &&
          tooltip->find("no effective key mappings") != std::string::npos &&
          tooltip->find("text exceeds 8192 UTF-8 bytes") != std::string::npos,
      "Fcitx config did not list the validated layout and diagnostics");
  fcitx::RawConfig edited;
  edited.setValueByPath("CustomLayout", "demo");
  addon->setConfig(edited);
  for (int input = 0; input < 10; ++input) {
    const auto other_uuid =
        frontend->call<TestFrontend::createInputContext>("fresh");
    auto* other = instance.inputContextManager().findByUUID(other_uuid);
    Require(other, "missing fresh input context");
    other->setCapabilityFlags(capabilities);
    ic->focusOut();
    other->focusIn();
    instance.setCurrentInputMethod(other, "mozc-ko", true);
    Require(frontend->call<TestFrontend::sendKeyEvent>(
                other_uuid,
                fcitx::Key(FcitxKey_r, fcitx::KeyStates(), KEY_R + 8), false) &&
                other->inputPanel().clientPreedit().toString() == "ㄴ",
            "first key in a new context did not use the preloaded layout");
    other->reset();
    other->focusOut();
    frontend->call<TestFrontend::destroyInputContext>(other_uuid);
    ic->focusIn();
  }
  std::cout
      << "PASS first keys use the preloaded layout in 10 fresh contexts\n";

  Require(
      send(FcitxKey_r, KEY_R) && send(FcitxKey_k, KEY_K) && preedit() == "나",
      "Fcitx layout selection did not reach the server");
  expect_commit("나" + std::string(8192, 'x'));
  Require(send(FcitxKey_f, KEY_F) && preedit().empty(),
          "8192-byte text mapping did not commit with existing preedit");
  std::cout << "PASS 8192-byte text mapping commits existing preedit\n";

  edited.setValueByPath("CustomLayout", "old");
  addon->setConfig(edited);
  ic->reset();
  Require(
      send(FcitxKey_s, KEY_S) && send(FcitxKey_s, KEY_S) && preedit() == "ᄔᅠ",
      "imported libhangul layout lost the old repeated initial");
  expect_commit("ᄔᅠ");
  Require(send(FcitxKey_Return, KEY_ENTER) && preedit().empty(),
          "imported old initial did not commit");
  std::cout << "PASS imported libhangul old layout types a repeated initial\n";

  edited.setValueByPath("CustomLayout", "demo");
  addon->setConfig(edited);
  ic->reset();
  const auto replaced = layouts / "keymap_demo.textproto";
  std::filesystem::remove(replaced);
  Require(mkfifo(replaced.c_str(), 0600) == 0,
          "could not replace layout with FIFO");
  const auto deadline = Clock::now() + std::chrono::seconds(2);
  do {
    ic->reset();
    Require(send(FcitxKey_r, KEY_R) && (preedit() == "ㄴ" || preedit() == "ㄱ"),
            "first key passed through during layout reload");
    if (preedit() == "ㄱ") break;
    std::this_thread::sleep_for(std::chrono::milliseconds(8));
  } while (Clock::now() < deadline);
  Require(preedit() == "ㄱ", "layout reload did not fall back from FIFO");
  std::cout
      << "PASS first key stays consumed during reload and FIFO fallback\n";

  edited.setValueByPath("CustomLayout", "empty");
  addon->setConfig(edited);
  ic->reset();
  ga();
  std::cout << "PASS keyless layout falls back to built-in composition\n";

  const auto custom_config_path =
      std::filesystem::path(config_home) / "fcitx5/conf/mozc-ko.conf";
  {
    fcitx::RawConfig raw;
    addon->getConfig()->save(raw);
    raw.setValueByPath("CustomLayout", std::string(8192, 'x'));
    const auto close_file = [](FILE* fd) { std::fclose(fd); };
    std::unique_ptr<FILE, decltype(close_file)> file(
        std::fopen(custom_config_path.c_str(), "wb"), close_file);
    Require(file && fcitx::writeAsIni(raw, file.get()),
            "could not write test INI");
  }
  addon->reloadConfig();
  ic->reset();
  ga();
  std::cout << "PASS oversized layout ID in INI falls back within IPC limit\n";
  ic->reset();
  edited.setValueByPath("CustomLayout", "@settings");
  addon->setConfig(edited);

  set_settings({{"Layout", "신세벌식 P2"}, {"Typo", "True"}});
  Require(send(FcitxKey_j, KEY_J) && send(FcitxKey_t, KEY_T) &&
              send(FcitxKey_e, KEY_E) && preedit() == "엽",
          "Shin Sebeolsik P2 layout setting ignored");
  ic->reset();
  set_settings({{"Layout", "신세벌식 2012"}});
  Require(send(FcitxKey_j, KEY_J) && send(FcitxKey_e, KEY_E) &&
              send(FcitxKey_e, KEY_E) && preedit() == "엽",
          "Shin Sebeolsik 2012 layout setting ignored");
  ic->reset();
  set_settings({{"Layout", "갈마들이 공세벌식 3-2014"},
                {"Order", "Fill empty positions (모아치기)"}});
  Require(send(FcitxKey_f, KEY_F) && send(FcitxKey_s, KEY_S) &&
              send(FcitxKey_m, KEY_M) && preedit() == "한",
          "Sebeolsik 3-2014 or FILL layout setting ignored");
  ic->reset();
  std::cout << "PASS all three alternating layouts activate through INI settings\n";
  set_settings({{"Layout", "두벌식 옛한글"},
                {"Order", "Layout default"}, {"Typo", "False"}});
  Require(send(FcitxKey_K, KEY_K, fcitx::KeyState::Shift) && preedit() == "ᅟᆞ",
          "old-Hangul Dubeolsik did not produce araea");
  ic->reset();
  set_settings({{"Layout", "두벌식"},
                {"CommitIsolatedJamo", "Conjoining jamo (with fillers)"}});
  Require(send(FcitxKey_r, KEY_R) && preedit() == "ㄱ",
          "commit-jamo setting altered preedit");
  expect_commit("ᄀᅠ");
  set_settings({{"BackspaceBySyllable", "On"}});
  ga();
  Require(send(FcitxKey_BackSpace, KEY_BACKSPACE) && preedit().empty(),
          "live composition switch did not change Backspace");
  std::cout << "PASS live layout and engine changes use the old commit policy\n";

  set_settings({{"BackspaceBySyllable", "Layout default"},
                {"CommitIsolatedJamo", "Same as while typing"},
                {"Completion", "True"}});
  surrounding("", 0, 0);
  han();
  Require(ic->inputPanel().candidateList() != nullptr,
          "missing completion before live update");
  set_settings({{"Completion", "False"}});
  Require(!ic->inputPanel().candidateList() && preedit() == "한",
          "disabling completion left a stale offer or cleared preedit");
  expect_commit("한");
  Require(send(FcitxKey_Return, KEY_ENTER) && preedit().empty(),
          "Enter after changing completion failed to commit plain Hangul");
  std::cout << "PASS Enter confirms the composition after disabling completion\n";
  surrounding("", 0, 0);
  han();
  Require(send(FcitxKey_BackSpace, KEY_BACKSPACE) &&
              send(FcitxKey_s, KEY_S) && !ic->inputPanel().candidateList(),
          "disabled completion returned in the existing session");
  set_settings({{"Completion", "True"},
                {"RightCtrlConverts", "False"},
                {"Incognito", "True"}});
  Require(!send(FcitxKey_Control_R, KEY_RIGHTCTRL) &&
              !ic->inputPanel().candidateList() && preedit() == "한",
          "disabled Right Ctrl touched the active composition");
  Require(send(FcitxKey_BackSpace, KEY_BACKSPACE) &&
              send(FcitxKey_s, KEY_S) && !ic->inputPanel().candidateList(),
          "incognito mode generated suggestions in the existing session");
  Require(send(FcitxKey_Hangul_Hanja) && ic->inputPanel().candidateList(),
          "incognito disabled explicit Hanja conversion");
  ic->reset();
  std::cout << "PASS live suggestion, privacy and Right Ctrl changes\n";


  set_settings({{"Completion", "False"},
                {"NoSpaceMode", "True"},
                {"Learning", "True"},
                {"Incognito", "False"}});
  constexpr std::string_view no_space_keys = "dhsmfskfTlrkwhgdkdy";
  const auto send_no_space_key = [&](char c) {
    const bool upper = c >= 'A' && c <= 'Z';
    const auto sym = static_cast<fcitx::KeySym>(
        FcitxKey_a + (upper ? c - 'A' : c - 'a'));
    send(sym, 0, upper ? fcitx::KeyStates(fcitx::KeyState::Shift)
                       : fcitx::KeyStates());
  };
  const auto type_no_space_until_space = [&] {
    size_t keys_used = 0;
    std::string shown;
    for (const char c : no_space_keys) {
      ++keys_used;
      send_no_space_key(c);
      shown = preedit();
      if (shown.find(' ') != std::string::npos) break;
    }
    return std::pair{shown, keys_used};
  };
  const auto type_no_space_keys = [&](size_t count) {
    for (const char c : no_space_keys) {
      if (count-- == 0) break;
      send_no_space_key(c);
    }
    return preedit();
  };
  const auto space_count = [](std::string_view text) {
    return std::count(text.begin(), text.end(), ' ');
  };
  const auto undo_automatic_space = [&] {
    const auto [spaced, keys_used] = type_no_space_until_space();
    Require(spaced.find(' ') != std::string::npos,
            "no-space preview did not insert an automatic space");
    const size_t spaces = space_count(spaced);
    Require(send(FcitxKey_BackSpace, KEY_BACKSPACE) &&
                space_count(preedit()) == spaces - 1,
            "first Backspace did not remove only the automatic space");
    expect_commit(preedit());
    Require(send(FcitxKey_Return, KEY_ENTER), "no-space correction commit");
    return std::pair{spaces, keys_used};
  };
  ic->reset();
  const auto [learned_spaces, boundary_keys] = undo_automatic_space();
  ic->reset();
  undo_automatic_space();
  ic->reset();
  const std::string learned_boundary = type_no_space_keys(boundary_keys);
  Require(space_count(learned_boundary) < learned_spaces,
          "repeated boundary correction was not learned");
  ic->reset();
  set_settings({{"NoSpaceMode", "False"}, {"Learning", "False"}});
  std::cout << "PASS no-space preview undo and boundary learning through IPC\n";

  const std::pair<std::string, std::string> persisted[] = {
      {"Layout", "세벌식 최종 옛한글"},
      {"RightAltToggles", "True"},
      {"RightCtrlConverts", "False"},
      {"Order", "Fill empty positions (모아치기)"},
      {"IsolatedJamo", "Conjoining jamo (with fillers)"},
      {"CommitIsolatedJamo", "Compatibility jamo (ㄱ)"},
      {"MoveFinal", "Off"},
      {"TenseByDoubleStroke", "On"},
      {"CompoundFinalByStrokes", "Off"},
      {"CompoundVowelByStrokes", "Off"},
      {"NonChoseongCombine", "On"},
      {"LoneVowelTakesFinal", "On"},
      {"BackspaceBySyllable", "Layout default"},
      {"Completion", "False"},
      {"NextWord", "False"},
      {"Typo", "True"},
      {"Number", "False"},
      {"Date", "False"},
      {"Emoji", "False"},
      {"Repair", "False"},
      {"Spacing", "False"},
      {"Learning", "True"},
      {"HanjaLearning", "False"},
      {"HistoryPolicy", "hanja-read-only"},
      {"Incognito", "True"},
  };
  fcitx::RawConfig raw;
  for (const auto& [name, value] : persisted) {
    raw.setValueByPath(name, value);
  }
  addon->setConfig(raw);
  const std::filesystem::path config_path =
      std::filesystem::path(std::getenv("XDG_CONFIG_HOME")) /
      "fcitx5/conf/mozc-ko.conf";
  fcitx::RawConfig saved;
  fcitx::readAsIni(saved, "conf/mozc-ko.conf");
  Require(saved.get("HistoryPolicy") &&
              saved.get("HistoryPolicy")->value() == "hanja-read-only",
          "history policy display label was persisted");
  saved.setValueByPath("HistoryPolicy", "Read existing Hanja history only");
  Require(fcitx::safeSaveAsIni(saved, "conf/mozc-ko.conf"),
          "could not seed legacy history policy");
  const auto backup = config_path.parent_path() / "mozc-ko-test-backup.conf";
  std::filesystem::rename(config_path, backup);
  addon->reloadConfig();
  Require(setting("Layout") == "두벌식",
          "missing INI did not fall back to the legacy config");
  std::filesystem::rename(backup, config_path);
  addon->reloadConfig();
  for (const auto& [name, value] : persisted) {
    Require(setting(name) == value, "saved setting did not round trip: " + name);
  }
  Require(send(FcitxKey_J, KEY_J, fcitx::KeyState::Shift) &&
              preedit() == "ᅌᅠ",
          "old-Hangul Sebeolsik or isolated-jamo setting ignored");
  ic->reset();

  std::filesystem::rename(config_path, backup);
  const auto expect_failed_reload = [&] {
    const auto notice_count = notifications.messages.size();
    addon->reloadConfig();
    for (const auto& [name, value] : persisted) {
      Require(setting(name) == value, "failed reload changed setting: " + name);
    }
    Require(notifications.messages.size() == notice_count + 1 &&
                notifications.messages.back().starts_with("Could not reload"),
            "failed reload missed notice");
  };

  // Use a complete file whose values would disable privacy if a malformed
  // line were ignored, then test a valid-looking but incomplete snapshot.
  saved.setValueByPath("Incognito", "False");
  saved.setValueByPath("HanjaLearning", "True");
  saved.setValueByPath("HistoryPolicy", "enabled");
  Require(fcitx::safeSaveAsIni(saved, "conf/mozc-ko.conf"),
          "could not seed a complete config");
  std::ofstream corrupt(config_path, std::ios::app);
  corrupt << "[\nIncognito True\nHanjaLearning False\nHistoryPolicy disabled\n";
  corrupt.close();
  Require(corrupt.good(), "could not write malformed config");
  expect_failed_reload();
  std::cout << "PASS malformed INI reload preserves privacy settings\n";

  saved.setValueByPath("Incognito", "Tru");
  Require(fcitx::safeSaveAsIni(saved, "conf/mozc-ko.conf"),
          "could not seed invalid privacy value");
  expect_failed_reload();
  std::cout << "PASS invalid INI value preserves privacy settings\n";

  saved.remove("Incognito");
  Require(fcitx::safeSaveAsIni(saved, "conf/mozc-ko.conf"),
          "could not seed partial config");
  expect_failed_reload();
  std::cout << "PASS partial INI reload preserves privacy settings\n";

  std::filesystem::remove(config_path);
  std::filesystem::create_directory(config_path);
  expect_failed_reload();
  std::cout << "PASS failed reload preserves privacy settings\n";
  const auto notice_count = notifications.messages.size();
  bool failed = false;
  try {
    set_settings({{"Layout", "두벌식"}});
  } catch (const fcitx::dbus::MethodCallError&) {
    failed = true;
  }
  Require(failed && setting("Layout") == "세벌식 최종 옛한글" &&
              notifications.messages.size() == notice_count + 1 &&
              notifications.messages.back().starts_with(
                  "Could not save Mozc Korean settings."),
          "failed save applied a setting or missed its desktop notification");
  std::filesystem::remove(config_path);
  std::filesystem::rename(backup, config_path);
  std::cout << "PASS Fcitx config round trip and failed-save isolation\n";

  Require(std::filesystem::remove(config_path),
          "could not restore legacy configuration defaults");
  addon->reloadConfig();
  set_settings({{"Completion", "False"}, {"HanjaLearning", "True"}});
  ga();
  Require(send(FcitxKey_r, KEY_R) && preedit() == "각",
          "no-space setting changed syllable composition");
  expect_commit("가");
  Require(send(FcitxKey_k, KEY_K) && preedit() == "가",
          "Linux retained a no-space segment");
  expect_commit("가 ");
  Require(send(FcitxKey_space, KEY_SPACE) && preedit().empty(),
          "Linux did not use the standard Space path");
  std::cout << "PASS Linux keeps ordinary composition after resetting settings\n";

  const char* server_env = std::getenv("MOZC_KO_TEST_SERVER_PID");
  Require(server_env, "missing isolated server process ID");
  const pid_t server = std::stoi(server_env);
  set_settings({{"CommitIsolatedJamo", "Conjoining jamo (with fillers)"}});
  Require(send(FcitxKey_r, KEY_R) && preedit() == "ㄱ",
          "missing compatibility preedit before interrupted layout change");
  PauseServer(server);
  expect_commit("ᄀᅠ");
  set_settings({{"Layout", "세벌식 390"}});
  Require(preedit().empty() && !kill(server, SIGCONT),
          "layout change did not finish the old composition");
  std::this_thread::sleep_for(std::chrono::milliseconds(20));
  set_settings({{"Layout", "두벌식"},
                {"CommitIsolatedJamo", "Same as while typing"}});
  std::cout << "PASS layout change without IPC commits the old jamo form\n";

  ga();
  expect_commit("가");
  PauseServer(server);
  const auto paused = Clock::now();
  const bool consumed = send(FcitxKey_space, KEY_SPACE);
  const auto wait = Clock::now() - paused;
  const auto burst = Clock::now();
  for (int i = 0; i < 7; ++i) {
    Require(!send(FcitxKey_r, KEY_R) && preedit().empty(),
            "stalled IPC swallowed a subsequent key or restored preedit");
  }
  const auto burst_wait = Clock::now() - burst;
  const int resume_result = kill(server, SIGCONT);
  Require(
      resume_result == 0 && !consumed && preedit().empty() &&
          wait < std::chrono::milliseconds(60) &&
          burst_wait < std::chrono::milliseconds(50),
      "unresponsive IPC failed to commit preedit and pass Space within budget");
  recover();
  ic->reset();
  std::cout << "PASS stalled IPC commits preedit, forwards Space and recovers ("
            << std::chrono::duration<double, std::milli>(wait).count()
            << " ms first key, "
            << std::chrono::duration<double, std::micro>(burst_wait).count()
            << " us for seven following keys)\n";

  ga();
  expect_commit("가");
  PauseServer(server);
  const bool accepted_physical = send(FcitxKey_r, KEY_R);
  Require(!kill(server, SIGCONT) && !accepted_physical && preedit().empty(),
          "unresponsive IPC lost preedit or swallowed the physical key");
  recover();
  ic->reset();
  std::cout << "PASS stalled IPC preserves preedit and forwards a physical key\n";

  ga();
  expect_commit("가");
  int filter_commits = 0;
  {
    auto commit_conn = instance.connect<fcitx::Instance::CommitFilter>(
        [&](fcitx::InputContext* target, std::string&) {
          if (target == ic) {
            ++filter_commits;
            target->focusOut();
          }
        });
    PauseServer(server);
    const bool accepted_reentrant = send(FcitxKey_r, KEY_R);
    Require(!kill(server, SIGCONT) && !accepted_reentrant && !ic->hasFocus() &&
                preedit().empty() && filter_commits == 1,
            "synchronous focus-out during deadline commit duplicated preedit");
  }
  ic->focusIn();
  recover();
  Require(send(FcitxKey_k, KEY_K) && preedit() == "가",
          "could not compose after focus-out fallback");
  expect_commit("가");
  expect_commit("기");
  Require(send(FcitxKey_r, KEY_R) && preedit() == "각",
          "could not form 각 before split commit");
  {
    auto commit_conn = instance.connect<fcitx::Instance::CommitFilter>(
        [&](fcitx::InputContext* target, std::string&) {
          if (target == ic) {
            target->focusOut();
          }
        });
    Require(send(FcitxKey_l, KEY_L) && !ic->hasFocus() &&
                preedit().empty(),
            "focus-out during split commit did not clear preedit");
  }
  ic->focusIn();
  ic->reset();
  std::cout << "PASS focus-out during split commit delivers 가 before 기\n";

  constexpr int kPairs = 100;
  std::vector<double> samples;
  samples.reserve(2 * kPairs);
  int timeouts = 0;
  const auto send_warm_key = [&](fcitx::KeySym sym, unsigned evdev) {
    const auto start = Clock::now();
    const bool accepted = send(sym, evdev);
    samples.push_back(
        std::chrono::duration<double, std::micro>(Clock::now() - start).count());
    timeouts += !accepted;
    return accepted;
  };
  for (int i = 0; i < kPairs; ++i) {
    if (send_warm_key(FcitxKey_r, KEY_R)) {
      send_warm_key(FcitxKey_BackSpace, KEY_BACKSPACE);
    }
  }
  std::sort(samples.begin(), samples.end());
  const auto percentile = [&](size_t percent) {
    return samples[(samples.size() * percent + 99) / 100 - 1];
  };
  const double mean =
      std::accumulate(samples.begin(), samples.end(), 0.0) / samples.size();
  std::cout << "Warm key-to-Fcitx latency: mean " << mean << ", p95 "
            << percentile(95) << ", p99 " << percentile(99) << " us ("
            << samples.size() << " keys, " << timeouts
            << " timeout pass-throughs)\n";
  Require(timeouts == 0, "warm input did not accept every key");
  std::cout << "PASS warm input accepted every key\n";

  ic->reset();
  const auto* clear_config = addon->getSubConfig("clear-history");
  Require(clear_config, "missing history clearing dialog");
  fcitx::RawConfig clear;
  clear_config->save(clear);
  addon->setSubConfig("clear-history", clear);
  Require(std::filesystem::exists(history),
          "history was cleared without confirmation");
  surrounding("가", 1, 1);
  Require(send(FcitxKey_Hangul_Hanja) && candidate(0) == learned,
          "learned Hanja should rank first before clearing");
  auto old_hanja = ic->inputPanel().candidateList();
  clear.setValueByPath("Confirmed", "True");
  notifications.on_message = [&, addon, frontend, ic, uuid, old_hanja,
                               history, learned, clear, server] {
    Check(instance, [&] {
      Require(notifications.messages.back() == "Korean history was cleared." &&
                  !std::filesystem::exists(history) &&
                  !ic->inputPanel().candidateList(),
              "clear did not remove history and offers or missed notice");
      old_hanja->candidate(0).select(ic);
      Require(!std::filesystem::exists(history),
              "stale selection recreated the cleared history");
      Require(frontend->call<TestFrontend::sendKeyEvent>(
                  uuid, fcitx::Key(FcitxKey_Hangul_Hanja), false),
              "could not reopen Hanja after clearing");
      const auto choices = ic->inputPanel().candidateList();
      Require(choices && choices->size() > 1 &&
                  choices->candidate(1).text().toString().starts_with(learned),
              "Hanja still ranks using the cleared history");
      ic->reset();
      std::cout << "PASS confirmed history clear removes learned ranking and offers\n";

      PauseServer(server);
      const auto started = Clock::now();
      addon->setSubConfig("clear-history", clear);
      Require(Clock::now() - started < std::chrono::milliseconds(200),
              "history clear blocked the Fcitx event thread");
      const size_t count = notifications.messages.size();
      auto key_processed = std::make_shared<bool>(false);
      notifications.on_message = [&, frontend, uuid, count, server, started,
                                  key_processed] {
        Check(instance, [&] {
          Require(!kill(server, SIGCONT) &&
                      notifications.messages.size() == count + 1 &&
                      notifications.messages.back().find("Could not confirm") == 0 &&
                      Clock::now() - started >= std::chrono::milliseconds(400) &&
                      *key_processed,
                  "stalled history clear did not report failure");
          frontend->call<TestFrontend::destroyInputContext>(uuid);
          std::cout << "PASS stalled history clear reports failure asynchronously\n";
          instance.exit(0);
        });
      };
      instance.eventDispatcher().schedule([&, frontend, uuid, count,
                                             key_processed] {
        Check(instance, [&] {
          Require(!frontend->call<TestFrontend::sendKeyEvent>(
                      uuid, fcitx::Key(FcitxKey_r, fcitx::KeyStates(), KEY_R + 8),
                      false) &&
                      notifications.messages.size() == count,
                  "Fcitx did not process a key while history clear was pending");
          *key_processed = true;
          std::cout << "PASS key processing continues during history clear\n";
        });
      });
    });
  };
  addon->setSubConfig("clear-history", clear);
  Require(!ic->inputPanel().candidateList(), "clear left a live offer");
}

}  // namespace

int main(int argc, char** argv) {
  std::cout << std::unitbuf;
  std::unique_ptr<IpcRaceProxy> proxy;
  if (std::getenv("MOZC_KO_TEST_IPC_RACE")) {
    const char* real_dir = std::getenv("MOZC_KO_PROFILE_DIR");
    Require(real_dir, "missing MOZC_KO_PROFILE_DIR for IPC race test");
    const std::filesystem::path proxy_dir =
        std::filesystem::path(real_dir).parent_path() / "mozc-proxy";
    proxy = std::make_unique<IpcRaceProxy>(real_dir, proxy_dir);
    setenv("MOZC_KO_PROFILE_DIR", proxy_dir.c_str(), 1);
  }
  TestUiFactory ui;
  TestNotificationsFactory notifications;
  TestKeyboardFactory keyboard;
  fcitx::StaticAddonRegistry dbus_registry{{"notifications", &notifications},
                                           {"keyboard", &keyboard}};
  fcitx::StaticAddonRegistry registry{{"mozc-ko-test-ui", &ui},
                                      {"notifications", &notifications}};
  fcitx::Instance instance(argc, argv);
  std::unique_ptr<fcitx::EventSourceTime> restart_timer;
  if (std::getenv("MOZC_KO_TEST_CONFIG_DBUS")) {
    instance.addonManager().registerDefaultLoader(&dbus_registry);
    return instance.exec();
  }
  instance.addonManager().registerDefaultLoader(&registry);
  instance.eventDispatcher().schedule([&] {
    Check(instance,
          [&] { Run(instance, ui.draw, notifications, proxy.get(), restart_timer); });
  });
  return instance.exec();
}
