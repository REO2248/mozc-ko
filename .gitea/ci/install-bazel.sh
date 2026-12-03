#!/usr/bin/env bash
set -euo pipefail
version=$(sed -n 's/^USE_BAZEL_VERSION=//p' src/.bazeliskrc)
test -n "$version"
url="https://releases.bazel.build/$version/release/bazel-$version-linux-x86_64"
curl -fsSL --retry 3 "$url" -o /usr/local/bin/bazel
checksum=$(curl -fsSL --retry 3 "$url.sha256" | awk 'NR == 1 {print $1}')
printf '%s  /usr/local/bin/bazel\n' "$checksum" | sha256sum -c
chmod +x /usr/local/bin/bazel
