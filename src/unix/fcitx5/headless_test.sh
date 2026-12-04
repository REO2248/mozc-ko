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
restart_client_pid=
stop_server() {
  if [[ -n "$server_pid" ]]; then
    kill -CONT "$server_pid" 2>/dev/null || true
    kill "$server_pid" 2>/dev/null || true
    wait "$server_pid" 2>/dev/null || true
    server_pid=
  fi
}
cleanup() {
  local status=$?
  if [[ -n "$restart_client_pid" ]]; then
    kill "$restart_client_pid" 2>/dev/null || true
    wait "$restart_client_pid" 2>/dev/null || true
  fi
  stop_server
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
start_server() {
  : > "$temp/server.log"
  "$server" --log_dir="$temp" >> "$temp/server.log" 2>&1 &
  server_pid=$!
  # "endpoint ready" only means listen() succeeded; startup may still be slow
  # under load, so wait against a wall-clock deadline instead of a fixed count.
  local deadline=$((SECONDS + 20))
  while ((SECONDS < deadline)); do
    kill -0 "$server_pid" 2>/dev/null || return 1
    if grep -q "Korean Fcitx5 endpoint ready" "$temp/server.log" &&
       [[ -d "$MOZC_KO_PROFILE_DIR" ]]; then
      return 0
    fi
    sleep 0.02
  done
  echo 'Korean server failed to create a fresh profile and listen' >&2
  return 1
}
# Wait for the headless client to publish its restart request. Under load the
# client's own startup and 가 composition can take longer than a fixed count of
# polls, so use a generous wall-clock ceiling like start_server and only stop
# early when the client has already exited.
wait_for_restart_request() {
  local log=$1
  local what=$2
  local deadline=$((SECONDS + 60))
  while ((SECONDS < deadline)); do
    if [[ -f "$temp/restart/request" ]]; then
      return 0
    fi
    if ! kill -0 "$restart_client_pid" 2>/dev/null; then
      break
    fi
    sleep 0.02
  done
  cat "$log" >&2
  echo "Headless client did not request $what" >&2
  return 1
}
start_server
echo 'PASS server starts with a fresh profile and missing parents'
printf 'layout: DUBEOLSIK\nhanja_learning: false\nno_space_mode: true\n' > "$MOZC_KO_PROFILE_DIR/korean-fcitx5.textproto"
export MOZC_KO_TEST_SERVER_PID="$server_pid"
addons=mozc-ko,testfrontend,mozc-ko-test-ui,notifications
headless=("$temp/headless_test" -D --disable all -u mozc-ko-test-ui)
switch_headless=("${headless[@]}" --enable "$addons,testim")
headless+=(--enable "$addons")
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

rm -- "$bad_config"
printf 'layout: DUBEOLSIK\nhanja_learning: false\n' > "$MOZC_KO_PROFILE_DIR/korean-fcitx5.textproto"
stop_server
mkdir "$temp/restart"
MOZC_KO_TEST_RESTART_DIR="$temp/restart" timeout 20 "${headless[@]}" > "$temp/restart.log" 2>&1 &
restart_client_pid=$!
wait_for_restart_request "$temp/restart.log" a server restart
start_server
: > "$temp/restart/ready"
if wait "$restart_client_pid"; then
  grep '^PASS ' "$temp/restart.log"
else
  cat "$temp/restart.log" >&2
  exit 1
fi
restart_client_pid=

# Restart while a composition is live. The stale session must commit exactly
# once and pass Space, then the same input context must recover even if the
# replacement server is not scheduled for the first few keys. The IPC race
# proxy injects the timeout deterministically so the test can run under the
# production key deadline instead of the relaxed one.
rm -f -- "$temp/restart/request" "$temp/restart/ready"
MOZC_KO_TEST_RESTART_DIR="$temp/restart" \
MOZC_KO_TEST_RESTART_DURING_COMPOSITION=1 \
MOZC_KO_TEST_IPC_RACE=1 \
MOZC_KO_TEST_RELAXED_TIMING=0 \
  timeout 75 "${headless[@]}" > "$temp/restart_composition.log" 2>&1 &
restart_client_pid=$!
wait_for_restart_request "$temp/restart_composition.log" a restart during composition
stop_server
start_server
: > "$temp/restart/ready"
if wait "$restart_client_pid"; then
  grep '^PASS ' "$temp/restart_composition.log"
else
  cat "$temp/restart_composition.log" >&2
  exit 1
fi
restart_client_pid=

mkdir -p "$temp/share/inputmethod"
sed "s/@PROJECT_VERSION@/$fcitx_version/g" \
  "$fcitx_datadir/testing/addon/testim.conf" > "$temp/share/addon/testim.conf"
cat > "$temp/share/inputmethod/mozc-ko-test-im.conf" <<'EOF'
[InputMethod]
Name=Mozc Korean test switch target
LangCode=en
Label=T
Addon=testim
EOF
printf '\n[Groups/0/Items/1]\nName=mozc-ko-test-im\n' >> "$temp/config/fcitx5/profile"
if MOZC_KO_TEST_SWITCH_COMMIT=1 timeout 20 "${switch_headless[@]}" \
    > "$temp/switch.log" 2>&1; then
  grep '^PASS ' "$temp/switch.log"
else
  cat "$temp/switch.log" >&2
  exit 1
fi
