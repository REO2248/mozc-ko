// Copyright 2026, mozc-ko contributors.
// SPDX-License-Identifier: BSD-3-Clause

#include <poll.h>
#include <sys/inotify.h>
#include <unistd.h>

#include <algorithm>
#include <array>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <memory>
#include <mutex>
#include <optional>
#include <stop_token>
#include <string>
#include <string_view>
#include <thread>
#include <unordered_map>
#include <utility>

#include "absl/log/log.h"
#include "base/embedded_file.h"
#include "base/random.h"
#include "base/system_util.h"
#include "google/protobuf/text_format.h"
#include "hangul/keycode.h"
#include "hangul/user_layouts.h"
#include "hanja/dictionary.h"
#include "hanja/history.h"
#include "protocol/config.pb.h"
#include "session/korean_session.h"
#include "session/korean_suggestions.h"
#include "unix/fcitx5/korean_ipc.h"
#include "unix/fcitx5/korean_ipc.pb.h"

namespace mozc::fcitx5ko {
namespace {

#include "unix/fcitx5/hanja_table.inc"
#include "unix/fcitx5/symbol_table.inc"

using SessionKey = KoreanSession::Key;
using Kind = SessionKey::Kind;
using Action = SessionKey::CandidateAction;

static_assert(kPageSize == KoreanSession::kHanjaPageSize);
static_assert(kMaxReadingCharacters == KoreanSession::kMaxHanjaReading);

std::optional<config::KoreanConfig> LoadSettings() {
  const std::string path =
      SystemUtil::GetUserProfileDirectory() + "/korean-fcitx5.textproto";
  std::ifstream file(path, std::ios::binary);
  config::KoreanConfig settings;
  if (!file) {
    return settings;
  }

  std::string text(65537, '\0');
  file.read(text.data(), text.size());
  text.resize(file.gcount());
  if (file.bad() || text.size() > 65536 ||
      !google::protobuf::TextFormat::ParseFromString(text, &settings)) {
    LOG(ERROR) << "Invalid Korean settings file: " << path;
    return std::nullopt;
  }
  return settings;
}

KoreanLayout ToLayout(config::KoreanConfig::Layout layout) {
  switch (layout) {
    case config::KoreanConfig::SEBEOLSIK_390:
      return KoreanLayout::kSebeolsik390;
    case config::KoreanConfig::SEBEOLSIK_FINAL:
      return KoreanLayout::kSebeolsikFinal;
    case config::KoreanConfig::DUBEOLSIK_OLD:
      return KoreanLayout::kDubeolsikOld;
    case config::KoreanConfig::SEBEOLSIK_OLD:
      return KoreanLayout::kSebeolsikOld;
    default:
      return KoreanLayout::kDubeolsik;
  }
}

Kind ToKind(Key::Kind kind, const config::KoreanConfig& settings) {
  switch (kind) {
    case Key::PHYSICAL:
      return Kind::kPhysical;
    case Key::SPACE:
      return Kind::kSpace;
    case Key::ENTER:
      return Kind::kEnter;
    case Key::BACKSPACE:
      return Kind::kBackspace;
    case Key::TOGGLE:
      return Kind::kToggle;
    case Key::HANJA:
      return Kind::kHanja;
    case Key::REPAIR:
      return Kind::kRepair;
    case Key::RIGHT_ALT:
      return settings.right_alt_toggles() ? Kind::kToggle : Kind::kModifier;
    case Key::RIGHT_CTRL:
      return settings.right_ctrl_converts() ? Kind::kHanja : Kind::kModifier;
    default:
      return Kind::kBoundary;
  }
}

Action ToAction(Key::Action action) {
  switch (action) {
    case Key::CANCEL:
      return Action::kCancel;
    case Key::PREVIOUS:
      return Action::kPrevious;
    case Key::NEXT:
      return Action::kNext;
    case Key::PREVIOUS_PAGE:
      return Action::kPreviousPage;
    case Key::NEXT_PAGE:
      return Action::kNextPage;
    case Key::SELECT_NUMBER:
      return Action::kSelectNumber;
    case Key::TAB:
      return Action::kTab;
    default:
      return Action::kNone;
  }
}

// Discovery and destruction of the previous catalog stay off the IPC thread.
class LayoutCatalog {
 public:
  LayoutCatalog()
      : fd_(inotify_init1(IN_NONBLOCK | IN_CLOEXEC)),
        directory_(hangul::UserLayoutDirectory()),
        watch_(Watch()),
        layouts_(hangul::LoadUserLayouts()),
        worker_([this](std::stop_token stop) { WatchForChanges(stop); }) {}

  ~LayoutCatalog() {
    worker_.request_stop();
    worker_.join();
    if (fd_ >= 0) close(fd_);
  }

  std::shared_ptr<const hangul::CompiledLayout> Find(std::string_view id) {
    if (id.empty()) return nullptr;
    std::lock_guard lock(mutex_);
    return layouts_.Find(id);
  }

 private:
  int Watch() const {
    if (fd_ < 0 || directory_.empty()) return -1;
    return inotify_add_watch(fd_, directory_.c_str(),
                             IN_ONLYDIR | IN_DONT_FOLLOW | IN_CLOSE_WRITE |
                                 IN_MOVED_TO | IN_MOVED_FROM | IN_DELETE |
                                 IN_CREATE | IN_ATTRIB | IN_DELETE_SELF |
                                 IN_MOVE_SELF);
  }

  void WatchForChanges(std::stop_token stop) {
    if (fd_ < 0 || directory_.empty()) return;
    while (!stop.stop_requested()) {
      pollfd events{fd_, POLLIN, 0};
      // Retry the watch if the user creates/replaces the directory later.
      const int ready = poll(&events, 1, 250);
      if (stop.stop_requested()) return;
      const int next_watch = Watch();
      const bool replaced = next_watch != watch_;
      if (replaced && watch_ >= 0) inotify_rm_watch(fd_, watch_);
      watch_ = next_watch;
      std::array<char, 4096> buffer;
      const bool changed =
          ready > 0 && read(fd_, buffer.data(), buffer.size()) > 0;
      if (replaced || changed) {
        auto next = hangul::LoadUserLayouts();
        std::lock_guard lock(mutex_);
        std::swap(next, layouts_);
      }
    }
  }

  const int fd_;
  const std::filesystem::path directory_;
  int watch_;
  std::mutex mutex_;
  hangul::UserLayouts layouts_;
  std::jthread worker_;
};

struct Context {
  Context(config::KoreanConfig config, bool active,
          std::shared_ptr<const hangul::CompiledLayout> custom)
      : settings(std::move(config)),
        session(ToLayout(settings.layout())),
        active(active) {
    session.SetInputMethod(ToLayout(settings.layout()),
                           settings.engine_options(), std::move(custom));
    // Fcitx5 has no no-space segment editing or caret handoff.
    session.SetNoSpaceMode(false);
    session.SetNoSpaceToggleEnabled(false);
    session.EnableSuggestions({
        .completion = settings.completion(),
        .next_word = settings.next_word(),
        .typo = settings.typo(),
        .number = settings.number(),
        .date = settings.date(),
        .emoji = settings.emoji(),
        .repair = settings.repair(),
        .spacing = settings.spacing(),
        .learning = settings.learning(),
    });
  }

  void Acknowledge(uint64_t applied_revision) {
    if (applied_revision != revision) {
      return;
    }
    if (hanja_learning && hanja_learning->history) {
      hanja_learning->history->Save(hanja_learning->choices);
    }
    if (suggestion_learning) {
      session.suggestion_model()->Learn(*suggestion_learning);
    }
    hanja_learning.reset();
    suggestion_learning.reset();
  }

  config::KoreanConfig settings;
  KoreanSession session;
  bool active;
  uint64_t revision = 0;
  uint64_t last_used = 0;
  std::optional<KoreanSession::HanjaCommit> hanja_learning;
  std::optional<KoreanSuggestionModel::Learning> suggestion_learning;
};

class KoreanServer {
 public:
  KoreanServer()
      : dictionary_(hanja::Dictionary::Open(LoadEmbeddedFile(kHanjaTable))),
        symbols_(hanja::SymbolTable::Open(LoadEmbeddedFile(kSymbolTable))) {
    KoreanSession::PrepareLayouts();
  }

  void Dispatch(const Request& request, Response& response) {
    uint64_t id = request.session_id();
    if (!id && request.operation() == Request::KEY && request.has_key()) {
      if (auto settings = LoadSettings()) {
        if (!request.custom_layout_id().empty()) {
          settings->set_custom_layout_id(request.custom_layout_id());
        }
        if (settings->clear_history_token() != history_token_) {
          KoreanSuggestionModel::ClearHistory();
          history_token_ = settings->clear_history_token();
          for (auto& [id, context] : contexts_) {
            context.session.ResetSuggestionContext();
            context.suggestion_learning.reset();
          }
        }
        // Bound the number of abandoned input contexts after a frontend crash.
        if (contexts_.size() == 256) {
          contexts_.erase(std::min_element(contexts_.begin(), contexts_.end(),
                                           [](const auto& a, const auto& b) {
                                             return a.second.last_used <
                                                    b.second.last_used;
                                           }));
        }
        id = ++next_id_;
        auto custom = layouts_.Find(settings->custom_layout_id());
        contexts_.try_emplace(id, std::move(*settings), request.active(),
                              std::move(custom));
      }
    }

    const auto it = contexts_.find(id);
    if (it == contexts_.end()) {
      return;
    }
    Context& context = it->second;
    response.set_session_id(it->first);
    context.last_used = ++clock_;
    switch (request.operation()) {
      case Request::CLOSE:
        contexts_.erase(it);
        break;
      case Request::ACKNOWLEDGE:
        context.Acknowledge(request.revision());
        break;
      case Request::KEY:
        if (request.has_key()) {
          SendKey(context, request.key(), response);
        }
        break;
      default:
        response.Clear();
    }
  }

 private:
  void SendKey(Context& context, const Key& input, Response& response) {
    KoreanSession& session = context.session;
    bool shown = input.candidate_revision() &&
                 input.candidate_revision() == context.revision &&
                 session.candidates();
    if (shown) {
      session.MarkHanjaPresented();
      shown = !session.DiscardStaleHanja();
    } else {
      session.CancelHanja();
      session.CancelSuggestions();
    }
    if (!shown && (input.clicked() || (input.candidate_revision() &&
                                       (input.action() != Key::NONE ||
                                        input.kind() == Key::SPACE ||
                                        input.kind() == Key::ENTER)))) {
      response.set_revision(++context.revision);
      response.set_active(context.active);
      response.set_preedit(session.Preedit());
      return;
    }

    context.hanja_learning.reset();
    context.suggestion_learning.reset();

    const auto stroke = hangul::ParseKeyName(input.physical_code());
    SessionKey key{
        .kind = ToKind(input.kind(), context.settings),
        .shift = input.shift(),
        .repeat = input.repeat(),
        .horizontal_arrow = input.horizontal_arrow(),
        .candidate_action = ToAction(input.action()),
        .candidate_number = static_cast<uint8_t>(
            std::min<uint32_t>(input.candidate_number(), kPageSize)),
        .physical_code = stroke ? stroke->code : std::string_view(),
    };

    const std::string_view document =
        input.document_text().size() <= kMaxDocumentBytes
            ? std::string_view(input.document_text())
            : std::string_view();
    const bool allow_suggestions = input.show_suggestions();

    std::string reading;
    std::optional<KoreanSession::HanjaRequest> hanja_request;
    if (key.kind == Kind::kHanja && context.active && !key.repeat &&
        !session.HasHanja()) {
      reading = document;
      if (!input.selected()) {
        std::string preedit = session.Preedit();
        if (symbols_ && !symbols_->Lookup(preedit).empty()) {
          reading = std::move(preedit);
        } else {
          reading += preedit;
        }
      }
      const bool learn = context.settings.hanja_learning();
      hanja_request.emplace(KoreanSession::HanjaRequest{
          .reading = reading,
          .dictionary = dictionary_ ? &*dictionary_ : nullptr,
          .symbols = symbols_ ? &*symbols_ : nullptr,
          .history = learn ? std::make_shared<const hanja::History>(
                                 hanja::History::Load())
                           : nullptr,
          .learn = learn,
      });
    }

    // A mouse selection can accept a visible suggestion before arrow keys have
    // armed its numeric shortcuts.
    if (input.clicked() && shown && session.HasSuggestions() &&
        !session.SuggestionArmed()) {
      session.SendKey(
          {.kind = Kind::kBoundary, .candidate_action = Action::kNext},
          context.active, nullptr, allow_suggestions, {},
          /*defer_suggestions=*/false, /*allow_no_space=*/false);
      session.MarkHanjaPresented();
    }
    auto output = session.SendKey(key, context.active,
                                  hanja_request ? &*hanja_request : nullptr,
                                  allow_suggestions, document,
                                  /*defer_suggestions=*/false,
                                  /*allow_no_space=*/false);
    if (allow_suggestions && context.active && !output.consumed &&
        output.commit.empty() && output.preedit.empty() &&
        !input.number_token().empty() &&
        input.number_token().size() <= kMaxDocumentBytes) {
      session.SuggestNumberOrDate(input.number_token());
    }
    if (output.toggle) {
      context.active = !context.active;
    }
    response.set_revision(++context.revision);
    response.set_active(context.active);
    response.set_consumed(output.consumed || output.toggle);
    response.set_commit(std::move(output.commit));
    response.set_preedit(std::move(output.preedit));
    if (output.hanja_commit) {
      response.set_original(output.hanja_commit->original);
      if (!output.hanja_commit->choices.empty()) {
        context.hanja_learning = std::move(output.hanja_commit);
      }
    } else if (output.suggestion_original) {
      response.set_original(std::move(*output.suggestion_original));
    }
    context.suggestion_learning = std::move(output.suggestion_learning);
    response.set_acknowledge(context.hanja_learning.has_value() ||
                             context.suggestion_learning.has_value());

    if (const auto* rows = session.candidates()) {
      const size_t focus = session.candidate_index();
      const size_t page = focus / kPageSize * kPageSize;
      for (size_t i = page; i < std::min(rows->size(), page + kPageSize); ++i) {
        auto* candidate = response.add_candidates();
        candidate->set_text((*rows)[i].text);
        candidate->set_annotation((*rows)[i].annotation);
      }
      response.set_cursor(focus - page);
      response.set_hanja(session.HasHanja());
      response.set_candidate_original(session.candidate_original());
    }
  }

  const std::optional<hanja::Dictionary> dictionary_;
  const std::optional<hanja::SymbolTable> symbols_;
  LayoutCatalog layouts_;
  std::unordered_map<uint64_t, Context> contexts_;
  std::string history_token_;
  uint64_t clock_ = 0;
  uint64_t next_id_ = Random()();
};

}  // namespace

int RunKoreanServer() {
  const auto endpoint = Endpoint::ForProfile();
  if (!endpoint) {
    return 1;
  }
  KoreanServer server;
  return endpoint->Serve([&](const Request& request, Response& response) {
    server.Dispatch(request, response);
  });
}

}  // namespace mozc::fcitx5ko
