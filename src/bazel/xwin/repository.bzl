"""Detect a runner-provisioned LLVM and xwin installation."""

def _xwin_impl(ctx):
    root = ctx.getenv("MOZC_XWIN_ROOT")
    if not root:
        fail("Set MOZC_XWIN_ROOT to the xwin splat directory for --config=xwin")
    if not ctx.os.name.startswith("linux"):
        fail("--config=xwin requires a Linux host")
    llvm_dir = ctx.path(ctx.getenv("MOZC_XWIN_LLVM", "/usr/lib/llvm-20/bin"))
    clang = llvm_dir.get_child("clang")
    resource = ctx.execute([clang, "-print-resource-dir"])
    if resource.return_code:
        fail("Could not find the clang resource directory: " + resource.stderr)
    ctx.file("paths.bzl", "\n".join([
        "LLVM = " + repr(str(llvm_dir)),
        "CLANG_INCLUDE = " + repr(resource.stdout.strip() + "/include"),
        "SYSROOT = " + repr(str(ctx.path(root))),
    ]))
    ctx.symlink(ctx.attr._build, "BUILD.bazel")

xwin_repository = repository_rule(
    implementation = _xwin_impl,
    configure = True,
    local = True,
    attrs = {"_build": attr.label(default = Label("//bazel/xwin:toolchains.BUILD"))},
)
