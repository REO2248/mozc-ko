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

## Windows installer inputs

The Windows job downloads the prebuilt Qt 6.9.1 MSVC 2022 x64 package with
`aqtinstall` and the visual C++ redistributable DLLs from the Visual Studio
channel manifest that xwin uses. `qt-inputs.json` pins the aqt version, the Qt
archives, the redistributable package, and our own SHA-256 values; the download
step verifies them. Qt and the runtime are stored under `MOZC_XWIN_ROOT` and
cached with the xwin sysroot.

The job cross-builds `mozc_tool.exe` with xwin against the Windows Qt headers
and import libraries. `moc`, `uic`, and `rcc` are the Linux Qt tools of the
same version; the official build needs ICU 73, so the job extracts those
libraries from a pinned Fedora package. The installer is built under Wine and
its installed file list is compared with `windows-expected-files.txt`, which
holds the file list of a native `//:package` MSI. When `windows_x64_msi` in
`windows-inputs.json` is pinned, the job instead downloads that reference MSI
and compares its registration tables and file list.

Wine's cabinet implementation only implements MSZIP, so requesting the native
default (`CompressionLevel="high"`, LZX) under Wine makes WiX store every
payload file uncompressed and the MSI grows to its full inner size. The
installer build therefore passes `MsiCompressionLevel=mszip` whenever it runs
through Wine; the native Windows build keeps LZX.

Nothing in the repository contains Qt or Microsoft binaries; CI downloads them
from the vendor archives on every cold run and reuses the cache afterwards.
Windows is still needed for ICE validation, install/upgrade/rollback and live
TSF verification in 32-bit and 64-bit applications.

References

- [Mozc Windows build and cross-architecture targets](https://github.com/google/mozc/blob/master/docs/build_mozc_in_windows.md)
- [Mozc's Bazel Windows toolchain resolution](https://github.com/google/mozc/issues/1112)
- [Bazel execution and target platforms](https://bazel.build/extending/toolchains)
- [xwin CRT, ATL and Windows SDK](https://github.com/Jake-Shadle/xwin/tree/0.10.0)
- [WiX validation](https://docs.firegiant.com/wix/tools/validation/)
