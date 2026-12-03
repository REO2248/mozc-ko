// Copyright 2026, mozc-ko contributors.
// SPDX-License-Identifier: BSD-3-Clause

#include "hangul/user_layouts.h"

#ifdef _WIN32
#include <windows.h>
#else
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

#include <algorithm>
#include <cerrno>
#include <cstddef>
#include <cstdlib>
#include <filesystem>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>

#include "absl/cleanup/cleanup.h"
#include "absl/log/log.h"
#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "hangul/jamo.h"
#include "hangul/layout.h"

namespace mozc::hangul {
namespace {

namespace fs = std::filesystem;

constexpr size_t kMaxFileSize = 64 * 1024;
constexpr int kMaxFiles = 128;
constexpr char kReadError[] = "read failed or file exceeds 64 KiB";
constexpr char kRegularFileError[] = "expected a regular file";

#ifdef _WIN32
using DirectoryHandle = HANDLE;

fs::path FinalPath(HANDLE handle) {
  const DWORD length =
      GetFinalPathNameByHandleW(handle, nullptr, 0, FILE_NAME_NORMALIZED);
  if (length == 0) return {};
  std::wstring path(length, L'\0');
  const DWORD copied = GetFinalPathNameByHandleW(handle, path.data(), length,
                                                 FILE_NAME_NORMALIZED);
  if (copied == 0 || copied >= length) return {};
  path.resize(copied);
  return fs::path(path);
}

absl::StatusOr<std::string> ReadLayoutFile(DirectoryHandle directory,
                                           const fs::path& path) {
  const HANDLE file = CreateFileW(
      path.c_str(), GENERIC_READ,
      FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
      OPEN_EXISTING, FILE_FLAG_OPEN_REPARSE_POINT | FILE_FLAG_BACKUP_SEMANTICS,
      nullptr);
  if (file == INVALID_HANDLE_VALUE)
    return absl::UnavailableError("cannot open file");
  const absl::Cleanup close_file = [file] { CloseHandle(file); };
  BY_HANDLE_FILE_INFORMATION info;
  if (GetFileType(file) != FILE_TYPE_DISK ||
      !GetFileInformationByHandle(file, &info) ||
      (info.dwFileAttributes &
       (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT))) {
    return absl::InvalidArgumentError(kRegularFileError);
  }
  if (info.nFileSizeHigh || info.nFileSizeLow > kMaxFileSize) {
    return absl::InvalidArgumentError(kReadError);
  }
  // A parent directory can also have been replaced after enumeration.
  const fs::path root = FinalPath(directory);
  if (root.empty() || FinalPath(file).parent_path() != root) {
    return absl::InvalidArgumentError("file is outside the layout directory");
  }
  std::string content(kMaxFileSize + 1, '\0');
  DWORD size;
  if (!ReadFile(file, content.data(), static_cast<DWORD>(content.size()), &size,
                nullptr) ||
      size > kMaxFileSize) {
    return absl::InvalidArgumentError(kReadError);
  }
  content.resize(size);
  return content;
}
#else
using DirectoryHandle = int;

absl::StatusOr<std::string> ReadLayoutFile(DirectoryHandle directory,
                                           const fs::path& path) {
  const int file = openat(directory, path.filename().c_str(),
                          O_RDONLY | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK);
  if (file < 0) {
    return absl::UnavailableError(errno == ELOOP ? kRegularFileError
                                                 : "cannot open file");
  }
  const absl::Cleanup close_file = [file] { close(file); };
  struct stat info;
  if (fstat(file, &info) != 0 || !S_ISREG(info.st_mode)) {
    return absl::InvalidArgumentError(kRegularFileError);
  }
  if (info.st_size > static_cast<off_t>(kMaxFileSize)) {
    return absl::InvalidArgumentError(kReadError);
  }
  std::string content(kMaxFileSize + 1, '\0');
  size_t used = 0;
  while (used < content.size()) {
    const ssize_t count =
        read(file, content.data() + used, content.size() - used);
    if (count < 0 && errno == EINTR) continue;
    if (count < 0) return absl::UnavailableError(kReadError);
    if (count == 0) break;
    used += count;
  }
  if (used > kMaxFileSize) return absl::InvalidArgumentError(kReadError);
  content.resize(used);
  return content;
}
#endif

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

}  // namespace

bool IsValidUserLayoutId(std::string_view id) {
  return !id.empty() && id.size() <= 64 &&
         id.find_first_not_of("abcdefghijklmnopqrstuvwxyz0123456789-_") ==
             id.npos;
}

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
#ifdef _WIN32
  const DirectoryHandle root = CreateFileW(
      directory.c_str(), FILE_READ_ATTRIBUTES,
      FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
      OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OPEN_REPARSE_POINT,
      nullptr);
  const bool opened = root != INVALID_HANDLE_VALUE;
  if (!opened) {
    const DWORD error = GetLastError();
    if (error == ERROR_FILE_NOT_FOUND || error == ERROR_PATH_NOT_FOUND) {
      return result;
    }
  }
  const absl::Cleanup close_root = [=] {
    if (opened) CloseHandle(root);
  };
  BY_HANDLE_FILE_INFORMATION info;
  if (!opened || !GetFileInformationByHandle(root, &info) ||
      !(info.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) ||
      (info.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT)) {
#else
  const DirectoryHandle root =
      open(directory.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC | O_NOFOLLOW);
  if (root < 0 && errno == ENOENT) return result;
  const absl::Cleanup close_root = [=] {
    if (root >= 0) close(root);
  };
  if (root < 0) {
#endif
    add_error("layouts", "cannot open layout directory");
    return result;
  }
  std::error_code ec;
  fs::directory_iterator it(directory, ec);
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
    if (!IsValidUserLayoutId(id) || BuiltinText(kind, id).has_value()) {
      add_error(file, "invalid or reserved layout ID in filename");
      continue;
    }
    auto bytes = ReadLayoutFile(root, it->path());
    if (!bytes.ok()) {
      add_error(file, bytes.status().message());
      continue;
    }
    std::string content = *std::move(bytes);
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
      if (proto->id() != id ||
          (proto->has_base() && !IsValidUserLayoutId(proto->base()))) {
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

std::shared_ptr<const CompiledLayout> UserLayouts::Find(
    std::string_view id) const {
  if (!IsValidUserLayoutId(id)) return nullptr;
  for (const auto& layout : layouts) {
    if (layout->id == id) return layout;
  }
  return nullptr;
}

UserLayouts LoadUserLayouts() {
  auto catalog = DiscoverUserLayouts(UserLayoutDirectory());
  for (const std::string& error : catalog.errors) LOG(WARNING) << error;
  return catalog;
}

}  // namespace mozc::hangul
