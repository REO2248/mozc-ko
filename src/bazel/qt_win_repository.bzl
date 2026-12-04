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
    if not root:
        fail("Set MOZC_XWIN_QT_ROOT for --config=xwin")
    qt = ctx.path(root)
    if not qt.get_child("include").exists or not qt.get_child("lib").exists:
        fail("MOZC_XWIN_QT_ROOT does not look like a Qt installation: %s" % qt)

    ctx.symlink(qt.get_child("include"), "include")
    ctx.symlink(qt.get_child("lib"), "lib")
    ctx.symlink(qt.get_child("plugins"), "plugins")

    # The Windows Qt bin directory contains Windows executables. Expose the
    # DLLs that the installer needs and run the same-version Windows moc, uic,
    # and rcc with Wine. The official Linux Qt of this version needs an older
    # ICU than the runner image provides.
    ctx.file("bin/.keep", "")
    for dll in ["Qt6Core.dll", "Qt6Gui.dll", "Qt6Widgets.dll"]:
        ctx.symlink(qt.get_child("bin").get_child(dll), "bin/" + dll)
    for tool in ["moc", "uic", "rcc"]:
        ctx.file(
            "bin/%s.exe" % tool,
            ("#!/bin/sh\n" +
             "export WINEPREFIX=/tmp/mozc-wine-qt\n" +
             "export WINEDEBUG=-all\n" +
             "export WINEDLLOVERRIDES='msvcp140=n,b;msvcp140_1=n,b;msvcp140_2=n,b;vcruntime140=n,b;vcruntime140_1=n,b'\n" +
             "exec /usr/bin/wine %s/bin/%s.exe \"$@\"\n") % (str(qt).rstrip("/"), tool),
            executable = True,
        )
    ctx.template("BUILD.bazel", ctx.path(Label("//bazel:BUILD.qt_win.bazel")))

qt_win_repository = repository_rule(
    implementation = _impl,
    configure = True,
    local = True,
    environ = ["MOZC_XWIN_QT_ROOT"],
    attrs = {
        "path": attr.string(mandatory = True),
    },
)
