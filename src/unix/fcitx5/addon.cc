// Copyright 2026, mozc-ko contributors.
// SPDX-License-Identifier: BSD-3-Clause

#include <bitset>
#include <cerrno>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

#include "absl/cleanup/cleanup.h"
#include "base/system_util.h"
#include "fcitx-config/iniparser.h"
#include "fcitx-module/notifications/notifications_public.h"
#include "fcitx-utils/capabilityflags.h"
#include "fcitx-utils/dbus/objectvtable.h"
#include "fcitx-utils/event.h"
#include "fcitx-utils/eventdispatcher.h"
#include "fcitx-utils/fs.h"
#include "fcitx-utils/log.h"
#include "fcitx-utils/standardpath.h"
#include "fcitx-utils/stringutils.h"
#include "fcitx-utils/unixfd.h"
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
#include "fcitx/userinterfacemanager.h"
#include "google/protobuf/text_format.h"
#include "hangul/user_layouts.h"
#include "protocol/config.pb.h"
#include "unix/fcitx5/document.h"
#include "unix/fcitx5/key_event.h"
#include "unix/fcitx5/korean_ipc.h"
#include "unix/fcitx5/korean_ipc.pb.h"
#include "unix/fcitx5/settings.h"

namespace mozc::fcitx5ko {

namespace {
constexpr char kSaveError[] =
    "Could not save Mozc Korean settings. Check permissions for "
    "fcitx5/conf/mozc-ko.conf in your configuration directory.";
}  // namespace

namespace {

using Capability = fcitx::CapabilityFlag;
constexpr uint64_t kHealthProbeIntervalUs = 25'000;

// An empty result means a file could not be opened or was not a regular file.
// A successful result with no descriptor means that the path did not exist.
std::optional<fcitx::StandardPathFile> OpenSettingsFile(
    const std::string& path) {
  const int fd = open(path.c_str(), O_RDONLY | O_CLOEXEC | O_NONBLOCK);
  if (fd < 0) {
    struct stat info;
    if (errno == ENOENT && lstat(path.c_str(), &info) != 0 && errno == ENOENT) {
      return fcitx::StandardPathFile{};
    }
    return std::nullopt;
  }
  fcitx::StandardPathFile file(fd, path);
  struct stat info;
  if (fstat(fd, &info) != 0 || !S_ISREG(info.st_mode)) {
    return std::nullopt;
  }
  return file;
}

std::optional<std::string> ReadSettingsText(FILE* input) {
  constexpr size_t kMaxSettingsBytes = 65536;
  std::string text(kMaxSettingsBytes + 1, '\0');
  text.resize(std::fread(text.data(), 1, text.size(), input));
  if (std::ferror(input) || text.size() > kMaxSettingsBytes ||
      text.find('\0') != std::string::npos) {
    return std::nullopt;
  }
  return text;
}

// A layout-only INI from the custom layout addon overlays the legacy textproto.
bool ParseSettingsIni(std::string_view text, Settings& settings,
                      std::optional<std::string>& legacy_layout) {
  // SaveSettings writes flat options. Fcitx's general-purpose INI reader
  // silently skips malformed lines, which could turn missing values into
  // defaults that enable history.
  fcitx::RawConfig raw;
  while (!text.empty()) {
    const size_t newline = text.find('\n');
    const auto line = fcitx::stringutils::trimView(text.substr(0, newline));
    text.remove_prefix(newline == text.npos ? text.size() : newline + 1);
    if (line.empty() || line.starts_with('#')) {
      continue;
    }
    const size_t separator = line.find('=');
    if (separator == line.npos) {
      return false;
    }
    const std::string name(fcitx::stringutils::trimView(line.substr(0, separator)));
    const auto value = fcitx::stringutils::unescapeForValue(
        fcitx::stringutils::trimView(line.substr(separator + 1)));
    if (!value || name.empty() || name.starts_with('[') ||
        name.find('/') != name.npos || raw.get(name)) {
      return false;
    }
    raw.setValueByPath(name, *value);
  }

  if (const auto layout = raw.get("Layout"); layout && raw.subItemsSize() == 1) {
    if (layout->value() == kUseSettingsFile ||
        hangul::IsValidUserLayoutId(layout->value())) {
      legacy_layout = layout->value();
      return true;
    }
    return false;
  }
  if (!raw.get("CustomLayout")) {
    raw.setValueByPath("CustomLayout", kUseSettingsFile);
  }

  // Validate the entire snapshot, including values the configuration loader
  // would silently replace with defaults. Accept old history policy labels.
  const auto history = raw.get("HistoryPolicy");
  HistoryPolicy policy;
  if (!history || !HistoryPolicyMarshaller::Parse(policy, *history)) {
    return false;
  }
  fcitx::DefaultMarshaller<HistoryPolicy>{}.marshall(*history, policy);
  settings.load(raw);
  fcitx::RawConfig canonical;
  settings.save(canonical);
  return canonical == raw;
}

std::optional<Settings> ReadLegacySettings() {
  Settings settings;
  const std::string path =
      SystemUtil::GetUserProfileDirectory() + "/korean-fcitx5.textproto";
  auto file = OpenSettingsFile(path);
  if (!file) return std::nullopt;
  if (!file->isValid()) return settings;
  auto input = fcitx::fs::openFD(*file, "rb");
  if (!input) return std::nullopt;
  const auto text = ReadSettingsText(input.get());
  config::KoreanConfig korean;
  if (!text || !google::protobuf::TextFormat::ParseFromString(*text, &korean)) {
    return std::nullopt;
  }
  if (!hangul::IsValidUserLayoutId(korean.custom_layout_id())) {
    korean.clear_custom_layout_id();
  }
  settings.Import(korean);
  return settings;
}

std::optional<Settings> ReadSettings() {
  Settings settings;
  std::optional<fcitx::StandardPathFile> file(std::in_place);
  fcitx::StandardPath::global().scanDirectories(
      fcitx::StandardPath::Type::PkgConfig,
      [&](const std::string& dir, bool) {
        file = OpenSettingsFile(dir + "/" + kSettingsPath);
        return file && !file->isValid();
      });
  if (!file) {
    return std::nullopt;
  }
  if (!file->isValid()) return ReadLegacySettings();
  auto input = fcitx::fs::openFD(*file, "rb");
  if (!input) return std::nullopt;
  const auto text = ReadSettingsText(input.get());
  std::optional<std::string> legacy_layout;
  if (!text || !ParseSettingsIni(*text, settings, legacy_layout)) {
    return std::nullopt;
  }
  if (!legacy_layout) {
    if (!hangul::IsValidUserLayoutId(*settings.custom_layout)) {
      settings.custom_layout.setValue(kUseSettingsFile);
    }
    return settings;
  }
  auto legacy = ReadLegacySettings();
  if (legacy && *legacy_layout != kUseSettingsFile) {
    legacy->custom_layout.setValue(*legacy_layout);
  }
  return legacy;
}

bool SaveSettings(const Settings& settings) {
  fcitx::RawConfig raw;
  settings.save(raw);
  auto file = fcitx::StandardPath::global().openUserTemp(
      fcitx::StandardPath::Type::PkgConfig, kSettingsPath);
  if (!file.isValid()) {
    return false;
  }
  // Fcitx5 5.1.12's safeSaveAsIni cannot report a failed final rename.
  absl::Cleanup remove_temp = [&file] { file.removeTemp(); };
  fcitx::UnixFD fd(file.fd());
  auto output = fcitx::fs::openFD(fd, "wb");
  if (!output || !fcitx::writeAsIni(raw, output.get()) ||
      std::fflush(output.get()) != 0 || fsync(file.fd()) != 0 ||
      std::fclose(output.release()) != 0 ||
      std::rename(file.tempPath().c_str(), file.path().c_str()) != 0) {
    return false;
  }
  close(file.release());
  return true;
}

[[noreturn]] void ReportConfigError(const char* message) {
  throw fcitx::dbus::MethodCallError("org.freedesktop.DBus.Error.Failed", message);
}

class PresentedCandidateList final : public fcitx::CommonCandidateList {
 public:
  void BeginPresentation() { presenting_ = true; }
  void EndPresentation() { presenting_ = false; }

  bool Presented(int row) const {
    return row >= 0 && row < kPageSize && presented_.test(row);
  }

  const fcitx::CandidateWord& candidate(int row) const override {
    RecordRow(row);
    return fcitx::CommonCandidateList::candidate(row);
  }

  const fcitx::CandidateWord& candidateFromAll(int row) const override {
    RecordRow(row);
    return fcitx::CommonCandidateList::candidateFromAll(row);
  }

 private:
  void RecordRow(int row) const {
    if (presenting_ && row >= 0 && row < kPageSize) {
      presented_.set(row);
    }
  }

  bool presenting_ = false;
  mutable std::bitset<kPageSize> presented_;
};

struct Offer {
  Response response;
  std::optional<Document> target;
  std::optional<Document> waiting_from;
  std::weak_ptr<PresentedCandidateList> list;
  std::string ui;
  bool delivered = false;
};

struct PendingLearning {
  uint64_t revision;
  Document before;
  Document after;
  std::optional<Document> deleted;
};

struct State : fcitx::InputContextProperty {
  uint64_t id = 0;
  uint64_t composition_exit_count = 0;
  bool active = true;
  bool offer_invalidated = false;
  std::string preedit;
  std::string commit_preedit;
  std::optional<Offer> offer;
  std::optional<PendingLearning> learning;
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
      : instance_(instance),
        endpoint_(Endpoint::ForProfile()) {
    if (const auto settings = ReadSettings()) {
      settings_ = *settings;
    } else {
      settings_.incognito.setValue(true);
      settings_.hanja_learning.setValue(false);
      settings_.history_policy.setValue(HistoryPolicy::Disabled);
      Notify("Could not read Mozc Korean settings. Started in incognito mode.",
             /*error=*/true);
    }
    proto_settings_ = settings_.ToProto();

    history_dispatcher_.attach(&instance_.eventLoop());
    health_retry_ = instance_.eventLoop().addTimeEvent(
        CLOCK_MONOTONIC, fcitx::now(CLOCK_MONOTONIC), 1'000,
        [this](fcitx::EventSourceTime*, uint64_t) {
          ProbeServer();
          return true;
        });
    health_retry_->setEnabled(false);
    instance_.inputContextManager().registerProperty("mozc-ko", &factory_);
    capability_watch_ = instance_.watchEvent(
        fcitx::EventType::InputContextCapabilityAboutToChange,
        fcitx::EventWatcherPhase::PreInputMethod, [this](fcitx::Event& event) {
          auto& change =
              static_cast<fcitx::CapabilityAboutToChangeEvent&>(event);
          auto& ic = *change.inputContext();
          if (instance_.inputMethod(&ic) != "mozc-ko") {
            return;
          }
          auto& state = GetState(ic);
          if (DirectInput(change.newFlags())) {
            Close(ic, state);
          } else if (change.newFlags() != change.oldFlags()) {
            state.learning.reset();
            DropOffer(ic, state, true);
          }
        });
    document_watch_ = instance_.watchEvent(
        fcitx::EventType::InputContextSurroundingTextUpdated,
        fcitx::EventWatcherPhase::PostInputMethod, [this](fcitx::Event& event) {
          auto& ic =
              *static_cast<fcitx::InputContextEvent&>(event).inputContext();
          if (ic.hasFocus() && instance_.inputMethod(&ic) == "mozc-ko") {
            DocumentChanged(ic);
          }
        });
  }

  const fcitx::Configuration* getConfig() const override {
    auto& choices = settings_.custom_layout.annotation();
    const auto catalog =
        hangul::DiscoverUserLayouts(hangul::UserLayoutDirectory());
    choices.layouts.clear();
    for (const auto& layout : catalog.layouts) {
      choices.layouts.emplace_back(layout->id, layout->name + " (" + layout->id + ")");
    }
    choices.diagnostics = save_failed_ ? kSaveError : "";
    for (const auto& error : catalog.errors) {
      if (!choices.diagnostics.empty()) choices.diagnostics += '\n';
      choices.diagnostics += error;
    }
    choices.selected = hangul::IsValidUserLayoutId(*settings_.custom_layout)
                           ? *settings_.custom_layout
                           : kUseSettingsFile;
    return &settings_;
  }

  void setConfig(const fcitx::RawConfig& raw) override {
    Settings next = settings_;
    next.load(raw, /*partial=*/true);
    if (!hangul::IsValidUserLayoutId(*next.custom_layout)) {
      next.custom_layout.setValue(kUseSettingsFile);
    }
    save_failed_ = !SaveSettings(next);
    if (save_failed_) {
      Notify(kSaveError, /*error=*/true);
      ReportConfigError(kSaveError);
    }
    ApplySettings(next);
  }

  void reloadConfig() override {
    if (const auto settings = ReadSettings()) {
      ApplySettings(*settings);
    } else {
      Notify("Could not reload Mozc Korean settings. Kept the current settings.",
             /*error=*/true);
    }
  }

  const fcitx::Configuration* getSubConfig(
      const std::string& path) const override {
    return path == kClearHistoryPath ? &clear_history_settings_ : nullptr;
  }

  void setSubConfig(const std::string& path,
                    const fcitx::RawConfig& raw) override {
    if (path != kClearHistoryPath) {
      return;
    }
    ClearHistorySettings clear;
    clear.load(raw);
    if (!*clear.confirmed || history_worker_.joinable()) {
      return;
    }
    InvalidateOffers(/*finish_composition=*/false);
    history_worker_ = std::jthread([this] {
      Request request;
      request.set_operation(Request::CLEAR_HISTORY);
      Response response;
      const bool cleared = endpoint_ &&
                           endpoint_->Exchange(request, &response) &&
                           response.history_cleared();
      history_dispatcher_.schedule([this, cleared] {
        history_worker_.join();
        InvalidateOffers(/*finish_composition=*/false);
        Notify(cleared ? "Korean history was cleared."
                       : "Could not confirm that Korean history was cleared.",
               /*error=*/!cleared);
      });
    });
  }

  void keyEvent(const fcitx::InputMethodEntry&,
                fcitx::KeyEvent& event) override {
    Key key;
    if (!endpoint_ || !TranslateKey(event, key) ||
        (key.kind() == Key::TOGGLE && !*settings_.hangul_key_toggles) ||
        (key.kind() == Key::SHIFT_SPACE && !*settings_.shift_space_toggles) ||
        (key.kind() == Key::RIGHT_ALT && !*settings_.right_alt_toggles) ||
        (key.kind() == Key::RIGHT_CTRL && !*settings_.right_ctrl_toggles &&
         !*settings_.right_ctrl_converts)) {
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
    const bool focus_out = event.type() == fcitx::EventType::InputContextFocusOut;
    // Fcitx can deactivate the old IM before the capability watcher runs.
    // The old flags in that callback do not describe the new field.
    const bool switching =
        event.type() == fcitx::EventType::InputContextSwitchInputMethod &&
        static_cast<fcitx::InputContextSwitchInputMethodEvent&>(event)
                .reason() !=
            fcitx::InputMethodSwitchedReason::CapabilityChanged &&
        ic.hasFocus();
    // Fcitx commits client preedit at focus-out. Panel-only preedit is ours.
    const bool owns_focus_out_commit =
        focus_out && !flags.test(Capability::Preedit);
    const bool commit_on_exit = (focus_out || switching) && !DirectInput(ic);
    if (commit_on_exit) {
      ++state.composition_exit_count;
    }
    std::string commit;
    if (commit_on_exit && (switching || owns_focus_out_commit) &&
        !state.preedit.empty()) {
      commit = std::exchange(state.preedit, {});
    }
    reset(entry, event);
    if (!commit.empty()) {
      ic.commitString(commit);
    }
  }

  std::string subModeLabelImpl(const fcitx::InputMethodEntry&,
                               fcitx::InputContext& ic) override {
    return GetState(ic).active ? "한" : "A";
  }

  void Select(fcitx::InputContext& ic, uint64_t session_id, uint64_t revision,
              int index) {
    const auto& state = GetState(ic);
    if (!state.offer || state.id != session_id ||
        state.offer->response.revision() != revision ||
        !Visible(ic, *state.offer, index)) {
      return;
    }
    Key key;
    key.set_action(Key::SELECT_NUMBER);
    key.set_candidate_number(index);
    key.set_clicked(true);
    Send(ic, std::move(key));
  }

 private:
  void Notify(const char* message, bool error) {
    if (error) {
      FCITX_WARN() << message;
    }
    if (auto* notifications =
            instance_.addonManager().addon("notifications", true)) {
      notifications->call<fcitx::INotifications::sendNotification>(
          "Mozc Korean", 0, error ? "dialog-error" : "input-keyboard",
          "Mozc Korean", message, std::vector<std::string>{}, -1,
          fcitx::NotificationActionCallback{},
          fcitx::NotificationClosedCallback{});
    }
  }

  void ApplySettings(const Settings& next) {
    if (settings_ == next) {
      return;
    }
    config::Config proto = next.ToProto();
    const auto& before = proto_settings_.korean_config();
    const auto& after = proto.korean_config();
    InvalidateOffers(before.layout() != after.layout() ||
                     before.engine_options().SerializeAsString() !=
                         after.engine_options().SerializeAsString());
    settings_ = next;
    proto_settings_ = std::move(proto);
  }

  void InvalidateOffers(bool finish_composition) {
    instance_.inputContextManager().foreach([&](fcitx::InputContext* ic) {
      auto& state = GetState(*ic);
      state.learning.reset();
      DropOffer(*ic, state, false);
      // Configuration changes remove the offer explicitly. The next key,
      // including Enter, acts on the composition without a candidate revision.
      state.offer_invalidated = false;
      if (finish_composition && !state.preedit.empty()) {
        FinishComposition(*ic, state);
      }
      return true;
    });
  }

  State& GetState(fcitx::InputContext& ic) {
    return *ic.propertyFor(&factory_);
  }

  void UpdatePanel(fcitx::InputContext& ic) {
    ic.updateUserInterface(fcitx::UserInterfaceComponent::InputPanel, true);
  }

  void DropOffer(fcitx::InputContext& ic, State& state, bool stale) {
    if (!state.offer) {
      return;
    }
    const auto list = state.offer->list.lock();
    state.offer_invalidated = stale && state.offer->delivered;
    state.offer.reset();
    if (list && list == ic.inputPanel().candidateList()) {
      ic.inputPanel().setCandidateList(nullptr);
      UpdatePanel(ic);
    }
  }

  void Close(fcitx::InputContext& ic, State& state) {
    const uint64_t id = std::exchange(state.id, 0);
    state.offer.reset();
    state.offer_invalidated = false;
    state.learning.reset();
    state.preedit.clear();
    state.commit_preedit.clear();
    ic.inputPanel().reset();
    ic.updatePreedit();
    UpdatePanel(ic);
    if (endpoint_ && id) {
      Request request;
      request.set_operation(Request::CLOSE);
      request.set_session_id(id);
      endpoint_->Exchange(request, nullptr);
    }
  }

  void FinishComposition(fcitx::InputContext& ic, State& state) {
    std::string commit;
    if (ic.hasFocus() && !DirectInput(ic) && !state.commit_preedit.empty()) {
      commit = std::exchange(state.commit_preedit, {});
    }
    Close(ic, state);
    if (!commit.empty()) {
      ic.commitString(commit);
    }
  }

  bool Visible(fcitx::InputContext& ic, const Offer& offer,
               std::optional<int> row = std::nullopt) const {
    const auto list = offer.list.lock();
    return offer.delivered && ic.hasFocus() && !DirectInput(ic) && list &&
           list == ic.inputPanel().candidateList() &&
           offer.ui == instance_.userInterfaceManager().currentUI() &&
           list->Presented(row.value_or(offer.response.cursor()));
  }

  void ConfirmLearning(State& state, const std::optional<Document>& document) {
    if (!state.learning) {
      return;
    }
    const auto& pending = *state.learning;
    if (document == pending.after) {
      Request ack;
      ack.set_operation(Request::ACKNOWLEDGE);
      ack.set_session_id(state.id);
      ack.set_revision(pending.revision);
      endpoint_->Exchange(ack, nullptr);
      state.learning.reset();
    } else if (!document ||
               (*document != pending.before && document != pending.deleted)) {
      state.learning.reset();
    }
  }

  void DocumentChanged(fcitx::InputContext& ic) {
    auto& state = GetState(ic);
    if (!state.offer && !state.learning) {
      return;
    }
    const auto document = ReadDocument(ic);
    ConfirmLearning(state, document);
    if (!state.offer) {
      return;
    }
    auto& offer = *state.offer;
    if (offer.waiting_from && document == offer.target) {
      offer.waiting_from.reset();
      ShowOffer(ic, state);
    } else if (!offer.waiting_from || document != offer.waiting_from) {
      // A fresh host notification also invalidates an already shown range
      // recreated with identical text and selection.
      DropOffer(ic, state, true);
    }
  }

  bool PollServerHealth() {
    if (!server_healthy_ && health_probe_.isValid()) {
      // Connecting to the listen queue does not establish server health.
      if (const auto ready = Endpoint::PollHealthProbe(health_probe_.fd())) {
        server_healthy_ = *ready;
        health_probe_.reset();
        if (server_healthy_) {
          health_retry_->setEnabled(false);
        }
      }
    }
    return server_healthy_;
  }

  void ProbeServer() {
    if (PollServerHealth()) {
      return;
    }
    // Keep at most one PING outstanding and retry even when no keys arrive.
    if (!health_probe_.isValid()) {
      health_probe_.give(endpoint_->StartHealthProbe());
    }
    health_retry_->setNextInterval(kHealthProbeIntervalUs);
    health_retry_->setOneShot();
  }

  bool Send(fcitx::InputContext& ic, Key key, char digit = 0) {
    auto& state = GetState(ic);
    const auto flags = ic.capabilityFlags();
    if (DirectInput(ic)) {
      if (state.id || !state.preedit.empty() || state.offer) {
        Close(ic, state);
      }
      return false;
    }
    if (!PollServerHealth()) {
      if (state.id || !state.preedit.empty() || !state.commit_preedit.empty() ||
          state.offer) {
        FinishComposition(ic, state);
      }
      return false;
    }
    key.set_show_suggestions(!flags.test(Capability::NoSpellCheck));

    const auto document = ReadDocument(ic);
    ConfirmLearning(state, document);
    std::optional<int> number;
    if (state.offer && key.action() == Key::SELECT_NUMBER &&
        key.candidate_number() < state.offer->response.candidates_size()) {
      number = key.candidate_number();
    }
    const bool visible = state.offer && Visible(ic, *state.offer, number) &&
                         document == state.offer->target;
    const bool stale = state.offer_invalidated ||
                       (state.offer && state.offer->delivered && !visible);
    state.offer_invalidated = false;
    if (visible) {
      key.set_candidate_revision(state.offer->response.revision());
    } else {
      DropOffer(ic, state, false);
      if (key.action() == Key::TAB) {
        FinishComposition(ic, state);
        return false;
      }
      if (key.clicked() ||
          (stale && (key.action() != Key::NONE || key.kind() == Key::ENTER))) {
        return false;
      }
    }

    const bool reading_key = key.kind() == Key::HANJA ||
                             key.kind() == Key::RIGHT_CTRL ||
                             key.kind() == Key::REPAIR;
    if (reading_key && document) {
      const auto reading = document->selected() ? document->selection()
                           : key.kind() == Key::REPAIR
                               ? TokenSuffix(document->before())
                               : HangulSuffix(document->before());
      const size_t start = document->selected()
                               ? document->begin
                               : document->begin - reading.size();
      if (reading.size() > kMaxDocumentBytes ||
          (document->selected() && !state.preedit.empty()) ||
          !document->GraphemeRange(start, document->end)) {
        DropOffer(ic, state, true);
        return false;
      }
      key.set_selected(document->selected());
      key.set_document_text(reading);
    } else if (reading_key && (state.preedit.empty() ||
                               (flags.test(Capability::SurroundingText) &&
                                ic.surroundingText().isValid()))) {
      DropOffer(ic, state, true);
      return false;
    }

    if (digit && state.active && state.preedit.empty() && document &&
        !document->selected() && key.show_suggestions()) {
      const auto token = TokenSuffix(document->before());
      if (token.size() < kMaxDocumentBytes) {
        key.set_number_token(std::string(token) + digit);
      }
    }

    Request request;
    request.set_operation(Request::KEY);
    request.set_session_id(state.id);
    request.set_active(state.active);
    *request.mutable_settings() = proto_settings_;
    *request.mutable_key() = std::move(key);
    Response response;
    if (!endpoint_->Exchange(request, &response)) {
      // The server might already have applied the key. Keep the last preedit
      // confirmed by the frontend and pass the current key through once.
      server_healthy_ = false;
      ProbeServer();
      FinishComposition(ic, state);
      return false;
    }

    const auto* presented = visible ? &*state.offer : nullptr;
    Deletion deletion;
    if (response.has_original()) {
      const auto edit = presented &&
                                response.original() ==
                                    presented->response.candidate_original() &&
                                ReadDocument(ic) == document &&
                                Visible(ic, *presented, number)
                            ? Replacement(response.original(), state.preedit,
                                          document, presented->response.hanja())
                            : std::nullopt;
      if (!edit) {
        // The backend converted its state. Preserve the existing local
        // preedit until the host resets or the next composition begins.
        request.Clear();
        request.set_operation(Request::CLOSE);
        request.set_session_id(response.session_id());
        endpoint_->Exchange(request, nullptr);
        state.id = 0;
        DropOffer(ic, state, true);
        return false;
      }
      deletion = *edit;
    }

    const bool context_edited = deletion.size || !response.commit().empty();
    std::optional<Document> expected = document;
    if (document && context_edited) {
      expected = document->AfterEdit(response.commit(), deletion);
    } else if (document && !request.key().number_token().empty() &&
               !response.consumed() &&
               response.candidate_original() == request.key().number_token()) {
      expected = document->AfterEdit(std::string_view(&digit, 1), {});
    }

    DropOffer(ic, state, false);
    const uint64_t session_id = response.session_id();
    const uint64_t composition_exit_count = state.composition_exit_count;
    state.id = session_id;
    state.learning.reset();
    const bool active_changed = state.active != response.active();
    state.active = response.active();
    if (context_edited) {
      // A host callback can synchronously focus out. Withdraw the old
      // preedit before editing, and publish the new one after the commit.
      state.commit_preedit.clear();
      UpdatePreedit(ic, state, {});
    }
    if (deletion.size) {
      ic.deleteSurroundingText(deletion.offset, deletion.size);
    }
    if (!response.commit().empty()) {
      ic.commitString(response.commit());
    }
    const bool consumed = response.consumed();
    if (state.id != session_id || !ic.hasFocus() || DirectInput(ic)) {
      if (state.id == session_id) {
        Close(ic, state);
      }
      // The old preedit was withdrawn before the host callback. A focus-out
      // or explicit IM switch can only commit this remainder after the prefix.
      if (state.composition_exit_count != composition_exit_count &&
          !DirectInput(ic) &&
          !response.commit_preedit().empty()) {
        ic.commitString(response.commit_preedit());
      }
      return consumed;
    }
    state.commit_preedit = std::move(*response.mutable_commit_preedit());
    UpdatePreedit(ic, state, response.preedit());
    if (active_changed) {
      ic.updateUserInterface(fcitx::UserInterfaceComponent::StatusArea);
    }
    if (state.id != session_id || !ic.hasFocus() || DirectInput(ic)) {
      if (state.id == session_id) {
        Close(ic, state);
      }
      return consumed;
    }
    if (response.acknowledge() && context_edited && document && expected &&
        *expected != *document) {
      state.learning = PendingLearning{
          response.revision(), *document, *expected,
          deletion.size ? std::optional(document->AfterEdit("", deletion))
                        : std::nullopt};
      ConfirmLearning(state, ReadDocument(ic));
    }
    PresentCandidates(ic, state, std::move(response), document, expected);
    return consumed;
  }

  void UpdatePreedit(fcitx::InputContext& ic, State& state,
                     std::string_view next_preedit) {
    if (state.preedit == next_preedit) {
      return;
    }
    state.preedit.assign(next_preedit);
    auto& panel = ic.inputPanel();
    fcitx::Text text;
    if (!state.preedit.empty()) {
      text = fcitx::Text(state.preedit, fcitx::TextFormatFlag::Underline);
      text.setCursor(static_cast<int>(state.preedit.size()));
    }
    const bool client = ic.capabilityFlags().test(Capability::Preedit);
    panel.setClientPreedit(client ? text : fcitx::Text());
    panel.setPreedit(client ? fcitx::Text() : text);
    ic.updatePreedit();
    UpdatePanel(ic);
  }

  void PresentCandidates(fcitx::InputContext& ic, State& state,
                         Response response,
                         const std::optional<Document>& before,
                         const std::optional<Document>& expected) {
    if (!response.candidates_size()) {
      return;
    }
    const auto current = ReadDocument(ic);
    if (!Replacement(response.candidate_original(), state.preedit, expected,
                     response.hanja()) ||
        (!expected && ic.capabilityFlags().test(Capability::SurroundingText) &&
         ic.surroundingText().isValid()) ||
        (current != expected && current != before)) {
      return;
    }
    state.offer.emplace(Offer{std::move(response), expected,
                              current == expected ? std::nullopt : before});
    if (current == expected) {
      ShowOffer(ic, state);
    }
  }

  void ShowOffer(fcitx::InputContext& ic, State& state) {
    auto& offer = *state.offer;
    const auto flags = ic.capabilityFlags();
    offer.ui = instance_.userInterfaceManager().currentUI();
    if (!ic.hasFocus() || DirectInput(ic) || offer.ui.empty() ||
        flags.test(Capability::ClientSideInputPanel)) {
      DropOffer(ic, state, true);
      return;
    }
    auto list = std::make_unique<PresentedCandidateList>();
    list->setPageSize(kPageSize);
    list->setLabels({"1", "2", "3", "4", "5", "6", "7", "8", "9"});
    for (int i = 0; i < offer.response.candidates_size(); ++i) {
      const auto& row = offer.response.candidates(i);
      std::string label = row.text();
      if (!row.annotation().empty()) {
        label.append("  ").append(row.annotation());
      }
      list->append<Candidate>(fcitx::Text(std::move(label)), *this, state.id,
                              offer.response.revision(), i);
    }
    list->setGlobalCursorIndex(offer.response.cursor());
    ic.inputPanel().setCandidateList(std::move(list));
    const auto installed = std::static_pointer_cast<PresentedCandidateList>(
        ic.inputPanel().candidateList());
    const auto revision = offer.response.revision();
    offer.list = installed;
    // A successful dispatch can mean the UI has no window for this context.
    // Count row reads only during this generation's synchronous UI update.
    installed->BeginPresentation();
    UpdatePanel(ic);
    installed->EndPresentation();
    if (state.offer && state.offer->response.revision() == revision &&
        ic.inputPanel().candidateList() == installed &&
        state.offer->ui == instance_.userInterfaceManager().currentUI()) {
      state.offer->delivered =
          installed->Presented(state.offer->response.cursor());
    }
  }

  fcitx::Instance& instance_;
  const std::optional<Endpoint> endpoint_;
  bool server_healthy_ = true;
  fcitx::UnixFD health_probe_;
  std::unique_ptr<fcitx::EventSourceTime> health_retry_;
  Settings settings_;
  bool save_failed_ = false;
  config::Config proto_settings_;
  ClearHistorySettings clear_history_settings_;
  std::unique_ptr<fcitx::HandlerTableEntry<fcitx::EventHandler>>
      capability_watch_, document_watch_;
  fcitx::FactoryFor<State> factory_{
      [](fcitx::InputContext&) { return new State; }};
  fcitx::EventDispatcher history_dispatcher_;
  std::jthread history_worker_;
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
