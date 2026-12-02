// Copyright 2010-2021, Google Inc.
// All rights reserved.
//
// Redistribution and use in source and binary forms, with or without
// modification, are permitted provided that the following conditions are
// met:
//
//     * Redistributions of source code must retain the above copyright
// notice, this list of conditions and the following disclaimer.
//     * Redistributions in binary form must reproduce the above
// copyright notice, this list of conditions and the following disclaimer
// in the documentation and/or other materials provided with the
// distribution.
//     * Neither the name of Google Inc. nor the names of its
// contributors may be used to endorse or promote products derived from
// this software without specific prior written permission.
//
// THIS SOFTWARE IS PROVIDED BY THE COPYRIGHT HOLDERS AND CONTRIBUTORS
// "AS IS" AND ANY EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT
// LIMITED TO, THE IMPLIED WARRANTIES OF MERCHANTABILITY AND FITNESS FOR
// A PARTICULAR PURPOSE ARE DISCLAIMED. IN NO EVENT SHALL THE COPYRIGHT
// OWNER OR CONTRIBUTORS BE LIABLE FOR ANY DIRECT, INDIRECT, INCIDENTAL,
// SPECIAL, EXEMPLARY, OR CONSEQUENTIAL DAMAGES (INCLUDING, BUT NOT
// LIMITED TO, PROCUREMENT OF SUBSTITUTE GOODS OR SERVICES; LOSS OF USE,
// DATA, OR PROFITS; OR BUSINESS INTERRUPTION) HOWEVER CAUSED AND ON ANY
// THEORY OF LIABILITY, WHETHER IN CONTRACT, STRICT LIABILITY, OR TORT
// (INCLUDING NEGLIGENCE OR OTHERWISE) ARISING IN ANY WAY OUT OF THE USE
// OF THIS SOFTWARE, EVEN IF ADVISED OF THE POSSIBILITY OF SUCH DAMAGE.

#include "base/password_manager.h"

#ifdef _WIN32
#include <windows.h>
#else  // _WIN32
#include <sys/stat.h>
#endif  // _WIN32

#include <array>
#include <cstddef>
#include <cstdlib>
#include <ios>
#include <string>

#include "absl/base/const_init.h"
#include "absl/log/log.h"
#include "absl/status/status.h"
#include "absl/synchronization/mutex.h"
#include "base/file_stream.h"
#include "base/file_util.h"
#include "base/random.h"
#include "base/system_util.h"

#ifdef _WIN32
#include "base/process_mutex.h"
#include "base/win32/wide_char.h"
#endif  // _WIN32

#if (defined(_WIN32) || defined(__APPLE__))
#include "base/encryptor.h"
#endif  // _WIN32 | __APPLE__

namespace mozc {
namespace {

#ifdef _WIN32
constexpr char kPasswordFile[] = "encrypt_key.db";
#else   // _WIN32
constexpr char kPasswordFile[] = ".encrypt_key.db";  // dot-file (hidden file)
#endif  // _WIN32

constexpr size_t kPasswordSize = 32;

std::string CreateRandomPassword() {
  mozc::Random random;
  return random.ByteString(kPasswordSize);
}

// RAII class to make a given file writable/read-only
class ScopedReadWriteFile {
 public:
  explicit ScopedReadWriteFile(const std::string& filename)
      : filename_(filename) {
    if (absl::Status s = FileUtil::FileExists(filename_); !s.ok()) {
      LOG(WARNING) << "file not found: " << filename << ": " << s;
      return;
    }
#ifdef _WIN32
    if (!::SetFileAttributesW(win32::Utf8ToWide(filename).c_str(),
                              FILE_ATTRIBUTE_NORMAL)) {
      LOG(ERROR) << "Cannot make writable: " << filename_;
    }
#else   // _WIN32
    chmod(filename_.c_str(), 0600);  // write temporary
#endif  // _WIN32
  }

  ~ScopedReadWriteFile() {
    if (absl::Status s = FileUtil::FileExists(filename_); !s.ok()) {
      LOG(WARNING) << "file not found: " << filename_;
      return;
    }
#ifdef _WIN32
    if (!FileUtil::HideFileWithExtraAttributes(filename_,
                                               FILE_ATTRIBUTE_READONLY)) {
      LOG(ERROR) << "Cannot make readonly: " << filename_;
    }
#else   // _WIN32
    chmod(filename_.c_str(), 0400);  // read only
#endif  // _WIN32
  }

 private:
  std::string filename_;
};

std::string GetFileName() {
  return FileUtil::JoinPath(SystemUtil::GetUserProfileDirectory(),
                            kPasswordFile);
}

bool SavePassword(const std::string& password) {
  const std::string filename = GetFileName();
#ifdef _WIN32
  const std::string temporary = filename + ".tmp";
  if (absl::Status s = FileUtil::SetContents(temporary, password); !s.ok()) {
    LOG(ERROR) << "Cannot write temporary password file: " << s;
    return false;
  }
  ScopedReadWriteFile writable(filename);
  const absl::Status s = FileUtil::AtomicRename(temporary, filename);
#else
  ScopedReadWriteFile writable(filename);
  const absl::Status s = FileUtil::SetContents(filename, password);
#endif
  if (!s.ok()) {
    LOG(ERROR) << "Cannot save password: " << s;
    return false;
  }
  return true;
}

absl::Status LoadPassword(std::string* password) {
  const std::string filename = GetFileName();
  InputFileStream file(filename, std::ios::binary);
  if (!file) {
    const auto exists = FileUtil::FileExists(filename);
    return absl::IsNotFound(exists)
               ? exists
               : absl::UnavailableError(
                     "Cannot open the existing password file");
  }
  // DPAPI-protected keys are normally about 160 bytes. Read at most one
  // byte beyond the limit, including when the existing file is corrupt.
  std::array<char, 4097> bytes;
  file.read(bytes.data(), bytes.size());
  if (file.bad() || (file.fail() && !file.eof())) {
    return absl::UnavailableError("Cannot read the password file");
  }
  if (file.gcount() == 0 || file.gcount() == bytes.size()) {
    return absl::DataLossError("Invalid password file size");
  }
  password->assign(bytes.data(), file.gcount());
  return absl::OkStatus();
}

bool RemovePasswordFile() {
  const std::string filename = GetFileName();
  ScopedReadWriteFile l(filename);
  if (absl::Status s = FileUtil::Unlink(filename); !s.ok()) {
    LOG(ERROR) << "Cannot unlink " << filename << ": " << s;
    return false;
  }
  return true;
}

}  // namespace

//////////////////////////////////////////////////////////////////
// PlainPasswordManager
class PlainPasswordManager {
 public:
  static bool SetPassword(const std::string& password);
  static absl::Status ReadPassword(std::string* password);
  static bool RemovePassword();
};

bool PlainPasswordManager::SetPassword(const std::string& password) {
  if (password.size() != kPasswordSize) {
    LOG(ERROR) << "Invalid password given";
    return false;
  }

  if (!SavePassword(password)) {
    LOG(ERROR) << "SavePassword failed";
    return false;
  }

  return true;
}

absl::Status PlainPasswordManager::ReadPassword(std::string* password) {
  password->clear();
  const absl::Status status = LoadPassword(password);
  if (!status.ok()) {
    return status;
  }
  if (password->size() != kPasswordSize) {
    password->clear();
    return absl::DataLossError("Invalid password size");
  }
  return absl::OkStatus();
}

bool PlainPasswordManager::RemovePassword() { return RemovePasswordFile(); }

//////////////////////////////////////////////////////////////////
// WinPasswordManager
// We use this manager with both Windows and Mac
#if (defined(_WIN32) || defined(__APPLE__))
class WinMacPasswordManager {
 public:
  static bool SetPassword(const std::string& password);
  static absl::Status ReadPassword(std::string* password);
  static bool RemovePassword();
};

bool WinMacPasswordManager::SetPassword(const std::string& password) {
  if (password.size() != kPasswordSize) {
    LOG(ERROR) << "password size is invalid";
    return false;
  }

  std::string enc_password;
  if (!Encryptor::ProtectData(password, &enc_password)) {
    LOG(ERROR) << "ProtectData failed";
    return false;
  }

  return SavePassword(enc_password);
}

absl::Status WinMacPasswordManager::ReadPassword(std::string* password) {
  password->clear();
  std::string protected_key;
  const absl::Status status = LoadPassword(&protected_key);
  if (!status.ok()) {
    return status;
  }
  if (!Encryptor::UnprotectData(protected_key, password) ||
      password->size() != kPasswordSize) {
    password->clear();
    return absl::DataLossError("Cannot decrypt the existing password");
  }
  return absl::OkStatus();
}

bool WinMacPasswordManager::RemovePassword() { return RemovePasswordFile(); }
#endif  // _WIN32 | __APPLE__

// We use plain text file for password storage on Linux. If you port this module
// to other Linux distro, you might want to implement a new password manager
// which adopts some secure mechanism such like gnome-keyring.
#if defined(__linux__) || defined(__wasm__)
typedef PlainPasswordManager DefaultPasswordManager;
#endif  // __linux__ || __wasm__

// Windows or Mac
#if (defined(_WIN32) || defined(__APPLE__))
typedef WinMacPasswordManager DefaultPasswordManager;
#endif  // (defined(_WIN32) || defined(__APPLE__))

namespace {

constinit absl::Mutex g_mutex(absl::kConstInit);

class PasswordManagerImpl {
 public:
  PasswordManagerImpl() = delete;
  ~PasswordManagerImpl() = delete;

  static bool InitPassword() {
    absl::MutexLock l(g_mutex);
    return InitPasswordUnlocked();
  }

  static bool GetPassword(std::string* password) {
    if (password == nullptr) {
      return false;
    }
    absl::MutexLock l(g_mutex);
    const absl::Status status = DefaultPasswordManager::ReadPassword(password);
    if (status.ok()) {
      return true;
    }
    if (!CanReplacePassword(status)) {
      LOG(ERROR) << "Cannot read shared password: " << status;
      return false;
    }
    if (!InitPasswordUnlocked()) {
      return false;
    }
    return DefaultPasswordManager::ReadPassword(password).ok();
  }

  static bool RemovePassword() {
    absl::MutexLock l(g_mutex);
#ifdef _WIN32
    ProcessMutex lock("encrypt-key");
    if (!lock.Lock()) {
      return false;
    }
#endif
    return DefaultPasswordManager().RemovePassword();
  }

 private:
  static bool CanReplacePassword(const absl::Status& status) {
    return absl::IsNotFound(status) || absl::IsDataLoss(status);
  }

  static bool InitPasswordUnlocked() {
#ifdef _WIN32
    ProcessMutex lock("encrypt-key");
    if (!lock.Lock()) {
      // The other process may have just published its complete key.
      std::string password;
      return DefaultPasswordManager::ReadPassword(&password).ok();
    }
#endif
    std::string password;
    const absl::Status status = DefaultPasswordManager::ReadPassword(&password);
    if (status.ok()) {
      return true;
    }
    if (!CanReplacePassword(status)) {
      LOG(ERROR) << "Cannot read shared password: " << status;
      return false;
    }
    if (absl::IsDataLoss(status)) {
      LOG(WARNING) << "Replacing invalid shared password: " << status;
    }
    return DefaultPasswordManager::SetPassword(CreateRandomPassword());
  }
};
}  // namespace

bool PasswordManager::InitPassword() {
  return PasswordManagerImpl::InitPassword();
}

bool PasswordManager::GetPassword(std::string* password) {
  return PasswordManagerImpl::GetPassword(password);
}

// remove current password
bool PasswordManager::RemovePassword() {
  return PasswordManagerImpl::RemovePassword();
}
}  // namespace mozc
