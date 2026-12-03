#!/usr/bin/env bash
# Copyright 2026, mozc-ko contributors.
# SPDX-License-Identifier: BSD-3-Clause

set -euo pipefail
umask 022
script_dir=$(cd -- "$(dirname -- "$0")" && pwd)
bin_dir=$(realpath -e -- "${1:?Usage: build-deb.sh BAZEL_BIN VERSION OUTPUT_DIRECTORY}")
version=${2:?Supply an explicit Debian package VERSION}
out=${3:?Supply an output directory}
dpkg --validate-version "$version"
arch=$(dpkg --print-architecture)
prefix=/usr
libdir="/usr/lib/$(dpkg-architecture -a"$arch" -qDEB_HOST_MULTIARCH)"
if [[ $(pkg-config --variable=prefix Fcitx5Core) != "$prefix" ||
      $(pkg-config --variable=libdir Fcitx5Core) != "$libdir" ]]; then
  printf 'Debian packaging requires Fcitx5Core.pc with prefix=%s and libdir=%s\n' \
    "$prefix" "$libdir" >&2
  exit 1
fi
mkdir -p -- "$out"
out=$(realpath -e -- "$out")
work=$(mktemp -d)
archive=
cleanup() {
  rm -rf -- "$work"
  if [[ -n "$archive" ]]; then
    rm -f -- "$archive"
  fi
}
trap cleanup EXIT

package_dir=debian/fcitx5-mozc-ko
stage="$work/$package_dir"
DESTDIR="$stage" bash "$script_dir/install.sh" "$bin_dir"

mkdir -p "$stage/DEBIAN"
printf 'Source: fcitx5-mozc-ko\n\nPackage: fcitx5-mozc-ko\nArchitecture: any\n' \
  > "$work/debian/control"
deps=$(cd "$work" && dpkg-shlibdeps -O \
  -e"$package_dir$prefix/bin/mozc-ko-server" \
  -e"$package_dir$libdir/fcitx5/fcitx5-mozc-ko.so")
deps=${deps#shlibs:Depends=}
fcitx_version=$(pkg-config --modversion Fcitx5Core)

doc="$stage$prefix/share/doc/fcitx5-mozc-ko"
cat "$doc/NOTICE" "$doc/LICENSE" "$doc/third-party-licenses.txt" \
  "$doc/libhangul-NOTICE" "$doc/hanja-context-NOTICE" "$doc/ko-morph-NOTICE" \
  "$doc/ko-predict-NOTICE" "$doc/ko-typo-LICENSE" "$doc/LICENSE.unicode" \
  "$doc/ko-spacing-NOTICE" "$doc/Fcitx5-LGPL-2.1-or-later.txt" \
  "$doc/CC-BY-2.0-FR.txt" "$doc/KOGL-Type-1.txt" "$doc/CC0-1.0.txt" > "$doc/copyright"
sed "1s/@VERSION@/$version/" "$script_dir/changelog.Debian" |
  gzip -n -9 > "$doc/changelog.Debian.gz"
gzip -n -9 "$stage$prefix/share/man/man1/mozc-ko-server.1"
size=$(du -sk --exclude=DEBIAN "$stage" | cut -f1)
cat > "$stage/DEBIAN/control" <<EOF
Package: fcitx5-mozc-ko
Version: $version
Architecture: $arch
Section: utils
Priority: optional
Maintainer: mozc-ko contributors <49685454+REO2248@users.noreply.github.com>
Installed-Size: $size
Depends: fcitx5 (>= $fcitx_version), hicolor-icon-theme, $deps
Description: Korean input method for Fcitx 5
 Supports Hangul composition, Hanja conversion and Korean word suggestions.
EOF

name="fcitx5-mozc-ko_${version#*:}_$arch.deb"
archive=$(mktemp -- "$out/.fcitx5-mozc-ko.XXXXXXXX")
dpkg-deb --root-owner-group --threads-max=2 --build "$stage" "$archive"
chmod 644 "$archive"
mv -- "$archive" "$out/$name"
printf '%s\n' "$out/$name"
