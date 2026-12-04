#!/usr/bin/env bash
set -eu
# The runner container can resolve AAAA records but lacks an IPv6 route.
for host in git.sim1222.com github.com codeload.github.com raw.githubusercontent.com \
    objects.githubusercontent.com release-assets.githubusercontent.com \
    releases.bazel.build bcr.bazel.build mirror.bazel.build \
    archive.ubuntu.com security.ubuntu.com "$@"; do
  ip=$(getent ahostsv4 "$host" | awk 'NR == 1 {print $1}')
  if [ -n "$ip" ]; then
    printf '%s %s\n' "$ip" "$host" >> /etc/hosts
  fi
done
