#!/usr/bin/env bash
# Copyright 2026, mozc-ko contributors.
# SPDX-License-Identifier: BSD-3-Clause

set -euo pipefail
repo=$(cd -- "$(dirname -- "$0")/../.." && pwd)
bin_dir=$(realpath -e -- "${1:?Usage: install.sh BAZEL_BIN}")
libdir=$(pkg-config --variable=libdir Fcitx5Core)
prefix=$(pkg-config --variable=prefix Fcitx5Core)
if [[ "$libdir" != /* || "$prefix" != /* ]]; then
  echo 'Fcitx5Core pkg-config data must provide absolute libdir and prefix' >&2
  exit 1
fi

addon="$bin_dir/unix/fcitx5"
lib="${DESTDIR:-}$libdir/fcitx5"
share="${DESTDIR:-}$prefix/share"
doc="$share/doc/fcitx5-mozc-ko"
install -Dm755 "$addon/fcitx5-mozc-ko.so" "$lib/fcitx5-mozc-ko.so"
install -Dm755 "$addon/mozc-ko-server" "${DESTDIR:-}$prefix/bin/mozc-ko-server"
install -Dm644 "$repo/src/unix/fcitx5/mozc-ko-addon.conf" "$share/fcitx5/addon/mozc-ko.conf"
install -Dm644 "$repo/src/unix/fcitx5/mozc-ko.conf" "$share/fcitx5/inputmethod/mozc-ko.conf"
install -Dm644 "$repo/packaging/linux/fcitx-mozc-ko.svg" "$share/icons/hicolor/scalable/apps/fcitx-mozc-ko.svg"
install -Dm644 "$repo/packaging/linux/org.fcitx.Fcitx5.Addon.MozcKorean.metainfo.xml" \
  "$share/metainfo/org.fcitx.Fcitx5.Addon.MozcKorean.metainfo.xml"

install -Dm644 "$repo/LICENSE" "$doc/LICENSE"
install -Dm644 "$repo/packaging/linux/NOTICE" "$doc/NOTICE"
install -Dm644 "$addon/third-party-licenses.txt" "$doc/third-party-licenses.txt"
install -Dm644 "$repo/src/data/libhangul/NOTICE" "$doc/libhangul-NOTICE"
install -Dm644 "$repo/src/hanja/context_NOTICE" "$doc/hanja-context-NOTICE"
install -Dm644 "$repo/src/ko_morph/corpus/NOTICE" "$doc/ko-morph-NOTICE"
install -Dm644 "$repo/src/ko_predict/data/NOTICE" "$doc/ko-predict-NOTICE"
install -Dm644 "$repo/src/ko_typo/LICENSE" "$doc/ko-typo-LICENSE"
install -Dm644 "$repo/src/ko_rewriter/data/LICENSE.unicode" "$doc/LICENSE.unicode"
install -Dm644 "$repo/src/ko_spacing/NOTICE" "$doc/ko-spacing-NOTICE"
