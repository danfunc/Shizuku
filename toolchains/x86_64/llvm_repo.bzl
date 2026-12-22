"""Host LLVM/LLD repository rule for Shizuku x86_64 bare-metal and UEFI builds.

Resolves tool locations from environment variables, standard Homebrew paths,
and PATH so no user-specific absolute paths are committed to the repository.
"""

def _is_executable(repository_ctx, path):
    if not path:
        return False
    res = repository_ctx.execute(["/bin/test", "-x", path])
    return res.return_code == 0

def _find_tool(repository_ctx, names, candidate_dirs):
    for d in candidate_dirs:
        if not d:
            continue
        for name in names:
            cand = d.rstrip("/") + "/" + name
            if _is_executable(repository_ctx, cand):
                return cand
    for name in names:
        found = repository_ctx.which(name)
        if found:
            return str(found)
    return None

def _dirname(path):
    idx = path.rfind("/")
    if idx <= 0:
        return "/"
    return path[:idx]

def _write_wrapper(repository_ctx, rel_path, content):
    repository_ctx.file(rel_path, content, executable = True)

def _impl(repository_ctx):
    env_llvm = repository_ctx.os.environ.get("SHIZUKU_X86_64_LLVM_BIN", "")
    env_lld = repository_ctx.os.environ.get("SHIZUKU_X86_64_LLD_BIN", "")

    llvm_candidates = [
        env_llvm,
        "/opt/homebrew/opt/llvm/bin",
        "/usr/local/opt/llvm/bin",
        "/usr/bin",
    ]
    clang = _find_tool(repository_ctx, ["clang"], llvm_candidates)
    if not clang:
        fail("Could not find clang. Set SHIZUKU_X86_64_LLVM_BIN or install LLVM.")
    llvm_dir = _dirname(clang)

    clangxx = _find_tool(repository_ctx, ["clang++"], [llvm_dir] + llvm_candidates)
    if not clangxx:
        fail("Could not find clang++ next to " + clang + ". Set SHIZUKU_X86_64_LLVM_BIN.")

    lld_candidates = [
        env_lld,
        llvm_dir,
        "/opt/homebrew/bin",
        "/usr/local/bin",
        "/usr/bin",
    ]
    ld_lld = _find_tool(repository_ctx, ["ld.lld"], lld_candidates)
    if not ld_lld:
        fail("Could not find ld.lld. Set SHIZUKU_X86_64_LLD_BIN or install lld.")
    lld_dir = _dirname(ld_lld)

    lld_link = _find_tool(repository_ctx, ["lld-link"], [lld_dir] + lld_candidates)
    if not lld_link:
        fail("Could not find lld-link. Set SHIZUKU_X86_64_LLD_BIN or install lld.")

    llvm_ar = _find_tool(repository_ctx, ["llvm-ar", "ar"], [llvm_dir] + llvm_candidates)
    llvm_nm = _find_tool(repository_ctx, ["llvm-nm", "nm"], [llvm_dir] + llvm_candidates)
    llvm_objdump = _find_tool(repository_ctx, ["llvm-objdump", "objdump"], [llvm_dir] + llvm_candidates)
    llvm_strip = _find_tool(repository_ctx, ["llvm-strip", "strip"], [llvm_dir] + llvm_candidates)

    for label, path in [
        ("llvm-ar", llvm_ar),
        ("llvm-nm", llvm_nm),
        ("llvm-objdump", llvm_objdump),
        ("llvm-strip", llvm_strip),
    ]:
        if not path:
            fail("Could not find " + label + ". Set SHIZUKU_X86_64_LLVM_BIN.")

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

    # Prepend discovered lld_dir so -fuse-ld=lld / -fuse-ld=lld-link work under Bazel's sanitized PATH.
    _write_wrapper(
        repository_ctx,
        "bin/clang",
        "#!/bin/bash\nexport PATH=\"{lld_dir}:$PATH\"\nexec \"{tool}\" \"$@\"\n".format(
            lld_dir = lld_dir,
            tool = clang,
        ),
    )
    _write_wrapper(
        repository_ctx,
        "bin/clang++",
        "#!/bin/bash\nexport PATH=\"{lld_dir}:$PATH\"\nexec \"{tool}\" \"$@\"\n".format(
            lld_dir = lld_dir,
            tool = clangxx,
        ),
    )
    for wrapper_name, real_path in [
        ("ld.lld", ld_lld),
        ("lld-link", lld_link),
        ("llvm-ar", llvm_ar),
        ("llvm-nm", llvm_nm),
        ("llvm-objdump", llvm_objdump),
        ("llvm-strip", llvm_strip),
    ]:
        _write_wrapper(
            repository_ctx,
            "bin/" + wrapper_name,
            "#!/bin/bash\nexec \"{tool}\" \"$@\"\n".format(tool = real_path),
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
        "SHIZUKU_X86_64_LLVM_BIN",
        "SHIZUKU_X86_64_LLD_BIN",
        "PATH",
    ],
)
