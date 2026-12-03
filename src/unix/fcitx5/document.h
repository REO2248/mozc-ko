// Copyright 2026, mozc-ko contributors.
// SPDX-License-Identifier: BSD-3-Clause

#ifndef MOZC_UNIX_FCITX5_DOCUMENT_H_
#define MOZC_UNIX_FCITX5_DOCUMENT_H_

#include <cstddef>
#include <optional>
#include <string>
#include <string_view>

#include "fcitx-utils/capabilityflags.h"

namespace fcitx {
class InputContext;
}

namespace mozc::fcitx5ko {

struct Deletion {
  int offset = 0;
  unsigned int size = 0;
};

struct Document {
  std::string text;
  unsigned int cursor;
  unsigned int anchor;
  size_t begin;
  size_t end;

  bool selected() const { return cursor != anchor; }
  bool operator==(const Document&) const = default;
  std::string_view before() const {
    return std::string_view(text).substr(0, begin);
  }
  std::string_view after() const { return std::string_view(text).substr(end); }
  std::string_view selection() const {
    return std::string_view(text).substr(begin, end - begin);
  }

  // Model the edit for later comparison with a fresh client notification.
  Document AfterEdit(std::string_view insertion, Deletion deletion) const;
  bool GraphemeRange(size_t first, size_t last) const;
};

bool DirectInput(fcitx::CapabilityFlags flags);
bool DirectInput(const fcitx::InputContext& ic);
std::optional<Document> ReadDocument(const fcitx::InputContext& ic);
std::string_view HangulSuffix(std::string_view text);
std::string_view TokenSuffix(std::string_view text);

std::optional<Deletion> Replacement(std::string_view original,
                                    std::string_view preedit,
                                    const std::optional<Document>& document,
                                    bool hanja);

}  // namespace mozc::fcitx5ko

#endif  // MOZC_UNIX_FCITX5_DOCUMENT_H_
