#!/usr/bin/env bash
# Copyright 2026, mozc-ko contributors.
# SPDX-License-Identifier: BSD-3-Clause

set -euo pipefail
cd "$(dirname "$0")/../.."
server=$(realpath "${BAZEL_BIN:-bazel-bin}/server/mozc_server")
addon=$(realpath "${BAZEL_BIN:-bazel-bin}/unix/fcitx5/fcitx5-mozc-ko.so")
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
OnDemand=True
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
layouts="$XDG_CONFIG_HOME/mozc-ko/layouts"
mkdir -p "$layouts"
{
  cat <<'EOF'
id: "demo"
name: "새 자판"
automaton: "demo"
key { key: "KeyR" jamo: "Lㄴ" }
key { key: "KeyK" jamo: "Vㅏ" }
EOF
  printf 'key { key: "KeyF" text: "%s" }\n' "$(printf 'x%.0s' {1..8192})"
} > "$layouts/keymap_demo.textproto"
echo 'id: "demo" base: "sebeolsik"' > "$layouts/automaton_demo.textproto"
echo 'invalid layout' > "$layouts/keymap_bad.textproto"
echo 'id: "empty" name: "Empty" automaton: "dubeolsik"' > "$layouts/keymap_empty.textproto"
printf 'id: "oversized" name: "Oversized" base: "dubeolsik"\nkey { key: "KeyF" text: "%s" }\n' \
  "$(printf 'x%.0s' {1..20480})" > "$layouts/keymap_oversized.textproto"
padding=$(printf 'x%.0s' {1..24000})
for ((number = 0; number < 120; ++number)); do
  printf 'id: "stress-%d" name: "Stress test" base: "dubeolsik"\n# %s\n' "$number" "$padding" \
    > "$layouts/keymap_stress-$number.textproto"
done
cat > "$temp/old.xml" <<'EOF'
<hangul-keyboard type="jamo-yet" id="old">
  <map id="0"><item key="0x73" value="0x1102"/></map>
  <combination id="0">
    <item first="0x1102" second="0x1102" result="0x1114"/>
  </combination>
</hangul-keyboard>
EOF
python3 ../tools/ko/import_layout.py "$temp/old.xml" --id old --output "$layouts" >/dev/null

test_dbus_config() {
  local temp=$1
  MOZC_KO_PROFILE_DIR="$temp/dbus-profile" MOZC_KO_TEST_CONFIG_DBUS=1 \
    "$temp/headless_test" -D --disable all \
    --enable mozc-ko,dbus,keyboard,notifications > "$temp/dbus.log" 2>&1 &
  pid=$!
  trap 'kill "$pid" 2>/dev/null || true; wait "$pid" 2>/dev/null || true' EXIT
  config=fcitx://config/inputmethod/mozc-ko
  controller=(busctl --user --timeout=3s call org.fcitx.Fcitx5 /controller org.fcitx.Fcitx.Controller1)
  get() { "${controller[@]}" GetConfig s "$config"; }
  set_layout() { "${controller[@]}" SetConfig sv "$config" "a{sv}" 1 Layout s "$1"; }
  # Ask the bus itself so a premature call cannot activate the system fcitx5.
  owned=false
  for ((attempt = 0; attempt < 200; ++attempt)); do
    if busctl --user --timeout=1s call org.freedesktop.DBus \
        /org/freedesktop/DBus org.freedesktop.DBus NameHasOwner \
        s org.fcitx.Fcitx5 2>/dev/null | grep -q 'b true'; then
      owned=true
      break
    fi
    sleep 0.02
  done
  [[ $owned == true ]]
  get > "$temp/dbus-initial"
  # busctl escapes non-ASCII strings, so match the stable layout ID.
  grep -q 's "demo"' "$temp/dbus-initial"
  set_layout demo
  get > "$temp/dbus-saved"
  grep -q '"Layout" s "demo"' "$temp/dbus-saved"
  file="$XDG_CONFIG_HOME/fcitx5/conf/mozc-ko.conf"
  grep -Fxq "Layout=demo" "$file"
  printf "Layout=old\n" > "$file"
  "${controller[@]}" ReloadAddonConfig s mozc-ko
  get > "$temp/dbus-reloaded"
  grep -q '"Layout" s "old"' "$temp/dbus-reloaded"

  rm "$file"
  mkdir "$file" # Blocks the final rename even when running as root.
  if set_layout demo > "$temp/dbus-save-error" 2>&1; then exit 1; fi
  grep -q "Could not save the Hangul layout selection" "$temp/dbus-save-error"
  get > "$temp/dbus-after-failure"
  grep -q '"Layout" s "old"' "$temp/dbus-after-failure"
  grep -q "Could not save the Hangul layout selection" "$temp/dbus-after-failure"
  grep -q "Test desktop notification: Could not save the Hangul layout selection" "$temp/dbus.log"
  rmdir "$file"
  set_layout @settings
  get > "$temp/dbus-after-recovery"
  grep -q '"Layout" s "@settings"' "$temp/dbus-after-recovery"
  if grep -q "Could not save the Hangul layout selection" "$temp/dbus-after-recovery"; then exit 1; fi
}
export -f test_dbus_config
if ! timeout 15 dbus-run-session -- bash -euo pipefail -c 'test_dbus_config "$1"' bash "$temp"; then
  cat "$temp"/dbus-* "$temp/dbus.log" 2>/dev/null || true
  echo 'Fcitx5 input method D-Bus configuration test failed' >&2
  exit 1
fi
echo 'PASS Fcitx input method D-Bus settings, save, reload, save error and recovery'

"$server" --fcitx5_korean --log_dir="$temp" > "$temp/server.log" 2>&1 &
server_pid=$!
for ((attempt = 0; attempt < 500; ++attempt)); do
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
echo 'hanja_learning: false' > "$MOZC_KO_PROFILE_DIR/korean-fcitx5.textproto"
export MOZC_KO_TEST_SERVER_PID="$server_pid"
if timeout 20 "$temp/headless_test" -D --disable all \
  --enable mozc-ko,testfrontend,mozc-ko-test-ui -u mozc-ko-test-ui > "$temp/headless.log" 2>&1; then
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
