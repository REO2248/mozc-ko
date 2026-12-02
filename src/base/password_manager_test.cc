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

#include <string>

#ifdef _WIN32
#include <wil/resource.h>
#include <windows.h>

#include "base/win32/wide_char.h"
#endif

#include "base/file_util.h"
#include "base/system_util.h"
#include "testing/gunit.h"
#include "testing/mozctest.h"

namespace mozc {
namespace {

class PasswordManagerTest : public testing::TestWithTempUserProfile {};

TEST_F(PasswordManagerTest, PasswordManagerTest) {
  std::string password1, password2;
  EXPECT_TRUE(PasswordManager::InitPassword());
  EXPECT_TRUE(PasswordManager::GetPassword(&password1));
  EXPECT_TRUE(PasswordManager::GetPassword(&password2));
  EXPECT_EQ(password1, password2);
  EXPECT_TRUE(PasswordManager::RemovePassword());
  EXPECT_TRUE(PasswordManager::InitPassword());
  EXPECT_TRUE(PasswordManager::GetPassword(&password2));
  EXPECT_NE(password1, password2);

  EXPECT_TRUE(PasswordManager::RemovePassword());
  EXPECT_TRUE(PasswordManager::InitPassword());
  EXPECT_TRUE(PasswordManager::GetPassword(&password1));
  EXPECT_TRUE(PasswordManager::GetPassword(&password2));
  EXPECT_EQ(password1, password2);
}

#ifdef _WIN32
TEST_F(PasswordManagerTest, UndecryptableKeyIsAtomicallyReplaced) {
  std::string original;
  ASSERT_TRUE(PasswordManager::GetPassword(&original));
  const std::string path = FileUtil::JoinPath(
      SystemUtil::GetUserProfileDirectory(), "encrypt_key.db");
  const std::string temporary = path + ".fixture";
  ASSERT_TRUE(FileUtil::SetContents(temporary, "invalid DPAPI blob").ok());
  ASSERT_TRUE(FileUtil::AtomicRename(temporary, path).ok());

  std::string recovered = "stale";
  ASSERT_TRUE(PasswordManager::GetPassword(&recovered));
  EXPECT_EQ(recovered.size(), original.size());
  EXPECT_NE(recovered, original);
  std::string reopened;
  ASSERT_TRUE(PasswordManager::GetPassword(&reopened));
  EXPECT_EQ(reopened, recovered);
}

TEST_F(PasswordManagerTest, ReadFailurePreservesExistingKey) {
  std::string original;
  ASSERT_TRUE(PasswordManager::GetPassword(&original));
  const std::string path = FileUtil::JoinPath(
      SystemUtil::GetUserProfileDirectory(), "encrypt_key.db");
  const auto contents = FileUtil::GetContents(path);
  ASSERT_TRUE(contents.ok());
  wil::unique_hfile locked(::CreateFileW(win32::Utf8ToWide(path).c_str(),
                                         GENERIC_READ, 0, nullptr,
                                         OPEN_EXISTING, 0, nullptr));
  ASSERT_TRUE(locked.is_valid());
  std::string result = "stale";
  EXPECT_FALSE(PasswordManager::GetPassword(&result));
  EXPECT_TRUE(result.empty());
  locked.reset();

  const auto unchanged = FileUtil::GetContents(path);
  ASSERT_TRUE(unchanged.ok());
  EXPECT_EQ(*unchanged, *contents);
  ASSERT_TRUE(PasswordManager::GetPassword(&result));
  EXPECT_EQ(result, original);
}
#endif

}  // namespace
}  // namespace mozc
