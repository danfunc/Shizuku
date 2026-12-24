"""x86_64 bare-metal ELF (SysV ABI) cc toolchain configuration using host Clang/LLD."""

load("@bazel_tools//tools/build_defs/cc:action_names.bzl", "ACTION_NAMES")
load(
    "@bazel_tools//tools/cpp:cc_toolchain_config_lib.bzl",
    "feature",
    "flag_group",
    "flag_set",
    "tool_path",
)

_COMPILE_ACTIONS = [
    ACTION_NAMES.c_compile,
    ACTION_NAMES.cpp_compile,
    ACTION_NAMES.assemble,
    ACTION_NAMES.preprocess_assemble,
]
_CXX_ACTIONS = [ACTION_NAMES.cpp_compile]
_LINK_ACTIONS = [
    ACTION_NAMES.cpp_link_executable,
    ACTION_NAMES.cpp_link_dynamic_library,
    ACTION_NAMES.cpp_link_nodeps_dynamic_library,
]

_TOOLS = [
    ("gcc", "clang"),
    ("g++", "clang++"),
    ("cpp", "clang"),
    ("ar", "ar"),
    ("ld", "ld"),
    ("nm", "nm"),
    ("objdump", "objdump"),
    ("strip", "strip"),
    ("gcov", "clang"),
]

def _impl(ctx):
    tool_paths = [
        tool_path(name = name, path = "bin/" + path)
        for name, path in _TOOLS
    ]

    default_flags = feature(
        name = "default_flags",
        enabled = True,
        flag_sets = [
            flag_set(
                actions = _COMPILE_ACTIONS,
                flag_groups = [flag_group(flags = [
                    "--target=x86_64-unknown-none-elf",
                    "-ffreestanding",
                    "-mno-red-zone",
                    "-mgeneral-regs-only",
                    "-fno-stack-protector",
                    "-mcmodel=small",
                    "-ffunction-sections",
                    "-fdata-sections",
                    "-fno-common",
                    "-no-canonical-prefixes",
                ])],
            ),
            flag_set(
                actions = _CXX_ACTIONS,
                flag_groups = [flag_group(flags = [
                    "-nostdinc++",
                    "-isystem",
                    "toolchains/x86_64/include",
                    "-fno-exceptions",
                    "-fno-rtti",
                    "-fno-threadsafe-statics",
                ])],
            ),
            flag_set(
                actions = _LINK_ACTIONS,
                flag_groups = [flag_group(flags = [
                    "--target=x86_64-unknown-none-elf",
                    "-nostdlib",
                    "-static",
                    "-fuse-ld=lld",
                    "-Wl,--gc-sections",
                    "-Wl,-z,max-page-size=4096",
                ])],
            ),
        ],
    )

    supports_pic = feature(name = "supports_pic", enabled = False)
    dbg = feature(name = "dbg")
    opt = feature(name = "opt")
    fastbuild = feature(name = "fastbuild")

    return cc_common.create_cc_toolchain_config_info(
        ctx = ctx,
        toolchain_identifier = "x86_64_elf",
        host_system_name = "local",
        target_system_name = "x86_64-unknown-none-elf",
        target_cpu = "x86_64",
        target_libc = "none",
        compiler = "clang",
        abi_version = "sysv",
        abi_libc_version = "none",
        tool_paths = tool_paths,
        features = [default_flags, supports_pic, dbg, opt, fastbuild],
        cxx_builtin_include_directories = ctx.attr.builtin_include_directories + [
            "toolchains/x86_64/include",
        ],
    )

x86_64_elf_cc_toolchain_config = rule(
    implementation = _impl,
    attrs = dict(
        builtin_include_directories = attr.string_list(),
    ),
    provides = [CcToolchainConfigInfo],
)
