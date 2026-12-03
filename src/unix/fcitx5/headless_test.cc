// Copyright 2026, mozc-ko contributors.
// SPDX-License-Identifier: BSD-3-Clause

#include <linux/input-event-codes.h>

#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <stdexcept>
#include <string>
#include <string_view>

#include "fcitx-module/testfrontend/testfrontend_public.h"
#include "fcitx-utils/eventdispatcher.h"
#include "fcitx-utils/key.h"
#include "fcitx/addoninstance.h"
#include "fcitx/addonmanager.h"
#include "fcitx/candidatelist.h"
#include "fcitx/inputcontext.h"
#include "fcitx/inputcontextmanager.h"
#include "fcitx/inputpanel.h"
#include "fcitx/instance.h"
#include "fcitx/surroundingtext.h"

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

void Run(fcitx::Instance& instance) {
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
    Require(ic->surroundingText().text() == "🙂끝",
            "did not delete exactly the selected Unicode character");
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
  Require(send(FcitxKey_g, KEY_G) && send(FcitxKey_k, KEY_K) &&
              send(FcitxKey_s, KEY_S) && preedit() == "한",
          "completion source text");
  const auto completion = candidate(0);
  Require(completion.starts_with("한") && completion != "한",
          "expected a Korean completion");
  expect_commit(completion);
  Require(send(FcitxKey_Tab, KEY_TAB) && preedit().empty(),
          "Tab did not accept Korean completion");
  std::cout << "PASS Korean completion via IPC\n";

  surrounding("2026-12-0", 9, 9);
  Require(!send(FcitxKey_3, KEY_3), "raw date digit should pass to the app");
  const auto date = candidate(0);
  Require(date != "2026-12-03", "expected a date rewrite");
  surrounding("2026-12-03", 10, 10);
  expect_commit(date);
  Require(send(FcitxKey_Tab, KEY_TAB) && ic->surroundingText().text().empty(),
          "date rewrite did not replace the raw date");
  std::cout << "PASS raw date suggestion and document replacement\n";

  ic->setCapabilityFlags(capabilities | Capability::Password);
  ic->reset();
  Require(send(FcitxKey_g, KEY_G) && send(FcitxKey_k, KEY_K) &&
              send(FcitxKey_s, KEY_S) && !ic->inputPanel().candidateList(),
          "protected field displayed suggestions");
  Require(send(FcitxKey_Hangul_Hanja) && !ic->inputPanel().candidateList(),
          "protected field displayed Hanja conversion");
  ic->reset();
  ic->setCapabilityFlags(capabilities);
  std::cout << "PASS protected context suppresses candidate UI\n";

  SetSettings("right_alt_toggles: false\ncompletion: false\n");
  ic->reset();
  Require(!send(FcitxKey_Alt_R, KEY_RIGHTALT), "Right Alt setting ignored");
  ga();
  expect_commit("가");
  Require(send(FcitxKey_Hangul), "internal Korean toggle");
  Require(!send(FcitxKey_a, KEY_A) && preedit().empty(),
          "direct mode did not pass raw input");
  surrounding("gksrmf", 6, 6);
  const auto repair_modifiers =
      fcitx::KeyStates(fcitx::KeyState::Ctrl) | fcitx::KeyState::Shift;
  Require(
      send(FcitxKey_F12, KEY_F12, repair_modifiers) && candidate(0) == "한글",
      "mode repair did not offer Hangul");
  expect_commit("한글");
  Require(send(FcitxKey_Tab, KEY_TAB) && ic->surroundingText().text().empty(),
          "mode repair did not replace the original text");
  Require(send(FcitxKey_Hangul), "could not return to Korean mode");
  std::cout << "PASS direct-mode repair via surrounding text\n";
  SetSettings("layout: SEBEOLSIK_390\ncompletion: false\n");
  ic->reset();
  Require(send(FcitxKey_4, KEY_4) && preedit() == "ㅛ",
          "Sebeolsik 390 layout setting ignored");
  ic->reset();
  SetSettings("completion: false\n");
  std::cout << "PASS settings reload, Sebeolsik and direct-mode pass-through\n";

  const auto start = Clock::now();
  constexpr int kEvents = 100;
  for (int i = 0; i < kEvents; ++i) {
    Require(send(FcitxKey_r, KEY_R) && send(FcitxKey_BackSpace, KEY_BACKSPACE),
            "warm IPC timing loop lost a key");
  }
  const double microseconds =
      std::chrono::duration<double, std::micro>(Clock::now() - start).count();
  std::cout << "Warm key-to-Fcitx mean: " << microseconds / (2 * kEvents)
            << " us (" << 2 * kEvents << " keys)\n";

  ic->reset();
  frontend->call<TestFrontend::destroyInputContext>(uuid);
}

}  // namespace

int main(int argc, char** argv) {
  std::cout << std::unitbuf;
  fcitx::Instance instance(argc, argv);
  instance.addonManager().registerDefaultLoader(nullptr);
  instance.eventDispatcher().schedule([&] {
    try {
      Run(instance);
      instance.exit(0);
    } catch (const std::exception& error) {
      std::cerr << "FAIL " << error.what() << '\n';
      instance.exit(1);
    }
  });
  return instance.exec();
}
