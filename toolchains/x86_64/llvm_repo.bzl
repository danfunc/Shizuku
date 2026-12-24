"""Host LLVM/LLD repository rule for Shizuku x86_64 bare-metal and UEFI builds.

Resolves tool locations from environment variables, standard Homebrew paths,
and PATH so no user-specific absolute paths are committed to the repository.

This rule never fails when a tool is missing. Loading the repository (for
example `bazel query //...` or a build of another board) must keep working on
machines without LLVM/LLD. A missing tool is replaced by a stub that prints
which tool is missing and exits 1 when Bazel actually runs it.

When SHIZUKU_X86_64_LLVM_BIN or SHIZUKU_X86_64_LLD_BIN is set, the directory it
names is the only place searched for the tools it governs. Nothing else is
substituted silently, so an explicit setting that is wrong shows up as a
missing tool.
"""

_LLVM_VAR = "SHIZUKU_X86_64_LLVM_BIN"
_LLD_VAR = "SHIZUKU_X86_64_LLD_BIN"

def _is_executable(repository_ctx, path):
    if not path:
        return False
    res = repository_ctx.execute(["/bin/test", "-x", path])
    return res.return_code == 0

def _find_tool(repository_ctx, names, candidate_dirs, allow_path):
    for d in candidate_dirs:
        if not d:
            continue
        for name in names:
            cand = d.rstrip("/") + "/" + name
            if _is_executable(repository_ctx, cand):
                return cand
    if allow_path:
        for name in names:
            found = repository_ctx.which(name)
            if found:
                return str(found)
    return None

def _dirname(path):
    if not path:
        return ""
    idx = path.rfind("/")
    if idx <= 0:
        return "/"
    return path[:idx]

def _write_wrapper(repository_ctx, rel_path, content):
    repository_ctx.file(rel_path, content, executable = True)

def _write_stub(repository_ctx, rel_path, tool_name, var_name):
    repository_ctx.file(
        rel_path,
        "#!/bin/bash\n" +
        "echo \"shizuku x86_64 toolchain: required tool '{tool}' was not found.\" >&2\n".format(tool = tool_name) +
        "echo \"Set {var} to a directory that contains it, or install LLVM/LLD.\" >&2\n".format(var = var_name) +
        "exit 1\n",
        executable = True,
    )

def _impl(repository_ctx):
    env_llvm = repository_ctx.os.environ.get(_LLVM_VAR, "")
    env_lld = repository_ctx.os.environ.get(_LLD_VAR, "")
    explicit_llvm = env_llvm != ""
    explicit_lld = env_lld != ""

    if explicit_llvm:
        llvm_candidates = [env_llvm]
    else:
        llvm_candidates = [
            "/opt/homebrew/opt/llvm/bin",
            "/usr/local/opt/llvm/bin",
            "/usr/bin",
        ]
    clang = _find_tool(repository_ctx, ["clang"], llvm_candidates, not explicit_llvm)
    llvm_dir = _dirname(clang)

    clangxx = _find_tool(repository_ctx, ["clang++"], [llvm_dir] + llvm_candidates, not explicit_llvm)

    if explicit_lld:
        lld_candidates = [env_lld]
    elif explicit_llvm:
        lld_candidates = [llvm_dir]
    else:
        lld_candidates = [
            llvm_dir,
            "/opt/homebrew/bin",
            "/usr/local/bin",
            "/usr/bin",
        ]
    allow_path_lld = not explicit_lld and not explicit_llvm
    ld_lld = _find_tool(repository_ctx, ["ld.lld"], lld_candidates, allow_path_lld)
    lld_dir = _dirname(ld_lld)

    lld_link = _find_tool(repository_ctx, ["lld-link"], [lld_dir] + lld_candidates, allow_path_lld)

    llvm_ar = _find_tool(repository_ctx, ["llvm-ar", "ar"], [llvm_dir] + llvm_candidates, not explicit_llvm)
    llvm_nm = _find_tool(repository_ctx, ["llvm-nm", "nm"], [llvm_dir] + llvm_candidates, not explicit_llvm)
    llvm_objdump = _find_tool(repository_ctx, ["llvm-objdump", "objdump"], [llvm_dir] + llvm_candidates, not explicit_llvm)
    llvm_strip = _find_tool(repository_ctx, ["llvm-strip", "strip"], [llvm_dir] + llvm_candidates, not explicit_llvm)

    builtin_dirs = []
    if clang:
        res = repository_ctx.execute([clang, "--print-resource-dir"])
        if res.return_code != 0:
            fail("clang --print-resource-dir failed: " + res.stderr)
        resource_dir = res.stdout.strip()
        builtin_dirs = [resource_dir + "/include"]

        # Also allow non-canonical sibling clang include prefix (e.g. /opt/homebrew/opt/llvm/lib/clang/...).
        opt_clang_root = _dirname(llvm_dir) + "/lib/clang"
        if repository_ctx.execute(["/bin/test", "-d", opt_clang_root]).return_code == 0:
            version = resource_dir.split("/")[-1]
            opt_inc = opt_clang_root + "/" + version + "/include"
            if opt_inc != builtin_dirs[0] and repository_ctx.execute(["/bin/test", "-d", opt_inc]).return_code == 0:
                builtin_dirs.append(opt_inc)

    # (wrapper name, resolved path or None, variable that governs it)
    tools = [
        ("clang", clang, _LLVM_VAR),
        ("clang++", clangxx, _LLVM_VAR),
        ("ld.lld", ld_lld, _LLD_VAR),
        ("lld-link", lld_link, _LLD_VAR),
        ("llvm-ar", llvm_ar, _LLVM_VAR),
        ("llvm-nm", llvm_nm, _LLVM_VAR),
        ("llvm-objdump", llvm_objdump, _LLVM_VAR),
        ("llvm-strip", llvm_strip, _LLVM_VAR),
    ]

    for name, path, var_name in tools:
        if not path:
            _write_stub(repository_ctx, "bin/" + name, name, var_name)
        elif name in ["clang", "clang++"]:
            # Prepend the lld directory so -fuse-ld=lld / -fuse-ld=lld-link work under Bazel's sanitized PATH.
            prefix = "export PATH=\"{lld_dir}:$PATH\"\n".format(lld_dir = lld_dir) if lld_dir else ""
            _write_wrapper(
                repository_ctx,
                "bin/" + name,
                "#!/bin/bash\n" + prefix + "exec \"{tool}\" \"$@\"\n".format(tool = path),
            )
        else:
            _write_wrapper(
                repository_ctx,
                "bin/" + name,
                "#!/bin/bash\nexec \"{tool}\" \"$@\"\n".format(tool = path),
            )

    repository_ctx.file(
        "defs.bzl",
        "BUILTIN_INCLUDE_DIRS = " + repr(builtin_dirs) + "\n",
    )
    repository_ctx.file(
        "BUILD.bazel",
        """package(default_visibility = ["//visibility:public"])

exports_files(glob(["bin/*"]) + ["defs.bzl"])

filegroup(
    name = "all_files",
    srcs = glob(["bin/*"]),
)
""",
    )

x86_64_llvm_repo = repository_rule(
    implementation = _impl,
    local = True,
    environ = [
        _LLVM_VAR,
        _LLD_VAR,
        "PATH",
    ],
)
