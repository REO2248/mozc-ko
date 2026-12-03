// Copyright 2026, mozc-ko contributors.
// SPDX-License-Identifier: BSD-3-Clause

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <iterator>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>

#include "absl/time/time.h"
#include "fcitx-utils/capabilityflags.h"
#include "fcitx-utils/utf8.h"
#include "fcitx/addonfactory.h"
#include "fcitx/addoninstance.h"
#include "fcitx/addonmanager.h"
#include "fcitx/candidatelist.h"
#include "fcitx/event.h"
#include "fcitx/inputcontext.h"
#include "fcitx/inputcontextmanager.h"
#include "fcitx/inputcontextproperty.h"
#include "fcitx/inputmethodengine.h"
#include "fcitx/inputpanel.h"
#include "fcitx/instance.h"
#include "fcitx/surroundingtext.h"
#include "fcitx/text.h"
#include "ipc/ipc.h"
#include "unix/fcitx5/key_event.h"
#include "unix/fcitx5/korean_ipc.h"
#include "unix/fcitx5/korean_ipc.pb.h"

namespace mozc::fcitx5ko {
namespace {

using Capability = fcitx::CapabilityFlag;

bool Exchange(const Request& request, Response& response) {
  const char* path = std::getenv("MOZC_KO_SERVER");
  const std::string_view server =
      path ? path : "/usr/local/lib/mozc-ko/mozc_server";
  if (!server.starts_with('/')) {
    return false;
  }
  IPCClient client(kEndpoint, server);
  std::string reply;
  return client.Connected() &&
         client.Call(request.SerializeAsString(), &reply,
                     absl::Milliseconds(50)) &&
         response.ParseFromString(reply) && response.session_id() != 0 &&
         (request.operation() == Request::OPEN ||
          request.session_id() == response.session_id());
}

size_t CharacterCount(std::string_view text) {
  return text.empty() ? 0 : fcitx::utf8::lengthValidated(text);
}

struct Document {
  std::string text;
  unsigned int cursor;
  unsigned int anchor;
  bool selected() const { return cursor != anchor; }
  bool operator==(const Document&) const = default;
};

std::optional<Document> ReadDocument(fcitx::InputContext& ic) {
  const auto flags = ic.capabilityFlags();
  const auto& surrounding = ic.surroundingText();
  if (!flags.test(Capability::SurroundingText) ||
      flags.testAny(Capability::PasswordOrSensitive) ||
      flags.test(Capability::Disable) || !surrounding.isValid()) {
    return std::nullopt;
  }
  const std::string& text = surrounding.text();
  const auto cursor = surrounding.cursor();
  const auto anchor = surrounding.anchor();
  const size_t count = CharacterCount(text);
  if (count == fcitx::utf8::INVALID_LENGTH ||
      std::max(cursor, anchor) > count) {
    return std::nullopt;
  }
  const size_t end = std::max(cursor, anchor);
  // A conjoining Hangul syllable can use three Unicode code points.
  constexpr size_t kMaxCharacters = 3 * kMaxReadingCharacters;
  const size_t begin = cursor == anchor ? end - std::min(end, kMaxCharacters)
                                        : std::min(cursor, anchor);
  if (end - begin > kMaxCharacters) {
    return std::nullopt;
  }
  const auto first =
      begin == 0 ? text.begin() : fcitx::utf8::nextNChar(text.begin(), begin);
  const auto last =
      end == begin ? first : fcitx::utf8::nextNChar(first, end - begin);
  return Document{std::string(first, last), cursor, anchor};
}

bool IsHangul(uint32_t ch) {
  return (ch >= 0xac00 && ch <= 0xd7a3) || (ch >= 0x1100 && ch <= 0x11ff) ||
         (ch >= 0x3131 && ch <= 0x318e);
}

std::string_view HangulSuffix(std::string_view text) {
  auto first = text.begin();
  for (auto it = text.begin(); it != text.end();) {
    const bool hangul = IsHangul(fcitx::utf8::getChar(it, text.end()));
    it = fcitx::utf8::nextChar(it);
    if (!hangul) {
      first = it;
    }
  }
  return {first, text.end()};
}

std::string_view RepairSuffix(std::string_view text) {
  constexpr std::string_view kNonToken = " \t\n\r";
  const auto end_of_separator = text.find_last_of(kNonToken);
  return end_of_separator == std::string_view::npos
             ? text
             : text.substr(end_of_separator + 1);
}

struct Deletion {
  int offset = 0;
  unsigned int size = 0;
};

std::optional<Deletion> Replacement(std::string_view original,
                                    std::string_view preedit,
                                    const std::optional<Document>& document) {
  if (!original.ends_with(preedit)) {
    return std::nullopt;
  }
  original.remove_suffix(preedit.size());
  if (original.empty()) {
    return document && document->selected() ? std::nullopt
                                            : std::optional(Deletion{});
  }
  if (!document) {
    return std::nullopt;
  }
  const size_t length = CharacterCount(original);
  if (length == fcitx::utf8::INVALID_LENGTH) {
    return std::nullopt;
  }
  if (document->selected()) {
    if (!preedit.empty() || document->text != original) {
      return std::nullopt;
    }
    return Deletion{
        document->cursor > document->anchor ? -static_cast<int>(length) : 0,
        static_cast<unsigned int>(length)};
  }
  if (!std::string_view(document->text).ends_with(original)) {
    return std::nullopt;
  }
  return Deletion{-static_cast<int>(length), static_cast<unsigned int>(length)};
}

struct State : fcitx::InputContextProperty {
  uint64_t id = 0;
  uint64_t revision = 0;
  bool active = true;
  bool has_candidates = false;
  bool hanja = false;
  std::string preedit;
  std::optional<Document> hanja_target;
};

class Addon;

class Candidate final : public fcitx::CandidateWord {
 public:
  Candidate(fcitx::Text text, Addon& addon, uint64_t session_id,
            uint64_t revision, int index)
      : fcitx::CandidateWord(std::move(text)),
        addon_(addon),
        session_id_(session_id),
        revision_(revision),
        index_(index) {}

  void select(fcitx::InputContext* ic) const override;

 private:
  Addon& addon_;
  uint64_t session_id_;
  uint64_t revision_;
  int index_;
};

class Addon final : public fcitx::InputMethodEngineV2 {
 public:
  explicit Addon(fcitx::Instance& instance)
      : instance_(instance), profile_ready_(ConfigureProfile()) {
    instance_.inputContextManager().registerProperty("mozc-ko", &factory_);
  }

  void keyEvent(const fcitx::InputMethodEntry&,
                fcitx::KeyEvent& event) override {
    Key key;
    if (!profile_ready_ || !TranslateKey(event, key)) {
      return;
    }
    const auto sym = event.rawKey().sym();
    char digit = 0;
    if (key.kind() == Key::PHYSICAL) {
      if (sym >= FcitxKey_0 && sym <= FcitxKey_9) {
        digit = static_cast<char>(sym);
      } else if (sym >= FcitxKey_KP_0 && sym <= FcitxKey_KP_9) {
        digit = static_cast<char>(sym - FcitxKey_KP_0 + '0');
      }
    }
    if (Send(*event.inputContext(), std::move(key), digit)) {
      event.filterAndAccept();
    }
  }

  void reset(const fcitx::InputMethodEntry&,
             fcitx::InputContextEvent& event) override {
    auto& ic = *event.inputContext();
    Close(ic, GetState(ic));
  }

  void deactivate(const fcitx::InputMethodEntry& entry,
                  fcitx::InputContextEvent& event) override {
    auto& ic = *event.inputContext();
    auto& state = GetState(ic);
    const auto flags = ic.capabilityFlags();
    const bool switching =
        event.type() == fcitx::EventType::InputContextSwitchInputMethod &&
        ic.hasFocus();
    // Fcitx commits client preedit at focus-out. Panel-only preedit is ours.
    const bool owns_focus_out_commit =
        event.type() == fcitx::EventType::InputContextFocusOut &&
        !flags.test(Capability::Preedit);
    if ((switching || owns_focus_out_commit) && !state.preedit.empty()) {
      ic.commitString(state.preedit);
    }
    reset(entry, event);
  }

  std::string subModeLabelImpl(const fcitx::InputMethodEntry&,
                               fcitx::InputContext& ic) override {
    return GetState(ic).active ? "한" : "A";
  }

  void Select(fcitx::InputContext& ic, uint64_t session_id, uint64_t revision,
              int index) {
    const auto& state = GetState(ic);
    if (!ic.hasFocus() || !state.has_candidates || state.id != session_id ||
        state.revision != revision) {
      return;
    }
    Key key;
    key.set_action(Key::SELECT_NUMBER);
    key.set_candidate_number(index);
    key.set_candidate_revision(revision);
    Send(ic, std::move(key));
  }

 private:
  State& GetState(fcitx::InputContext& ic) {
    return *ic.propertyFor(&factory_);
  }

  void Close(fcitx::InputContext& ic, State& state) {
    if (state.id) {
      Request request;
      request.set_operation(Request::CLOSE);
      request.set_session_id(state.id);
      Response ignored;
      Exchange(request, ignored);
    }
    state.id = 0;
    state.revision = 0;
    state.active = true;
    state.has_candidates = false;
    state.hanja = false;
    state.preedit.clear();
    state.hanja_target.reset();
    ic.inputPanel().reset();
    ic.updatePreedit();
    ic.updateUserInterface(fcitx::UserInterfaceComponent::InputPanel);
  }

  bool Send(fcitx::InputContext& ic, Key key, char digit = 0) {
    auto& state = GetState(ic);
    const auto flags = ic.capabilityFlags();
    if (flags.test(Capability::Disable)) {
      if (state.id) {
        Close(ic, state);
      }
      return false;
    }
    const bool sensitive = flags.testAny(Capability::PasswordOrSensitive);
    key.set_sensitive(sensitive);
    key.set_show_suggestions(!sensitive &&
                             !flags.test(Capability::NoSpellCheck));

    std::optional<Document> document;
    const bool candidate_key =
        key.action() != Key::NONE || key.kind() == Key::ENTER;
    const bool reading_key = key.kind() == Key::HANJA ||
                             key.kind() == Key::RIGHT_CTRL ||
                             key.kind() == Key::REPAIR;
    const bool number_key = digit && state.active && state.preedit.empty() &&
                            key.show_suggestions();
    if (state.hanja || (state.has_candidates && candidate_key) || reading_key ||
        number_key) {
      document = ReadDocument(ic);
    }
    if (state.hanja && document != state.hanja_target) {
      if (key.candidate_revision() || !state.preedit.empty()) {
        Close(ic, state);
        return false;
      }
      key.set_discard_candidates(true);
    }
    if (document && reading_key) {
      if (document->selected() && !state.preedit.empty()) {
        key.set_sensitive(true);
      } else {
        const std::string_view text = document->text;
        const auto reading = document->selected()        ? text
                             : key.kind() == Key::REPAIR ? RepairSuffix(text)
                                                         : HangulSuffix(text);
        key.set_selected(document->selected());
        if (reading.size() <= kMaxDocumentBytes) {
          key.set_document_text(reading);
        }
      }
    }

    if (number_key && document && !document->selected()) {
      const auto token = RepairSuffix(document->text);
      if (token.size() < kMaxDocumentBytes) {
        key.set_number_token(std::string(token) + digit);
      }
    }

    Request request;
    Response response;
    if (!state.id) {
      request.set_operation(Request::OPEN);
      if (!Exchange(request, response)) {
        return false;
      }
      state.id = response.session_id();
    }
    request.set_operation(Request::KEY);
    request.set_session_id(state.id);
    *request.mutable_key() = std::move(key);
    if (!Exchange(request, response)) {
      // An interrupted request might have mutated the server. Drop it without
      // replay and start a fresh session at the next press.
      if (!state.preedit.empty() && !sensitive && ic.hasFocus()) {
        ic.commitString(state.preedit);
      }
      state.id = 0;
      Close(ic, state);
      return false;
    }

    if (response.has_original()) {
      auto deletion = Replacement(response.original(), state.preedit, document);
      if (!deletion || sensitive) {
        // Keep already typed Hangul if the client cannot safely replace it.
        if (!state.preedit.empty() && !sensitive) {
          ic.commitString(state.preedit);
        }
        Close(ic, state);
        return response.consumed();
      }
      if (deletion->size) {
        ic.deleteSurroundingText(deletion->offset, deletion->size);
        ic.surroundingText().deleteText(deletion->offset, deletion->size);
      }
    }

    if (!response.commit().empty()) {
      ic.commitString(response.commit());
    }
    if (response.acknowledge()) {
      Request ack;
      ack.set_operation(Request::ACKNOWLEDGE);
      ack.set_session_id(state.id);
      ack.set_revision(response.revision());
      Response ignored;
      Exchange(ack, ignored);
    }
    if (response.hanja() &&
        (!state.hanja || request.key().discard_candidates())) {
      state.hanja_target = std::move(document);
    }
    if (!response.hanja()) {
      state.hanja_target.reset();
    }
    state.hanja = response.hanja();
    if (state.active != response.active()) {
      state.active = response.active();
      ic.updateUserInterface(fcitx::UserInterfaceComponent::StatusArea);
    }
    state.revision = response.revision();
    Present(ic, state, response);
    return response.consumed();
  }

  void Present(fcitx::InputContext& ic, State& state,
               const Response& response) {
    const bool preedit_changed = state.preedit != response.preedit();
    const bool has_candidates = response.candidates_size() != 0;
    if (!preedit_changed && !state.has_candidates && !has_candidates) {
      return;
    }

    state.preedit = response.preedit();
    auto& panel = ic.inputPanel();
    panel.reset();
    if (!state.preedit.empty()) {
      fcitx::Text text(state.preedit, fcitx::TextFormatFlag::Underline);
      text.setCursor(static_cast<int>(state.preedit.size()));
      const auto flags = ic.capabilityFlags();
      if (flags.test(Capability::Preedit)) {
        panel.setClientPreedit(text);
      } else if (!flags.testAny(Capability::PasswordOrSensitive)) {
        panel.setPreedit(text);
      }
    }
    if (has_candidates) {
      auto list = std::make_unique<fcitx::CommonCandidateList>();
      list->setPageSize(kPageSize);
      list->setLabels({"1", "2", "3", "4", "5", "6", "7", "8", "9"});
      for (int i = 0; i < response.candidates_size(); ++i) {
        const auto& row = response.candidates(i);
        std::string label = row.text();
        if (!row.annotation().empty()) {
          label.append("  ").append(row.annotation());
        }
        list->append<Candidate>(fcitx::Text(std::move(label)), *this, state.id,
                                response.revision(), i);
      }
      list->setGlobalCursorIndex(response.cursor());
      panel.setCandidateList(std::move(list));
    }
    state.has_candidates = has_candidates;
    if (preedit_changed) {
      ic.updatePreedit();
    }
    ic.updateUserInterface(fcitx::UserInterfaceComponent::InputPanel);
  }

  fcitx::Instance& instance_;
  const bool profile_ready_;
  fcitx::FactoryFor<State> factory_{
      [](fcitx::InputContext&) { return new State; }};
};

void Candidate::select(fcitx::InputContext* ic) const {
  // Select can replace the list and destroy this Candidate synchronously.
  addon_.Select(*ic, session_id_, revision_, index_);
}

class Factory final : public fcitx::AddonFactory {
 public:
  fcitx::AddonInstance* create(fcitx::AddonManager* manager) override {
    return new Addon(*manager->instance());
  }
};

}  // namespace
}  // namespace mozc::fcitx5ko

FCITX_ADDON_FACTORY(mozc::fcitx5ko::Factory)
