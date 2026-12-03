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
test_pid=
cleanup() {
  local status=$?
  if [[ -n "$test_pid" ]]; then
    kill "$test_pid" 2>/dev/null || true
    wait "$test_pid" 2>/dev/null || true
  fi
  if [[ -n "$server_pid" ]]; then
    kill -CONT "$server_pid" 2>/dev/null || true
    kill "$server_pid" 2>/dev/null || true
    wait "$server_pid" 2>/dev/null || true
  fi
  if ((status != 0)); then
    for log in "$temp/server.log" "$temp/replacement.log" "$temp/headless.log"; do
      [[ ! -f "$log" ]] || cat "$log" >&2
    done
  fi
  rm -rf -- "$temp"
}
trap cleanup EXIT

mkdir -p "$temp"/{runtime,config/fcitx5,lib,share/addon,share/inputmethod}
chmod 700 "$temp/runtime"
cp "$addon" "$temp/lib/"
cp unix/fcitx5/mozc-ko-addon.conf "$temp/share/addon/mozc-ko.conf"
cp unix/fcitx5/mozc-ko.conf "$temp/share/inputmethod/"
sed "s/@PROJECT_VERSION@/$fcitx_version/g" \
  "$fcitx_datadir/testing/addon/testfrontend.conf" > "$temp/share/addon/testfrontend.conf"
cat > "$temp/share/addon/mozc-ko-test-ui.conf" <<'EOF'
[Addon]
Name=Mozc Korean test display
Type=StaticLibrary
Library=mozc-ko-test-ui
Category=UI
EOF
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
printf '[Behavior]\nAllowInputMethodForPassword=False\n' > "$temp/config/fcitx5/config"

"${CXX:-c++}" -std=c++20 unix/fcitx5/headless_test.cc -o "$temp/headless_test" \
  $(pkg-config --cflags --libs Fcitx5Core Fcitx5Module)
export MOZC_KO_PROFILE_DIR="$temp/new/profile/mozc"
export XDG_CONFIG_HOME="$temp/config"
export XDG_DATA_HOME="$temp/share"
export XDG_RUNTIME_DIR="$temp/runtime"
export FCITX_DATA_DIRS="$temp/share:$fcitx_datadir"
export FCITX_ADDON_DIRS="$temp/lib:$fcitx_libdir"
unset DISPLAY WAYLAND_DISPLAY DBUS_SESSION_BUS_ADDRESS
start_server() {
  local log=$1
  local deadline=$((SECONDS + 15))
  "$server" --fcitx5_korean --log_dir="$temp" > "$log" 2>&1 &
  server_pid=$!
  while ((SECONDS < deadline)); do
    kill -0 "$server_pid" || return 1
    if grep -q "Korean Fcitx5 endpoint ready" "$log"; then
      return 0
    fi
    sleep 0.02
  done
  return 1
}
if ! start_server "$temp/server.log" || [[ ! -d "$MOZC_KO_PROFILE_DIR" ]]; then
  echo 'Korean server failed to create a fresh profile and listen' >&2
  exit 1
fi
echo 'PASS server starts with a fresh profile and missing parents'
echo 'hanja_learning: false' > "$MOZC_KO_PROFILE_DIR/korean-fcitx5.textproto"
export MOZC_KO_TEST_SERVER_PID="$server_pid"
export MOZC_KO_TEST_RESTART_DIR="$temp/restart"
mkdir "$MOZC_KO_TEST_RESTART_DIR"
timeout 75 "$temp/headless_test" -D --disable all \
  --enable mozc-ko,testfrontend,mozc-ko-test-ui -u mozc-ko-test-ui > "$temp/headless.log" 2>&1 &
test_pid=$!
while kill -0 "$test_pid" 2>/dev/null && [[ ! -f "$MOZC_KO_TEST_RESTART_DIR/requested" ]]; do
  sleep 0.02
done
if [[ ! -f "$MOZC_KO_TEST_RESTART_DIR/requested" ]]; then
  echo 'The test exited before requesting a converter restart' >&2
  exit 1
fi
kill -KILL "$server_pid"
wait "$server_pid" 2>/dev/null || true
server_pid=
if ! start_server "$temp/replacement.log"; then
  echo 'Replacement Korean server did not become ready' >&2
  exit 1
fi
touch "$MOZC_KO_TEST_RESTART_DIR/ready"
wait "$test_pid"
test_pid=
mapfile -t deletions < <(sed -nE 's/.*DeleteSurrounding: (-?[0-9]+ [0-9]+)$/\1/p' "$temp/headless.log")
if [[ "${deletions[*]}" != '0 1 -1 1 -10 10 -1 1 -1 1 -6 6' ]]; then
  echo 'Unexpected surrounding-text deletions' >&2
  exit 1
fi
grep -E '^(PASS |Warm key-to-Fcitx)' "$temp/headless.log"
