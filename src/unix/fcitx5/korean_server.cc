// Copyright 2026, mozc-ko contributors.
// SPDX-License-Identifier: BSD-3-Clause

#include <algorithm>
#include <cstdint>
#include <fstream>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>

#include "absl/log/log.h"
#include "absl/strings/string_view.h"
#include "absl/time/time.h"
#include "base/embedded_file.h"
#include "base/process_mutex.h"
#include "base/random.h"
#include "base/system_util.h"
#include "google/protobuf/text_format.h"
#include "hangul/keycode.h"
#include "hanja/dictionary.h"
#include "hanja/history.h"
#include "ipc/ipc.h"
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

struct Context {
  explicit Context(config::KoreanConfig config)
      : settings(std::move(config)), session(ToLayout(settings.layout())) {
    session.SetInputMethod(ToLayout(settings.layout()),
                           settings.engine_options());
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
  bool active = true;
  uint64_t revision = 0;
  uint64_t last_used = 0;
  std::optional<KoreanSession::HanjaCommit> hanja_learning;
  std::optional<KoreanSuggestionModel::Learning> suggestion_learning;
};

class KoreanServer final : public IPCServer {
 public:
  KoreanServer()
      : IPCServer(kEndpoint, 10, absl::Milliseconds(500)),
        dictionary_(hanja::Dictionary::Open(LoadEmbeddedFile(kHanjaTable))),
        symbols_(hanja::SymbolTable::Open(LoadEmbeddedFile(kSymbolTable))) {}

  bool Process(absl::string_view bytes, std::string* response) override {
    Request request;
    Response result;
    if (bytes.size() <= 4096 && request.ParseFromString(bytes)) {
      Dispatch(request, result);
    }
    result.SerializeToString(response);
    return true;
  }

 private:
  void Dispatch(const Request& request, Response& response) {
    if (request.operation() == Request::OPEN) {
      if (auto settings = LoadSettings()) {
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
        auto it = contexts_.try_emplace(++next_id_, std::move(*settings)).first;
        it->second.last_used = ++clock_;
        response.set_session_id(it->first);
        response.set_active(true);
      }
      return;
    }

    const auto it = contexts_.find(request.session_id());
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

  void SendKey(Context& context, const Key& input, Response& response) {
    KoreanSession& session = context.session;
    if (input.candidate_revision() != 0 &&
        (input.candidate_revision() != context.revision ||
         session.candidates() == nullptr)) {
      response.set_session_id(0);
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

    if (input.discard_candidates() || input.sensitive()) {
      session.CancelHanja();
      session.ResetSuggestionContext();
    } else {
      session.DiscardStaleHanja();
    }

    const std::string_view document =
        !input.sensitive() && input.document_text().size() <= kMaxDocumentBytes
            ? std::string_view(input.document_text())
            : std::string_view();
    const bool allow_suggestions =
        input.show_suggestions() && !input.sensitive();

    std::string reading;
    std::optional<KoreanSession::HanjaRequest> hanja_request;
    if (key.kind == Kind::kHanja && context.active && !key.repeat &&
        !session.HasHanja() && !input.sensitive()) {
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
    if (input.candidate_revision() && session.HasSuggestions() &&
        !session.SuggestionArmed()) {
      session.SendKey(
          {.kind = Kind::kBoundary, .candidate_action = Action::kNext},
          context.active, nullptr, allow_suggestions);
      session.MarkHanjaPresented();
    }
    auto output = session.SendKey(key, context.active,
                                  hanja_request ? &*hanja_request : nullptr,
                                  allow_suggestions, document);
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
      session.MarkHanjaPresented();
    }
  }

  const std::optional<hanja::Dictionary> dictionary_;
  const std::optional<hanja::SymbolTable> symbols_;
  std::unordered_map<uint64_t, Context> contexts_;
  std::string history_token_;
  uint64_t clock_ = 0;
  uint64_t next_id_ = Random()();
};

}  // namespace

int RunKoreanServer() {
  if (!ConfigureProfile()) {
    return 1;
  }
  ProcessMutex mutex(kEndpoint);
  if (!mutex.Lock()) {
    LOG(ERROR) << "The Korean Fcitx5 server is already running";
    return 1;
  }
  KoreanServer server;
  if (!server.Connected()) {
    LOG(ERROR) << "Could not listen on the Korean Fcitx5 endpoint";
    return 1;
  }
  server.Loop();
  return 0;
}

}  // namespace mozc::fcitx5ko
