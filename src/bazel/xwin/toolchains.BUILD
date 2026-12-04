load("@rules_cc//cc/toolchains:cc_toolchain.bzl", "cc_toolchain")
load("@rules_cc//cc/private/toolchain:windows_cc_toolchain_config.bzl", "cc_toolchain_config")
load(":paths.bzl", "CLANG_INCLUDE", "LLVM", "SYSROOT")

package(default_visibility = ["//visibility:public"])

filegroup(name = "empty")

_INCLUDES = [SYSROOT + directory for directory in [
    "/crt/include",
    "/sdk/include/ucrt",
    "/sdk/include/um",
    "/sdk/include/shared",
    "/sdk/include/winrt",
]]

[
    cc_toolchain_config(
        name = "config_" + arch,
        toolchain_identifier = "xwin_" + arch,
        compiler = "clang-cl",
        cpu = cpu,
        host_system_name = "linux",
        target_system_name = triple,
        target_libc = "msvcrt",
        abi_version = "local",
        abi_libc_version = "local",
        cxx_builtin_include_directories = _INCLUDES + [CLANG_INCLUDE],
        default_compile_flags = ["--target=" + triple, "-Wno-unused-command-line-argument"] +
                                ["/imsvc" + directory for directory in _INCLUDES],
        msvc_cl_path = LLVM + "/clang-cl",
        msvc_ml_path = LLVM + "/llvm-ml",
        msvc_link_path = LLVM + "/lld-link",
        msvc_lib_path = LLVM + "/llvm-lib",
        msvc_env_include = ";".join(_INCLUDES),
        msvc_env_lib = ";".join([
            SYSROOT + "/crt/lib/" + arch,
            SYSROOT + "/sdk/lib/ucrt/" + arch,
            SYSROOT + "/sdk/lib/um/" + arch,
        ]),
        msvc_env_path = LLVM + ":/usr/bin:/bin",
        msvc_env_tmp = "/tmp",
        archiver_flags = ["/MACHINE:" + machine],
        default_link_flags = ["/MACHINE:" + machine],
        supports_parse_showincludes = True,
        win32_winnt_flag = "/D_WIN32_WINNT=0x0A00",
        tool_paths = {
            "ar": LLVM + "/llvm-lib",
            "cpp": LLVM + "/clang-cl",
            "gcc": LLVM + "/clang-cl",
            "gcov": "/bin/false",
            "ld": LLVM + "/lld-link",
            "nm": LLVM + "/llvm-nm",
            "objcopy": LLVM + "/llvm-objcopy",
            "objdump": LLVM + "/llvm-objdump",
            "strip": LLVM + "/llvm-strip",
        },
    )
    for arch, cpu, triple, machine in [
        ("x86_64", "x64_windows", "x86_64-pc-windows-msvc", "X64"),
        ("x86", "x64_x86_windows", "i686-pc-windows-msvc", "X86"),
    ]
]

[
    cc_toolchain(
        name = "cc_" + arch,
        toolchain_identifier = "xwin_" + arch,
        toolchain_config = ":config_" + arch,
        all_files = ":empty",
        ar_files = ":empty",
        as_files = ":empty",
        compiler_files = ":empty",
        dwp_files = ":empty",
        linker_files = ":empty",
        objcopy_files = ":empty",
        strip_files = ":empty",
        supports_param_files = 1,
    )
    for arch in ["x86_64", "x86"]
]

[
    toolchain(
        name = "xwin_" + arch,
        exec_compatible_with = ["@platforms//cpu:x86_64", "@platforms//os:linux"],
        target_compatible_with = ["@platforms//cpu:" + target_cpu, "@platforms//os:windows"],
        toolchain = ":cc_" + arch,
        toolchain_type = "@bazel_tools//tools/cpp:toolchain_type",
    )
    for arch, target_cpu in [("x86_64", "x86_64"), ("x86", "x86_32")]
]
