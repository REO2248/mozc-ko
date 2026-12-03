#!/usr/bin/env bash
# Copyright 2026, mozc-ko contributors.
# SPDX-License-Identifier: BSD-3-Clause

set -euo pipefail
packaging=$(cd -- "$(dirname -- "$0")" && pwd)
deb=$(realpath -e -- "${1:?Usage: test-uninstall.sh DEB}")
temp=$(mktemp -d)
trap 'rm -rf -- "$temp"' EXIT

root="$temp/dpkg-root"
mkdir -p "$root/var/lib/dpkg"
dpkg_test=(dpkg --root="$root" --log="$temp/dpkg.log" --force-not-root)
"${dpkg_test[@]}" --unpack "$deb"
cp "$root/usr/bin/mozc-ko-server" "$temp/server"

# Simulate a direct install alongside the package-owned server.
pcfile=$(pkg-config --variable=pcfiledir Fcitx5Core)/Fcitx5Core.pc
addon_dir="$root/usr/local/lib/fcitx5"
mkdir -p "$addon_dir" "$temp/pkgconfig"
sed 's,^libdir=.*,libdir=/usr/local/lib,' "$pcfile" > "$temp/pkgconfig/Fcitx5Core.pc"
printf 'Unowned addon\n' > "$addon_dir/fcitx5-mozc-ko.so"

refuse_uninstall() {
  if make -C "$packaging" uninstall DESTDIR="$1" > "$temp/uninstall.log" 2>&1; then
    echo 'Uninstall accepted a package-owned file' >&2
    exit 1
  fi
  grep -F 'Refusing to remove package-owned files' "$temp/uninstall.log"
}

test_dpkg_state() {
  local state
  state=$(dpkg-query --admindir="$root/var/lib/dpkg" -W -f='${db:Status-Status}' fcitx5-mozc-ko)
  test "$state" = "$1"
  PKG_CONFIG_PATH="$temp/pkgconfig" refuse_uninstall "$root"
  grep -F 'fcitx5-mozc-ko: /usr/bin/mozc-ko-server' "$temp/uninstall.log"
  cmp "$temp/server" "$root/usr/bin/mozc-ko-server"
  grep -Fx 'Unowned addon' "$addon_dir/fcitx5-mozc-ko.so"
  printf 'PASS %s ownership blocks every deletion\n' "$state"
}

test_dpkg_state unpacked
# Inject a failing postinst only into the isolated dpkg database.
postinst="$root/var/lib/dpkg/info/fcitx5-mozc-ko.postinst"
printf '#!/bin/sh\nexit 42\n' > "$postinst"
chmod 755 "$postinst"
if LC_ALL=C "${dpkg_test[@]}" --force-script-chrootless,depends --configure fcitx5-mozc-ko \
     > "$temp/configure.log" 2>&1; then
  echo 'The fixture postinst unexpectedly succeeded' >&2
  exit 1
fi
grep -F 'error exit status 42' "$temp/configure.log"
test_dpkg_state half-configured

# Stub the removal command so even the regressed real-root case is harmless.
mkdir -p "$temp/bin"
cat > "$temp/bin/rm" <<'EOF'
#!/bin/sh
printf '%s\n' "$@" > "$MOZC_UNINSTALL_TEST_REMOVALS"
exit 0
EOF
cat > "$temp/bin/dpkg-query" <<'EOF'
#!/bin/sh
if [ "${MOZC_UNINSTALL_TEST_MANAGER:-}" = pacman ]; then
  exit 1
fi
for arg in "$@"; do
  case "$arg" in
    /usr/bin/mozc-ko-server)
      printf 'mozc-uninstall-test-owner: %s\n' "$arg"
      # Simulate a mixed result where other paths have no owner.
      exit 1
      ;;
  esac
done
exit 2
EOF
chmod 755 "$temp/bin/"{rm,dpkg-query}
ln -s / "$temp/root-alias"
for real_root in '' / "$temp/root-alias"; do
  PATH="$temp/bin:$PATH" MOZC_UNINSTALL_TEST_REMOVALS="$temp/removals" \
    refuse_uninstall "$real_root"
  test ! -e "$temp/removals"
done
echo 'PASS empty DESTDIR, DESTDIR=/, and a symlink to / protect real-root files'

cat > "$temp/bin/pacman" <<'EOF'
#!/bin/sh
if [ -n "${MOZC_UNINSTALL_TEST_PACMAN_DB:-}" ]; then
  test "$1" = --dbpath && test "$2" = "$MOZC_UNINSTALL_TEST_PACMAN_DB" || exit 1
  shift 2
fi
test "$*" = '--query --list --quiet' || exit 1
printf '%s\n' /usr/local/lib/mozc-ko/mozc_server
EOF
chmod 755 "$temp/bin/pacman"
arch_root="$temp/arch-root"
mkdir -p "$arch_root/var/lib/pacman/local" "$arch_root/usr/local/lib/mozc-ko"
printf 'Package-owned legacy server\n' > "$arch_root/usr/local/lib/mozc-ko/mozc_server"
PATH="$temp/bin:$PATH" MOZC_UNINSTALL_TEST_PACMAN_DB="$arch_root/var/lib/pacman" \
  refuse_uninstall "$arch_root"
grep -Fx 'Package-owned legacy server' "$arch_root/usr/local/lib/mozc-ko/mozc_server"
PATH="$temp/bin:$PATH" MOZC_UNINSTALL_TEST_MANAGER=pacman \
  MOZC_UNINSTALL_TEST_REMOVALS="$temp/removals" refuse_uninstall /
test ! -e "$temp/removals"
echo 'PASS pacman ownership protects legacy paths in staged and real roots'
