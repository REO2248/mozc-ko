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
    kill -CONT "$server_pid" 2>/dev/null || true
    kill "$server_pid" 2>/dev/null || true
    wait "$server_pid" 2>/dev/null || true
  fi
  if ((status != 0)) && [[ -f "$temp/server.log" ]]; then
    cat "$temp/server.log" >&2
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
cat > "$temp/share/addon/notifications.conf" <<'EOF'
[Addon]
Name=Mozc Korean test notifications
Type=StaticLibrary
Library=notifications
Category=Module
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
"$server" --fcitx5_korean --log_dir="$temp" > "$temp/server.log" 2>&1 &
server_pid=$!
for ((attempt = 0; attempt < 100; ++attempt)); do
  kill -0 "$server_pid"
  if grep -q "Korean Fcitx5 endpoint ready" "$temp/server.log"; then
    break
  fi
  sleep 0.02
done
if ! grep -q "Korean Fcitx5 endpoint ready" "$temp/server.log" ||
   [[ ! -d "$MOZC_KO_PROFILE_DIR" ]]; then
  echo 'Korean server failed to create a fresh profile and listen' >&2
  exit 1
fi
echo 'PASS server starts with a fresh profile and missing parents'
printf 'hanja_learning: false\nno_space_mode: true\n' > "$MOZC_KO_PROFILE_DIR/korean-fcitx5.textproto"
export MOZC_KO_TEST_SERVER_PID="$server_pid"
headless=("$temp/headless_test" -D --disable all
          --enable mozc-ko,testfrontend,mozc-ko-test-ui,notifications
          -u mozc-ko-test-ui)
if timeout 20 "${headless[@]}" > "$temp/headless.log" 2>&1; then
  mapfile -t deletions < <(sed -nE 's/.*DeleteSurrounding: (-?[0-9]+ [0-9]+)$/\1/p' "$temp/headless.log")
  if [[ "${deletions[*]}" != '0 1 -1 1 -10 10 -1 1 -1 1 -6 6' ]]; then
    cat "$temp/headless.log" >&2
    echo 'Unexpected surrounding-text deletions' >&2
    exit 1
  fi
  grep -E '^(PASS |Warm key-to-Fcitx)' "$temp/headless.log"
else
  cat "$temp/headless.log" >&2
  exit 1
fi

mv "$temp/config/fcitx5/conf/mozc-ko.conf" "$temp/settings-backup.conf"
mkdir "$temp/config/fcitx5/conf/mozc-ko.conf"
if MOZC_KO_BAD_CONFIG_AT_STARTUP=1 timeout 20 "${headless[@]}" > "$temp/startup.log" 2>&1; then
  grep '^PASS ' "$temp/startup.log"
else
  cat "$temp/startup.log" >&2
  exit 1
fi
