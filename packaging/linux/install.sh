#!/usr/bin/env bash
# Copyright 2026, mozc-ko contributors.
# SPDX-License-Identifier: BSD-3-Clause

set -euo pipefail
package_dir=$(cd -- "$(dirname -- "$0")" && pwd)
repo=$(cd "$package_dir/../.." && pwd)
root=${DESTDIR:-}
case "${1:-}" in
  --check)
    : "${DESTDIR:?Supply an extracted package root}"
    mode=check
    bin_dir=
    ;;
  --uninstall)
    mode=uninstall
    bin_dir=
    root=$(realpath -m -- "${root:-/}")
    root=${root%/}
    remove_paths=()
    ;;
  *)
    mode=install
    bin_dir=$(realpath -e -- "${1:?Usage: install.sh BAZEL_BIN | --check | --uninstall}")
    ;;
esac
libdir=$(pkg-config --variable=libdir Fcitx5Core)
prefix=$(pkg-config --variable=prefix Fcitx5Core)
if [[ "$libdir" != /* || "$prefix" != /* ]]; then
  echo 'Fcitx5Core pkg-config data must provide absolute libdir and prefix' >&2
  exit 1
fi

addon="$bin_dir/unix/fcitx5"
lib="$root$libdir/fcitx5"
share="$root$prefix/share"
doc="$share/doc/fcitx5-mozc-ko"
if [[ "$mode" == check && -d "$share/licenses/fcitx5-mozc-ko" ]]; then
  doc="$share/licenses/fcitx5-mozc-ko"
fi

payload() {
  local source=$1 destination=$2 permissions=${3:-644}
  case "$mode" in
    install) install -Dm"$permissions" -- "$source" "$destination" ;;
    uninstall) remove_paths+=("$destination") ;;
    check)
      if [[ ! -f "$destination" || ! -s "$destination" ]]; then
        printf 'Missing or empty payload file: %s\n' "$destination" >&2
        exit 1
      fi
      ;;
  esac
}

payload "$addon/fcitx5-mozc-ko.so" "$lib/fcitx5-mozc-ko.so" 755
payload "$addon/mozc-ko-server" "$root$prefix/bin/mozc-ko-server" 755
payload "$repo/src/unix/fcitx5/mozc-ko-addon.conf" "$share/fcitx5/addon/mozc-ko.conf"
payload "$repo/src/unix/fcitx5/mozc-ko.conf" "$share/fcitx5/inputmethod/mozc-ko.conf"
payload "$package_dir/fcitx-mozc-ko.svg" "$share/icons/hicolor/scalable/apps/fcitx-mozc-ko.svg"
payload "$package_dir/org.fcitx.Fcitx5.Addon.MozcKorean.metainfo.xml" \
  "$share/metainfo/org.fcitx.Fcitx5.Addon.MozcKorean.metainfo.xml"

man_page="$share/man/man1/mozc-ko-server.1"
if [[ "$mode" == check && -f "$man_page.gz" ]]; then
  man_page="$man_page.gz"
  if [[ "$doc" == "$share/doc/fcitx5-mozc-ko" ]]; then
    payload "" "$doc/copyright"
    payload "" "$doc/changelog.Debian.gz"
  fi
fi
payload "$package_dir/mozc-ko-server.1" "$man_page"
payload "$repo/LICENSE" "$doc/LICENSE"
payload "$package_dir/NOTICE" "$doc/NOTICE"
payload "$addon/third-party-licenses.txt" "$doc/third-party-licenses.txt"
payload "$repo/src/data/libhangul/NOTICE" "$doc/libhangul-NOTICE"
payload "$repo/src/hanja/context_NOTICE" "$doc/hanja-context-NOTICE"
payload "$repo/src/ko_morph/corpus/NOTICE" "$doc/ko-morph-NOTICE"
payload "$repo/src/ko_predict/data/NOTICE" "$doc/ko-predict-NOTICE"
payload "$repo/src/ko_typo/LICENSE" "$doc/ko-typo-LICENSE"
payload "$repo/src/ko_rewriter/data/LICENSE.unicode" "$doc/LICENSE.unicode"
payload "$repo/src/ko_spacing/NOTICE" "$doc/ko-spacing-NOTICE"
for license in Fcitx5-LGPL-2.1-or-later CC-BY-2.0-FR KOGL-Type-1 CC0-1.0; do
  payload "$package_dir/licenses/$license.txt" "$doc/$license.txt"
done

# The original manual instructions used these locations before make install.
if [[ "$mode" == uninstall ]]; then
  remove_paths+=("$root/usr/local/lib/mozc-ko/mozc_server" \
    "$root/usr/local/share/doc/mozc-ko/"{LICENSE,libhangul-NOTICE,ko-predict-NOTICE,ko-typo-LICENSE,LICENSE.unicode,ko-spacing-NOTICE} \
    "$root/usr/share/fcitx5/"{addon,inputmethod}/mozc-ko.conf)

  package_paths=()
  for path in "${remove_paths[@]}"; do
    # Resolve parent directories while retaining the name of a symlink itself.
    resolved="$(realpath -m -- "${path%/*}")/${path##*/}"
    if [[ "$resolved" != "$root/"* ]]; then
      printf 'Refusing to remove a file outside the install root: %s\n' "$path" >&2
      exit 1
    fi
    literal=$(realpath -ms -- "$path")
    package_paths+=("${literal#"$root"}")
    if [[ "$resolved" != "$literal" ]]; then
      package_paths+=("${resolved#"$root"}")
    fi

    case "${resolved#"$root"}" in
      /usr/bin/*|/usr/sbin/*|/usr/lib/*|/usr/lib32/*|/usr/lib64/*|/usr/libx32/*)
        # dpkg can record a legacy path even on a merged-/usr filesystem.
        alias=${resolved#"$root/usr"}
        if [[ $(realpath -m -- "$root${alias%/*}") == "${resolved%/*}" ]]; then
          package_paths+=("$alias")
        fi
        ;;
    esac
  done

  refuse_owned() {
    printf 'Refusing to remove package-owned files. Use your package manager.\n%s\n' "$1" >&2
    exit 1
  }

  # Check the whole removal list before deleting anything.
  if [[ -d "$root/var/lib/dpkg" ]]; then
    patterns=()
    for path in "${package_paths[@]}"; do
      path=${path//\\/\\\\}
      path=${path//\*/\\*}
      path=${path//\[/\\[}
      patterns+=("${path//\?/\\?}")
    done
    status=0
    owners=$(dpkg-query --admindir="$root/var/lib/dpkg" --search -- "${patterns[@]}" 2>/dev/null) || status=$?
    if ((status > 1)); then
      echo 'Could not check dpkg file ownership' >&2
      exit 1
    fi
    # A mixed list can contain both matches and misses and exit with status 1.
    if [[ -n "$owners" ]]; then
      refuse_owned "$owners"
    fi
  fi
  if [[ -d "$root/var/lib/pacman/local" ]] ||
     { [[ -z "$root" ]] && command -v pacman >/dev/null; }; then
    pacman_args=()
    if [[ -n "$root" ]]; then
      pacman_args=(--dbpath "$root/var/lib/pacman")
    fi
    files=$(pacman "${pacman_args[@]}" --query --list --quiet)
    if matches=$(grep -Fx -f <(printf '%s\n' "${package_paths[@]}") <<< "$files"); then
      refuse_owned "$matches"
    elif (($? != 1)); then
      echo 'Could not check pacman file ownership' >&2
      exit 1
    fi
  fi
  rm -f -- "${remove_paths[@]}"
fi
