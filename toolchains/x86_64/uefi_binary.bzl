"""Starlark rule to compile and link PE/COFF UEFI applications (MS ABI)."""

def _uefi_efi_binary_impl(ctx):
    out_file = ctx.actions.declare_file(ctx.attr.out)
    clang = ctx.executable._clang
    lld_link = ctx.executable._lld_link

    common_flags = [
        "--target=x86_64-unknown-windows",
        "-ffreestanding",
        "-fshort-wchar",
        "-mno-red-zone",
        "-fno-stack-protector",
        "-mno-stack-arg-probe",
        "-fno-strict-aliasing",
        "-fno-builtin",
        "-Wall",
        "-Wextra",
        "-O2",
        "-I.",
    ]
    for inc in ctx.attr.includes:
        common_flags.append("-I" + inc)
    common_flags.extend(ctx.attr.copts)

    objs = []
    for src in ctx.files.srcs:
        obj = ctx.actions.declare_file(ctx.label.name + "_objs/" + src.basename + ".obj")
        objs.append(obj)
        args = ctx.actions.args()
        args.add_all(common_flags)
        args.add("-c", src)
        args.add("-o", obj)
        ctx.actions.run(
            mnemonic = "UefiCompile",
            progress_message = "Compiling UEFI source %s" % src.short_path,
            executable = clang,
            arguments = [args],
            inputs = depset([src], transitive = [
                depset(ctx.files.hdrs),
                depset(ctx.files._tool_files),
            ]),
            outputs = [obj],
        )

    link_args = ctx.actions.args()
    link_args.add("-subsystem:efi_application")
    link_args.add("-entry:" + ctx.attr.entry)
    link_args.add("-nodefaultlib")
    link_args.add("-out:" + out_file.path)
    link_args.add_all(objs)

    ctx.actions.run(
        mnemonic = "UefiLink",
        progress_message = "Linking UEFI image %s" % out_file.short_path,
        executable = lld_link,
        arguments = [link_args],
        inputs = depset(objs, transitive = [depset(ctx.files._tool_files)]),
        outputs = [out_file],
    )

    return [DefaultInfo(files = depset([out_file]))]

uefi_efi_binary = rule(
    implementation = _uefi_efi_binary_impl,
    attrs = {
        "srcs": attr.label_list(allow_files = [".c"], mandatory = True),
        "hdrs": attr.label_list(allow_files = [".h"]),
        "includes": attr.string_list(),
        "out": attr.string(mandatory = True),
        "entry": attr.string(default = "EfiMain"),
        "copts": attr.string_list(),
        "_clang": attr.label(
            default = Label("@x86_64_llvm_host//:bin/clang"),
            executable = True,
            allow_files = True,
            cfg = "exec",
        ),
        "_lld_link": attr.label(
            default = Label("@x86_64_llvm_host//:bin/lld-link"),
            executable = True,
            allow_files = True,
            cfg = "exec",
        ),
        "_tool_files": attr.label(
            default = Label("@x86_64_llvm_host//:all_files"),
        ),
    },
)
