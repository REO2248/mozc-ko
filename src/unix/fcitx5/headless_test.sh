#!/usr/bin/env bash
# Copyright 2026, mozc-ko contributors.
# SPDX-License-Identifier: BSD-3-Clause

set -euo pipefail
if (( $# > 1 )); then
  echo 'Usage: headless_test.sh [EXTRACTED_INSTALL_ROOT]' >&2
  exit 2
fi
stage=
if [[ $# == 1 ]]; then
  stage=$(realpath -e -- "$1")
fi
cd "$(dirname "$0")/../.."
fcitx_libdir="$(pkg-config --variable=libdir Fcitx5Core)/fcitx5"
prefix=$(pkg-config --variable=prefix Fcitx5Core)
fcitx_datadir="$prefix/share/fcitx5"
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

mkdir -p "$temp"/{runtime,config/fcitx5,share/addon}
chmod 700 "$temp/runtime"
if [[ -n "$stage" ]]; then
  DESTDIR="$stage" bash ../packaging/linux/install.sh --check
  server="$stage$prefix/bin/mozc-ko-server"
  addon_dir="$stage$fcitx_libdir"
  data_dir="$stage$fcitx_datadir"
else
  server=$(realpath -e "${BAZEL_BIN:-bazel-bin}/unix/fcitx5/mozc-ko-server")
  addon_dir=$(realpath -e "${BAZEL_BIN:-bazel-bin}/unix/fcitx5")
  data_dir="$temp/share"
  mkdir -p "$data_dir/inputmethod"
  cp unix/fcitx5/mozc-ko-addon.conf "$data_dir/addon/mozc-ko.conf"
  cp unix/fcitx5/mozc-ko.conf "$data_dir/inputmethod/"
fi
test -r "$addon_dir/fcitx5-mozc-ko.so"
test -r "$data_dir/addon/mozc-ko.conf"
test -r "$data_dir/inputmethod/mozc-ko.conf"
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
export FCITX_DATA_DIRS="$temp/share${stage:+:$data_dir}:$fcitx_datadir"
export FCITX_ADDON_DIRS="$addon_dir:$fcitx_libdir"
unset DISPLAY WAYLAND_DISPLAY DBUS_SESSION_BUS_ADDRESS
# Default to relaxed functional checks. Set to 0 to exercise the production
# IPC and candidate budgets throughout the suite.
export MOZC_KO_TEST_RELAXED_TIMING="${MOZC_KO_TEST_RELAXED_TIMING:-1}"
"$server" --log_dir="$temp" > "$temp/server.log" 2>&1 &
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
printf 'layout: DUBEOLSIK\nhanja_learning: false\nno_space_mode: true\n' > "$MOZC_KO_PROFILE_DIR/korean-fcitx5.textproto"
export MOZC_KO_TEST_SERVER_PID="$server_pid"
headless=("$temp/headless_test" -D --disable all
          --enable mozc-ko,testfrontend,mozc-ko-test-ui,notifications
          -u mozc-ko-test-ui)
kill -STOP "$server_pid"
state=
for ((attempt = 0; attempt < 100; ++attempt)); do
  read -r _ _ state _ < "/proc/$server_pid/stat"
  if [[ "$state" == T ]]; then
    break
  fi
  sleep 0.02
done
if [[ "$state" != T ]]; then
  echo 'Korean server did not stop for the IPC deadline probe' >&2
  exit 1
fi
if MOZC_KO_TEST_RELAXED_TIMING=0 MOZC_KO_TEST_KEY_DEADLINE=1 \
    timeout 20 "${headless[@]}" > "$temp/deadline.log" 2>&1; then
  grep '^PASS ' "$temp/deadline.log"
else
  cat "$temp/deadline.log" >&2
  exit 1
fi
kill -CONT "$server_pid"

if MOZC_KO_TEST_RELAXED_TIMING=0 MOZC_KO_TEST_IPC_RACE=1 \
    timeout 20 "${headless[@]}" > "$temp/race.log" 2>&1; then
  grep '^PASS ' "$temp/race.log"
else
  cat "$temp/race.log" >&2
  exit 1
fi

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

bad_config="$temp/config/fcitx5/conf/mozc-ko.conf"
rm -- "$bad_config"

while IFS='|' read -r layout label; do
  printf 'layout: %s\n' "$layout" > "$MOZC_KO_PROFILE_DIR/korean-fcitx5.textproto"
  if MOZC_KO_TEST_LEGACY_LAYOUT="$label" timeout 20 "${headless[@]}" > "$temp/migration.log" 2>&1; then
    grep '^PASS ' "$temp/migration.log"
  else
    cat "$temp/migration.log" >&2
    exit 1
  fi
  rm -- "$bad_config"
done <<'EOF'
SHIN_SEBEOLSIK_P2|신세벌식 P2
SHIN_SEBEOLSIK_2012|신세벌식 2012
SEBEOLSIK_2014|갈마들이 공세벌식 3-2014
EOF

check_bad_config_at_startup() {
  if MOZC_KO_BAD_CONFIG_AT_STARTUP="$1" timeout 20 "${headless[@]}" > "$temp/startup.log" 2>&1; then
    grep '^PASS ' "$temp/startup.log"
  else
    cat "$temp/startup.log" >&2
    return 1
  fi
}

mkdir "$bad_config"
check_bad_config_at_startup unreadable
rmdir "$bad_config"
printf '[\nIncognito True\nHanjaLearning False\nHistoryPolicy disabled\n' > "$bad_config"
check_bad_config_at_startup malformed
printf 'Incognito=False\nHanjaLearning=True\n' > "$bad_config"
check_bad_config_at_startup partial
