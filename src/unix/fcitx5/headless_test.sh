#!/usr/bin/env bash
# Copyright 2026, mozc-ko contributors.
# SPDX-License-Identifier: BSD-3-Clause

set -euo pipefail
cd "$(dirname "$0")/../.."
server=$(realpath bazel-bin/server/mozc_server)
addon=$(realpath bazel-bin/unix/fcitx5/fcitx5-mozc-ko.so)
fcitx_libdir=$(pkg-config --variable=libdir Fcitx5Core)/fcitx5
fcitx_datadir=$(pkg-config --variable=prefix Fcitx5Core)/share/fcitx5
fcitx_version=$(pkg-config --modversion Fcitx5Core)
temp=$(mktemp -d)
server_pid=
cleanup() {
  local status=$?
  if [[ -n "$server_pid" ]]; then
    kill "$server_pid" 2>/dev/null || true
    wait "$server_pid" 2>/dev/null || true
  fi
  if ((status != 0)) && [[ -f "$temp/server.log" ]]; then
    cat "$temp/server.log" >&2
  fi
  rm -rf -- "$temp"
}
trap cleanup EXIT

mkdir -p "$temp"/{runtime,config/mozc,config/fcitx5,lib,share/addon,share/inputmethod}
chmod 700 "$temp/runtime"
cp "$addon" "$temp/lib/"
cp unix/fcitx5/mozc-ko-addon.conf "$temp/share/addon/mozc-ko.conf"
cp unix/fcitx5/mozc-ko.conf "$temp/share/inputmethod/"
for addon_name in testfrontend testui; do
  sed "s/@PROJECT_VERSION@/$fcitx_version/g" \
    "$fcitx_datadir/testing/addon/$addon_name.conf" > "$temp/share/addon/$addon_name.conf"
done
cat > "$temp/config/fcitx5/profile" <<'EOF'
[Groups/0]
Name=Default
Default Layout=us
DefaultIM=mozc-ko
[Groups/0/Items/0]
Name=mozc-ko
[GroupOrder]
0=Default
EOF
printf '[Behavior]\nAllowInputMethodForPassword=True\n' > "$temp/config/fcitx5/config"
echo 'hanja_learning: false' > "$temp/config/mozc/korean-fcitx5.textproto"

"${CXX:-c++}" -std=c++20 unix/fcitx5/headless_test.cc -o "$temp/headless_test" \
  $(pkg-config --cflags --libs Fcitx5Core Fcitx5Module)
export MOZC_KO_PROFILE_DIR="$temp/config/mozc"
export XDG_CONFIG_HOME="$temp/config"
export XDG_DATA_HOME="$temp/share"
export XDG_RUNTIME_DIR="$temp/runtime"
export FCITX_DATA_DIRS="$temp/share:$fcitx_datadir"
export FCITX_ADDON_DIRS="$temp/lib:$fcitx_libdir"
export MOZC_KO_SERVER="$server"
unset DISPLAY WAYLAND_DISPLAY DBUS_SESSION_BUS_ADDRESS
"$server" --fcitx5_korean --log_dir="$temp" > "$temp/server.log" 2>&1 &
server_pid=$!
for ((attempt = 0; attempt < 100; ++attempt)); do
  kill -0 "$server_pid"
  if [[ -f "$MOZC_KO_PROFILE_DIR/.mozc-ko-fcitx5-v1.ipc" ]]; then
    break
  fi
  sleep 0.02
done
if timeout 20 "$temp/headless_test" -D --disable all \
  --enable mozc-ko,testfrontend,testui -u testui > "$temp/headless.log" 2>&1; then
  grep -E '^(PASS |Warm key-to-Fcitx)' "$temp/headless.log"
else
  cat "$temp/headless.log" >&2
  exit 1
fi
