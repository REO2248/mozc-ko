# Copyright 2026, mozc-ko contributors.
# SPDX-License-Identifier: BSD-3-Clause

"""Prints the monotonic build number used by the Windows MSI.

The Windows installer replaces a file only when the incoming file has a higher
version than the installed one.  BUILD_OSS in src/version.bzl changes only on
upstream releases, so every mozc-ko commit between releases used to produce
the same ProductVersion and the same TIP DLL FileVersion.  Installing such an
MSI over an older one therefore kept the old mozc_tip64.dll.

Adding the git commit count to BUILD_OSS ties the build number to the commit
graph: a newer commit always has a higher number, while BUILD_OSS keeps the
value compatible with the last upstream release.  The result is passed to the
build as MOZC_VERSION (see src/.bazelrc and src/base/BUILD.bazel), which
src/build_tools/mozc_version.py already understands.
"""

import argparse
import re
import subprocess
import sys
from pathlib import Path


ROOT = Path(__file__).resolve().parents[2]
VERSION_BZL = ROOT / "src" / "version.bzl"
WINDOWS_BUILD_LIMIT = 0xFFFF


def _build_oss() -> int:
    text = VERSION_BZL.read_text(encoding="utf-8")
    match = re.search(r"^BUILD_OSS\s*=\s*(\d+)\s*$", text, re.MULTILINE)
    if match is None:
        raise SystemExit(f"{VERSION_BZL}: BUILD_OSS is not defined")
    return int(match.group(1))


def _git(*args: str) -> str:
    return subprocess.run(
        ["git", "-C", str(ROOT), *args],
        check=True,
        text=True,
        stdout=subprocess.PIPE,
        stderr=subprocess.PIPE,
    ).stdout.strip()


def commit_count():
    """Returns the number of commits reachable from HEAD, or None without git."""
    try:
        if _git("rev-parse", "--is-shallow-repository") == "true":
            raise SystemExit(
                "This is a shallow clone, so git commit count is not monotonic. "
                "Run 'git fetch --unshallow' or clone with full history."
            )
        return int(_git("rev-list", "--count", "HEAD"))
    except (FileNotFoundError, subprocess.CalledProcessError):
        return None


def build_number() -> int:
    build_oss = _build_oss()
    count = commit_count()
    if count is None:
        # Building from an exported source tree without git metadata.  Keep the
        # historical version so that the build still works.
        print(
            "warning: git history is unavailable; using BUILD_OSS as the build number",
            file=sys.stderr,
        )
        return build_oss
    build = build_oss + count
    if not 0 < build <= WINDOWS_BUILD_LIMIT:
        raise SystemExit(
            f"build number {build} is outside 1..{WINDOWS_BUILD_LIMIT}; "
            "reset BUILD_OSS or shorten the history"
        )
    return build


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument(
        "--offset",
        type=int,
        default=0,
        help="add an extra offset, for testing a hypothetical newer commit",
    )
    args = parser.parse_args()
    print(build_number() + args.offset)
    return 0


if __name__ == "__main__":
    sys.exit(main())
