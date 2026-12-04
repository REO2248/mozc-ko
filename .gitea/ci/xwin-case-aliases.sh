#!/usr/bin/env bash
# Copyright 2026, mozc-ko contributors.
# SPDX-License-Identifier: BSD-3-Clause
#
# lld-link matches library names case-sensitively, but the xwin splat stores
# the Windows SDK and CRT import libraries in lowercase. Create the aliases
# that clang-cl, the SDK headers, and the SDK's own link directives request.
set -euo pipefail
if (( $# != 1 )); then
  echo "Usage: $0 XWIN_ROOT" >&2
  exit 2
fi
root=$(realpath -e -- "$1")

dirs=()
for dir in "$root"/crt/lib/* "$root"/sdk/lib/ucrt/* "$root"/sdk/lib/um/*; do
  if [[ -d "$dir" ]]; then
    dirs+=("$dir")
  fi
done
if (( ${#dirs[@]} == 0 )); then
  echo "No xwin library directories under $root" >&2
  exit 1
fi

# Creates NAME in DIR as a symlink to the lowercase file with the same name.
link_as() {
  local name=$1 dir=$2 source
  source="$dir/${name,,}"
  if [[ -f "$source" && ! -e "$dir/$name" ]]; then
    ln -s -- "${source##*/}" "$dir/$name"
  fi
}

# Most MSVC import libraries start with a capital letter.
for dir in "${dirs[@]}"; do
  for source in "$dir"/*.lib; do
    base=${source##*/}
    link_as "${base^}" "$dir"
  done
done

# Names referenced by #pragma comment(lib, ...) in the SDK headers.
while IFS= read -r name; do
  for dir in "${dirs[@]}"; do
    link_as "$name" "$dir"
  done
done < <(
  grep -rhoE 'comment[[:space:]]*\([[:space:]]*lib[[:space:]]*,[[:space:]]*"[^"]+"' \
    "$root"/sdk/include "$root"/crt/include 2>/dev/null |
    sed -E 's/.*"([^"]+)"$/\1/' | sort -u
)

# Mixed-case import libraries referenced directly by headers and libraries.
mixed=(
  ComCtl32 D2D1 D3D11 D3D12 DirectML DXGI DWrite PathCch UIAutomationCore
  UserEnv WIC Windowscodecs
)
for name in "${mixed[@]}"; do
  for dir in "${dirs[@]}"; do
    link_as "$name.lib" "$dir"
  done
done

count=$(find "${dirs[@]}" -maxdepth 1 -type l | wc -l)
echo "xwin case aliases: $count symlinks"
