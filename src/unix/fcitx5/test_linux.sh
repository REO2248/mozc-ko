#!/usr/bin/env bash
# Copyright 2026, mozc-ko contributors.
# SPDX-License-Identifier: BSD-3-Clause

set -euo pipefail
cd "$(dirname "$0")/../.."
export CC="${CC:-clang}"
"${BAZEL:-bazelisk}" --host_jvm_args=-Xmx3g test -c opt --test_output=errors "$@" --jobs=4 \
  //unix/fcitx5:mozc-ko-server //unix/fcitx5:fcitx5-mozc-ko.so \
  //unix/fcitx5:key_event_test //unix/fcitx5:korean_ipc_test \
  //unix/fcitx5:settings_test //session:all
bash unix/fcitx5/headless_test.sh
