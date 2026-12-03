// Copyright 2026, mozc-ko contributors.
// SPDX-License-Identifier: BSD-3-Clause

#include <linux/input-event-codes.h>
#include <signal.h>
#include <sys/stat.h>

#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

#include "fcitx-config/configuration.h"
#include "fcitx-config/rawconfig.h"
#include "fcitx-module/notifications/notifications_public.h"
#include "fcitx-module/testfrontend/testfrontend_public.h"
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

void SetSettings(std::string_view text) {
  const char* profile = std::getenv("MOZC_KO_PROFILE_DIR");
  Require(profile, "missing isolated test profile");
  const std::filesystem::path dir(profile);
  std::ofstream file(dir / "korean-fcitx5.textproto");
  file << text;
  Require(file.good(), "could not write test settings");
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
  uint32_t sendNotification(const std::string&, uint32_t, const std::string&,
                            const std::string&, const std::string& body,
                            const std::vector<std::string>&, int32_t,
                            fcitx::NotificationActionCallback,
                            fcitx::NotificationClosedCallback) {
    std::cout << "Test desktop notification: " << body << '\n';
    return 1;
  }

  FCITX_ADDON_EXPORT_FUNCTION(Notifications, sendNotification);
};

class TestNotificationsFactory final : public fcitx::AddonFactory {
 public:
  fcitx::AddonInstance* create(fcitx::AddonManager*) override {
    return new Notifications;
  }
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

void Run(fcitx::Instance& instance, bool& draw) {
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

  const auto send = [&](fcitx::KeySym sym, unsigned evdev = 0,
                        fcitx::KeyStates states = fcitx::KeyStates()) {
    return frontend->call<TestFrontend::sendKeyEvent>(
        uuid, fcitx::Key(sym, states, evdev ? evdev + 8 : 0), false);
  };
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
  Require(send(FcitxKey_Tab, KEY_TAB) && preedit().empty(),
          "Tab did not accept Korean completion");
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
  Require(send(FcitxKey_Tab, KEY_TAB), "date rewrite did not accept Tab");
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
  Require(send(FcitxKey_Tab, KEY_TAB),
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

  SetSettings("hanja_learning: true\n");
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

  SetSettings("right_alt_toggles: false\ncompletion: false\n");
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
  Require(send(FcitxKey_Tab, KEY_TAB), "mode repair did not accept Tab");
  Require(send(FcitxKey_Hangul), "could not return to Korean mode");
  std::cout << "PASS direct-mode repair via surrounding text\n";
  SetSettings("layout: SEBEOLSIK_390\ncompletion: false\n");
  ic->reset();
  Require(send(FcitxKey_4, KEY_4) && preedit() == "ㅛ",
          "Sebeolsik 390 layout setting ignored");
  ic->reset();
  SetSettings("completion: false\n");
  std::cout << "PASS settings reload, Sebeolsik and direct-mode pass-through\n";

  const char* config_home = std::getenv("XDG_CONFIG_HOME");
  Require(config_home, "missing isolated Fcitx config home");
  const auto layouts =
      std::filesystem::path(config_home) / "mozc-ko" / "layouts";
  auto* addon = instance.addonManager().addon("mozc-ko", true);
  Require(addon && addon->getConfig(), "missing Mozc Korean Fcitx config");
  fcitx::RawConfig description;
  addon->getConfig()->dumpDescription(description);
  const auto* choice = description.valueByPath("AddonConfig/Layout/Enum/1");
  const auto* tooltip = description.valueByPath("AddonConfig/Layout/Tooltip");
  Require(
      choice && *choice == "demo" && tooltip &&
          tooltip->find("keymap_bad.textproto") != std::string::npos &&
          tooltip->find("no effective key mappings") != std::string::npos &&
          tooltip->find("text exceeds 8192 UTF-8 bytes") != std::string::npos,
      "Fcitx config did not list the validated layout and diagnostics");
  fcitx::RawConfig edited;
  edited.setValueByPath("Layout", "demo");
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

  edited.setValueByPath("Layout", "old");
  addon->setConfig(edited);
  ic->reset();
  Require(
      send(FcitxKey_s, KEY_S) && send(FcitxKey_s, KEY_S) && preedit() == "ᄔᅠ",
      "imported libhangul layout lost the old repeated initial");
  expect_commit("ᄔᅠ");
  Require(send(FcitxKey_Return, KEY_ENTER) && preedit().empty(),
          "imported old initial did not commit");
  std::cout << "PASS imported libhangul old layout types a repeated initial\n";

  edited.setValueByPath("Layout", "demo");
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

  edited.setValueByPath("Layout", "empty");
  addon->setConfig(edited);
  ic->reset();
  ga();
  std::cout << "PASS keyless layout falls back to built-in composition\n";

  const auto config_path =
      std::filesystem::path(config_home) / "fcitx5/conf/mozc-ko.conf";
  {
    std::ofstream config(config_path);
    config << "Layout=" << std::string(8192, 'x') << '\n';
    Require(config.good(), "could not write oversized layout setting");
  }
  SetSettings("completion: false\ncustom_layout_id: \"old\"\n");
  addon->reloadConfig();
  ic->reset();
  ga();
  std::cout << "PASS oversized layout ID in INI falls back within IPC limit\n";
  ic->reset();
  edited.setValueByPath("Layout", "@settings");
  addon->setConfig(edited);

  SetSettings("completion: false\nno_space_mode: true\n");
  ic->reset();
  ga();
  Require(send(FcitxKey_r, KEY_R) && preedit() == "각",
          "no-space setting changed syllable composition");
  expect_commit("가");
  Require(send(FcitxKey_k, KEY_K) && preedit() == "가",
          "Linux retained a no-space segment");
  expect_commit("가 ");
  Require(send(FcitxKey_space, KEY_SPACE) && preedit().empty(),
          "Linux did not use the standard Space path");
  std::cout
      << "PASS Linux keeps ordinary composition with no-space configured\n";

  ga();
  expect_commit("가");
  const char* server_env = std::getenv("MOZC_KO_TEST_SERVER_PID");
  Require(server_env, "missing isolated server process ID");
  const pid_t server = std::stoi(server_env);
  Require(!kill(server, SIGSTOP), "could not pause isolated server");
  const auto paused = Clock::now();
  const bool consumed = send(FcitxKey_space, KEY_SPACE);
  const auto wait = Clock::now() - paused;
  const int resume_result = kill(server, SIGCONT);
  Require(
      resume_result == 0 && !consumed && preedit().empty() &&
          wait < std::chrono::milliseconds(40),
      "unresponsive IPC failed to commit preedit and pass Space within budget");
  std::this_thread::sleep_for(std::chrono::milliseconds(20));
  ga();
  ic->reset();
  std::cout << "PASS stalled IPC commits preedit, forwards Space and recovers ("
            << std::chrono::duration<double, std::milli>(wait).count()
            << " ms)\n";

  const auto start = Clock::now();
  constexpr int kEvents = 100;
  int sent = 0;
  int pass_through = 0;
  for (int i = 0; i < kEvents; ++i) {
    ++sent;
    if (!send(FcitxKey_r, KEY_R)) {
      ++pass_through;
      continue;
    }
    ++sent;
    if (!send(FcitxKey_BackSpace, KEY_BACKSPACE)) {
      ++pass_through;
    }
  }
  const double microseconds =
      std::chrono::duration<double, std::micro>(Clock::now() - start).count();
  std::cout << "Warm key-to-Fcitx mean: " << microseconds / sent << " us ("
            << sent << " keys, " << pass_through << " timeout pass-throughs)\n";

  ic->reset();
  frontend->call<TestFrontend::destroyInputContext>(uuid);
}

}  // namespace

int main(int argc, char** argv) {
  std::cout << std::unitbuf;
  TestUiFactory ui;
  TestNotificationsFactory notifications;
  TestKeyboardFactory keyboard;
  fcitx::StaticAddonRegistry registry{{"mozc-ko-test-ui", &ui},
                                      {"notifications", &notifications},
                                      {"keyboard", &keyboard}};
  fcitx::Instance instance(argc, argv);
  instance.addonManager().registerDefaultLoader(&registry);
  if (std::getenv("MOZC_KO_TEST_CONFIG_DBUS")) return instance.exec();
  instance.eventDispatcher().schedule([&] {
    try {
      Run(instance, ui.draw);
      instance.exit(0);
    } catch (const std::exception& error) {
      std::cerr << "FAIL " << error.what() << '\n';
      instance.exit(1);
    }
  });
  return instance.exec();
}
