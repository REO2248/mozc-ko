// Copyright 2026, mozc-ko contributors.
// SPDX-License-Identifier: BSD-3-Clause

#include "hangul/user_layouts.h"

#include <algorithm>
#include <cstddef>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>

#include "absl/log/log.h"
#include "absl/status/status.h"
#include "absl/strings/str_cat.h"
#include "hangul/jamo.h"
#include "hangul/layout.h"

namespace mozc::hangul {
namespace {

namespace fs = std::filesystem;

constexpr size_t kMaxFileSize = 64 * 1024;
constexpr int kMaxFiles = 128;

// Layout file names are ASCII on all platforms. Keep the directory itself
// native so non-ASCII Windows account names work without a code-page lookup.
std::string AsciiFilename(const fs::path& path) {
  const auto filename = path.filename();
  std::string name;
  for (auto c : filename.native()) {
    name.push_back(c >= 32 && c < 127 ? static_cast<char>(c) : '?');
  }
  return name;
}

bool ValidId(std::string_view id) {
  return !id.empty() && id.size() <= 64 &&
         id.find_first_not_of("abcdefghijklmnopqrstuvwxyz0123456789-_") ==
             id.npos;
}

}  // namespace

fs::path UserLayoutDirectory() {
#ifdef _WIN32
  const wchar_t* appdata = _wgetenv(L"APPDATA");
  fs::path root = appdata == nullptr ? fs::path() : fs::path(appdata);
#else
  const char* xdg = std::getenv("XDG_CONFIG_HOME");
  fs::path root = xdg == nullptr ? fs::path() : fs::path(xdg);
  if (!root.is_absolute()) {
    const char* home = std::getenv("HOME");
    if (home == nullptr || !fs::path(home).is_absolute()) return {};
    root = fs::path(home) / ".config";
  }
#endif
  return root.is_absolute() ? root / "mozc-ko" / "layouts" : fs::path();
}

UserLayouts DiscoverUserLayouts(const fs::path& directory) {
  UserLayouts result;
  if (directory.empty()) return result;
  std::map<std::string, std::string, std::less<>> keymaps;
  std::map<std::string, std::string, std::less<>> automata;
  const auto add_error = [&](std::string_view file, std::string_view message) {
    result.errors.push_back(absl::StrCat(file, ": ", message));
  };
  std::error_code ec;
  fs::directory_iterator it(directory, ec);
  if (ec == std::errc::no_such_file_or_directory) return result;
  int files = 0;
  for (; !ec && it != fs::directory_iterator(); it.increment(ec)) {
    const std::string file = AsciiFilename(it->path());
    std::string_view id = file;
    constexpr std::string_view suffix = ".textproto";
    if (!id.ends_with(suffix)) continue;
    id.remove_suffix(suffix.size());
    DataKind kind;
    if (id.starts_with("keymap_")) {
      kind = DataKind::kKeymap;
      id.remove_prefix(7);
    } else if (id.starts_with("automaton_")) {
      kind = DataKind::kAutomaton;
      id.remove_prefix(10);
    } else {
      continue;
    }
    if (++files > kMaxFiles) {
      result.errors = {"layouts: more than 128 layout files"};
      return result;
    }
    if (!ValidId(id) || BuiltinText(kind, id).has_value()) {
      add_error(file, "invalid or reserved layout ID in filename");
      continue;
    }
    std::error_code status_error;
    const auto status = it->symlink_status(status_error);
    if (status_error) {
      add_error(file, status_error.message());
      continue;
    }
    if (!fs::is_regular_file(status)) {
      add_error(file, "expected a regular file");
      continue;
    }
    std::ifstream stream(it->path(), std::ios::binary);
    if (!stream) {
      add_error(file, "cannot open file");
      continue;
    }
    std::string content(kMaxFileSize + 1, '\0');
    stream.read(content.data(), content.size());
    content.resize(stream.gcount());
    if (stream.bad() || content.size() > kMaxFileSize) {
      add_error(file, "read failed or file exceeds 64 KiB");
      continue;
    }
    if (content.starts_with("\xef\xbb\xbf")) content.erase(0, 3);
    if (!DecodeUtf8(content)) {
      add_error(file, "expected UTF-8 text");
      continue;
    }
    const auto check_metadata = [&](const auto& proto) {
      if (!proto.ok()) {
        add_error(file, proto.status().message());
        return false;
      }
      if (proto->id() != id || (proto->has_base() && !ValidId(proto->base()))) {
        add_error(file,
                  "id must match the filename and base must be a valid ID");
        return false;
      }
      return true;
    };
    if (kind == DataKind::kKeymap) {
      const auto proto = ParseKeymap(content);
      if (!check_metadata(proto)) continue;
      if (proto->name().empty() || proto->name().size() > 256 ||
          !DecodeUtf8(proto->name()) ||
          std::any_of(proto->name().begin(), proto->name().end(),
                      [](unsigned char c) { return c < 32 || c == 127; })) {
        add_error(file, "name must be one line of UTF-8 text (1–256 bytes)");
        continue;
      }
      keymaps.emplace(id, std::move(content));
    } else if (check_metadata(ParseAutomaton(content))) {
      automata.emplace(id, std::move(content));
    }
  }
  if (ec) {
    add_error("layouts", ec.message());
    return result;
  }

  const DataResolver resolve =
      [&](DataKind kind, std::string_view id) -> std::optional<std::string> {
    const auto& files = kind == DataKind::kKeymap ? keymaps : automata;
    if (const auto it = files.find(id); it != files.end()) {
      return it->second;
    }
    return BuiltinText(kind, id);
  };
  for (const auto& [id, content] : automata) {
    if (const absl::Status status = ValidateAutomaton(content, resolve);
        !status.ok()) {
      add_error(absl::StrCat("automaton_", id, ".textproto"), status.message());
    }
  }
  for (const auto& [id, content] : keymaps) {
    auto layout = LoadLayout(content, resolve);
    if (layout.ok()) {
      result.layouts.push_back(*std::move(layout));
    } else {
      add_error(absl::StrCat("keymap_", id, ".textproto"),
                layout.status().message());
    }
  }
  std::sort(result.errors.begin(), result.errors.end());
  return result;
}

std::shared_ptr<const CompiledLayout> FindUserLayout(std::string_view id) {
  if (id.empty()) return nullptr;
  if (!ValidId(id)) {
    LOG(WARNING) << "Invalid custom Hangul layout ID; using the configured "
                    "built-in layout";
    return nullptr;
  }
  const UserLayouts catalog = DiscoverUserLayouts(UserLayoutDirectory());
  for (const std::string& error : catalog.errors) LOG(WARNING) << error;
  for (const auto& layout : catalog.layouts) {
    if (layout->id == id) return layout;
  }
  LOG(WARNING) << "Custom Hangul layout unavailable: " << id
               << "; using the configured built-in layout";
  return nullptr;
}

}  // namespace mozc::hangul
