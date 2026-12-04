# Copyright 2026, mozc-ko contributors.
# SPDX-License-Identifier: BSD-3-Clause

"""Selects the local Windows Qt tree or the prebuilt Qt used by --config=xwin."""

def _impl(ctx):
    workspace = ctx.path(Label("//:BUILD.bazel")).dirname
    if ctx.os.name.lower().startswith("windows"):
        qt = workspace.get_child(ctx.attr.path)
        if not qt.exists:
            fail("Qt not found at %s; run tools/ko/setup_worktree.ps1" % qt)
        for entry in ["bin", "include", "lib", "mkspecs", "plugins"]:
            child = qt.get_child(entry)
            if child.exists:
                ctx.symlink(child, entry)
        ctx.template("BUILD.bazel", ctx.path(Label("//bazel:BUILD.qt_win.bazel")))
        return

    root = ctx.getenv("MOZC_XWIN_QT_ROOT")
    host = ctx.getenv("MOZC_XWIN_QT_HOST")
    if not root or not host:
        fail("Set MOZC_XWIN_QT_ROOT and MOZC_XWIN_QT_HOST for --config=xwin")
    qt = ctx.path(root)
    host_qt = ctx.path(host)
    if not qt.get_child("include").exists or not qt.get_child("lib").exists:
        fail("MOZC_XWIN_QT_ROOT does not look like a Qt installation: %s" % qt)

    ctx.symlink(qt.get_child("include"), "include")
    ctx.symlink(qt.get_child("lib"), "lib")
    ctx.symlink(qt.get_child("plugins"), "plugins")

    # The Windows Qt bin directory contains Windows executables. Expose the
    # DLLs that the installer needs and replace the host tools with wrappers
    # around the Linux Qt of the same version.
    ctx.file("bin/.keep", "")
    for dll in ["Qt6Core.dll", "Qt6Gui.dll", "Qt6Widgets.dll"]:
        ctx.symlink(qt.get_child("bin").get_child(dll), "bin/" + dll)
    for tool in ["moc", "uic", "rcc"]:
        ctx.file(
            "bin/%s.exe" % tool,
            "#!/bin/sh\nexport LD_LIBRARY_PATH=%s/lib${LD_LIBRARY_PATH:+:$LD_LIBRARY_PATH}\nexec %s/libexec/%s \"$@\"\n"
                % (str(host_qt).rstrip("/"), str(host_qt).rstrip("/"), tool),
            executable = True,
        )
    ctx.template("BUILD.bazel", ctx.path(Label("//bazel:BUILD.qt_win.bazel")))

qt_win_repository = repository_rule(
    implementation = _impl,
    configure = True,
    local = True,
    environ = ["MOZC_XWIN_QT_ROOT", "MOZC_XWIN_QT_HOST"],
    attrs = {
        "path": attr.string(mandatory = True),
    },
)
