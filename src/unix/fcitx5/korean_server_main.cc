// Copyright 2026, mozc-ko contributors.
// SPDX-License-Identifier: BSD-3-Clause

#include "absl/log/log.h"
#include "base/init_mozc.h"
#include "base/run_level.h"
#include "unix/fcitx5/korean_ipc.h"

int main(int argc, char** argv) {
  if (mozc::RunLevel::GetRunLevel(mozc::RunLevel::SERVER) >=
      mozc::RunLevel::DENY) {
    LOG(ERROR) << "Do not execute Mozc Korean server as high authority";
    return 1;
  }
  mozc::InitMozc(argv[0], &argc, &argv);
  return mozc::fcitx5ko::RunKoreanServer();
}
