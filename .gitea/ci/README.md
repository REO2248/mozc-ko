# Gitea CI

Both workflows run on the `x64` Linux runner. The native workflow builds the
Fcitx5 addon and server, runs the Korean Bazel tests, creates a `.deb`, and
runs the headless test against the extracted package. The Debian dependencies
reflect the Ubuntu release in the runner image.

The Windows workflow uses `--config=xwin` with clang-cl and lld-link.
`MOZC_XWIN_ROOT` points to an xwin splat with x86 and x64 CRT, ATL and
Windows SDK files. `MOZC_XWIN_LLVM` points to the Linux LLVM bin directory.
Mozc's existing Bazel transitions select x86 for the 32-bit TIP and x64 for
the 64-bit TIP. Bazel builds its executable build tools for Linux. Wine test
failures are reported in the test log and summary.

The two workflows use separate Bazel cache keys, with a fallback to the latest
cache for the same config fingerprint. Each saved cache is capped at 4 GiB
of action outputs and 2 GiB of repository downloads. The Windows sysroot has
a separate cache. The job summary prints the sizes before and after pruning.

## Windows installer input

The source tree's Qt build uses the native Windows Qt tools. Until the Qt cross
build is verified, the Windows job can reuse the Qt tool and redistributable
DLLs from a pinned x64 release MSI. On Windows, build the release target
`bazelisk build //:package --config=release_build --platforms=//:windows-x86_64`
from `src` after setting up Qt and the Visual Studio dependencies. Publish
`src/bazel-bin/win32/installer/mozc-ko.msi` as `mozc-ko.msi` in a prerelease
with a tag such as `ci-ref-<short commit>` (or a release under
`native-deps/...`). Set `windows_x64_msi` in `windows-inputs.json` to an
object with that `tag` and the file's `sha256`. Refresh the input when the Qt
tool, its runtime, or the installer's file list or registration tables change.

CI verifies the SHA-256 and extracts the Qt and CRT files. It uses the in-tree
WiX source and the cross-built TIPs, server, renderer, broker, cache service,
and custom action to build a new MSI under Wine. The job checks installed
paths and the tables for TIP custom actions, registry, services, and action
sequencing against the reference MSI before uploading. The comparison does
not execute the installer or check the installed registry. Windows is needed
for ICE validation, install/upgrade/rollback and live TSF verification in
32-bit and 64-bit applications. CI skips the MSI step while the pin is null.

References

- [Mozc Windows build and cross-architecture targets](https://github.com/google/mozc/blob/master/docs/build_mozc_in_windows.md)
- [Mozc's Bazel Windows toolchain resolution](https://github.com/google/mozc/issues/1112)
- [Bazel execution and target platforms](https://bazel.build/extending/toolchains)
- [xwin CRT, ATL and Windows SDK](https://github.com/Jake-Shadle/xwin/tree/0.10.0)
- [WiX validation](https://docs.firegiant.com/wix/tools/validation/)
