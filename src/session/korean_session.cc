// Copyright 2026, mozc-ko contributors.
// SPDX-License-Identifier: BSD-3-Clause

#include "session/korean_session.h"

#include <memory>
#include <string_view>
#include <utility>

#include "hangul/engine.h"
#include "hangul/keycode.h"
#include "hangul/layout.h"

namespace mozc {
namespace {

std::shared_ptr<const hangul::CompiledLayout> LoadLayout(KoreanLayout layout) {
  // These layouts are shipped with the engine and validated by layout_test.
  switch (layout) {
    case KoreanLayout::kSebeolsik390: {
      static const auto compiled =
          hangul::LoadBuiltinLayout("sebeolsik-390").value();
      return compiled;
    }
    case KoreanLayout::kSebeolsikFinal: {
      static const auto compiled =
          hangul::LoadBuiltinLayout("sebeolsik-final").value();
      return compiled;
    }
    default: {
      static const auto compiled =
          hangul::LoadBuiltinLayout("dubeolsik").value();
      return compiled;
    }
  }
}

}  // namespace

KoreanSession::KoreanSession(KoreanLayout layout)
    : engine_(LoadLayout(layout)) {}

bool KoreanSession::NeedsKey(const Key& key, bool active) const {
  if (key.kind == Key::Kind::kModifier || key.kind == Key::Kind::kKeyUp) {
    return false;
  }
  if (key.kind == Key::Kind::kHanja) {
    return active && !key.repeat;
  }
  if (IsComposing() || conversion_) {
    return true;
  }
  auto snapshot = *this;
  return snapshot.SendKey(key, active).consumed;
}

KoreanSession::Output KoreanSession::SendKey(const Key& key, bool active,
                                             const HanjaRequest* request) {
  if (auto output = HandleHanjaKey(key, active, request)) {
    return std::move(*output);
  }
  using Kind = Key::Kind;
  switch (key.kind) {
    case Kind::kToggle:
      if (key.repeat) {
        return {{.preedit = engine_.Preedit()}};
      }
      return {engine_.Flush(), true};
    case Kind::kModifier:
    case Kind::kKeyUp:
      return {{.preedit = engine_.Preedit(), .consumed = false}};
    default:
      break;
  }
  if (!active) {
    auto result = engine_.Flush();
    result.consumed = false;
    return {result};
  }
  switch (key.kind) {
    case Kind::kSpace: {
      auto result = engine_.Flush();
      result.commit += ' ';
      return {result};
    }
    case Kind::kEnter: {
      auto result = engine_.Flush();
      result.consumed = !result.commit.empty();
      return {result};
    }
    case Kind::kBackspace:
      return {engine_.Backspace()};
    case Kind::kPhysical: {
      const std::string_view code =
          hangul::CodeFromWindowsScanCode(key.scan_code, key.extended);
      return {engine_.ProcessKey(
          {code, static_cast<uint8_t>(key.shift ? hangul::kShift : 0),
           key.repeat})};
    }
    default: {
      auto result = engine_.Flush();
      result.consumed = false;
      return {result};
    }
  }
}

}  // namespace mozc
