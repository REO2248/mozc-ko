#!/usr/bin/env bash
# Copyright 2026, mozc-ko contributors.
# SPDX-License-Identifier: BSD-3-Clause

set -euo pipefail
cd -- "$(dirname -- "$0")/../.."
packaging=$PWD/packaging/linux
bin_dir=${1:-$PWD/src/bazel-bin}
temp=$(mktemp -d)
trap 'rm -rf -- "$temp"' EXIT

direct="$temp/direct"
make -C "$packaging" install BAZEL_BIN="$bin_dir" DESTDIR="$direct"
DESTDIR="$direct" bash "$packaging/install.sh" --check
mkdir -p "$direct/usr/local/lib/mozc-ko" "$direct/usr/local/share/doc/mozc-ko" \
  "$direct/home/test/.config/mozc-ko"
touch "$direct/usr/local/lib/mozc-ko/mozc_server" "$direct/usr/local/share/doc/mozc-ko/LICENSE.unicode" \
  "$direct/home/test/.config/mozc-ko/hanja-history.db"
make -C "$packaging" uninstall DESTDIR="$direct"
make -C "$packaging" uninstall DESTDIR="$direct"
test -z "$(find "$direct/usr" -type f -print)"
test -f "$direct/home/test/.config/mozc-ko/hanja-history.db"
echo 'PASS direct and legacy uninstall preserve the user profile'

version=0.1.0-2
bash "$packaging/build-deb.sh" "$bin_dir" "$version" "$temp"
deb="$temp/fcitx5-mozc-ko_${version}_$(dpkg --print-architecture).deb"
bash "$packaging/test-uninstall.sh" "$deb"
stage="$temp/extracted"
dpkg-deb -x "$deb" "$stage"
DESTDIR="$stage" bash "$packaging/install.sh" --check
test ! -e "$stage/usr/local"
share="$stage/usr/share"
doc="$share/doc/fcitx5-mozc-ko"
licenses=(Fcitx5-LGPL-2.1-or-later CC-BY-2.0-FR KOGL-Type-1 CC0-1.0)
for license in "${licenses[@]}"; do
  cmp "$packaging/licenses/$license.txt" "$doc/$license.txt"
  cat "$doc/$license.txt" >> "$temp/license-terms"
done
tail -c "$(wc -c < "$temp/license-terms")" "$doc/copyright" | cmp - "$temp/license-terms"
gzip -cd "$doc/changelog.Debian.gz" | grep -Fx "fcitx5-mozc-ko ($version) unstable; urgency=medium"
gzip -cd "$share/man/man1/mozc-ko-server.1.gz" | cmp - "$packaging/mozc-ko-server.1"
echo 'PASS Debian payload includes offline terms, changelog and man page'

required=("$share/icons/hicolor/scalable/apps/fcitx-mozc-ko.svg" \
  "$share/metainfo/org.fcitx.Fcitx5.Addon.MozcKorean.metainfo.xml" \
  "$doc/NOTICE" "$doc/copyright" "$doc/changelog.Debian.gz")
for license in "${licenses[@]}"; do
  required+=("$doc/$license.txt")
done
for path in "${required[@]}"; do
  mv "$path" "$temp/absent"
  if bash src/unix/fcitx5/headless_test.sh "$stage" > "$temp/probe.log" 2>&1; then
    printf 'Headless test accepted missing file: %s\n' "$path" >&2
    exit 1
  fi
  grep -F "Missing or empty payload file: $path" "$temp/probe.log"
  mv "$temp/absent" "$path"
done
echo 'PASS headless test rejects missing package assets and licence texts'

pcfile=$(pkg-config --variable=pcfiledir Fcitx5Core)/Fcitx5Core.pc
mkdir "$temp/pkgconfig"
for variable in prefix libdir; do
  sed "s,^$variable=.*,$variable=/usr/local," "$pcfile" > "$temp/pkgconfig/Fcitx5Core.pc"
  if PKG_CONFIG_PATH="$temp/pkgconfig" bash "$packaging/build-deb.sh" \
       "$bin_dir" "$version" "$temp/rejected" > "$temp/probe.log" 2>&1; then
    printf 'Debian packaging accepted foreign Fcitx5 %s\n' "$variable" >&2
    exit 1
  fi
  grep -F 'Debian packaging requires Fcitx5Core.pc' "$temp/probe.log"
  test ! -e "$temp/rejected"
done
echo 'PASS Debian packaging rejects foreign Fcitx5 prefixes and library paths before staging'
