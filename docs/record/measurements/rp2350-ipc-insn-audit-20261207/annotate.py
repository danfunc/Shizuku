"""Annotate traces from the RP2350 IPC audit. Category rules apply to 33c6a74."""

import collections
import re
import subprocess
import sys
from pathlib import Path


def source_locations(elf, instructions):
    addresses = sorted({pc for pc, _, _ in instructions})
    output = subprocess.check_output(
        ["arm-none-eabi-addr2line", "-a", "-f", "-i", "-e", elf],
        input="\n".join(addresses),
        text=True,
    )
    locations = {}
    for chunk in re.split(r"^0x", output, flags=re.M)[1:]:
        pc, *frames = chunk.splitlines()
        paths = []
        for frame in frames[1::2]:
            frame = frame.split(" (discriminator")[0]
            frame = re.sub(
                r"^.*/(?=(?:arch|source|internal_headers|modules|firmware)/)", "", frame
            )
            paths.append(frame)
        locations[pc] = paths
    return locations


def classify(address, assembly, source, phase):
    if phase in ("call_entry", "exit_entry") or assembly.startswith("svc "):
        return "required", "exception_and_dispatch"
    name, _, line = source.rpartition(":")
    name = name.rsplit("/", 1)[-1]
    line = int(line) if line.isdigit() else 0

    if name == "armv8m_ctx.S":
        if line == 244:
            return "candidate", "overwritten_exit_r3"
        if 213 <= line <= 216:
            return "safety", "fp_scrub_gate"
        if 237 <= line <= 242:
            return "required", "stack_slot"
        return "required", "arguments_and_return_stub"
    if phase == "callee":
        return "required", "callee"
    if name == "kernel.hpp" and line == 347:
        return "candidate", "optional_debug_step"
    if name == "armv8m.hpp" and line == 519:
        return "candidate", "unused_privileged_stack_limit"
    if address in {0x200287BC, 0x200287F2, 0x20028ECE, 0x20028EE0}:
        return "candidate", "ledger_reserved_initialization"
    if name == "armv8m_svc.hpp" and line == 224:
        return "candidate", "descriptor_resume_detection"
    if address in {0x20028718, 0x2002871C, 0x2002872A, 0x20028730, 0x20028720}:
        return "candidate", "method_snapshot_temporary"
    if name == "armv8m_resume.hpp" and 18 <= line <= 22:
        return "safety", "stack_ceiling_invariant"
    if name == "armv8m.hpp" and line in (463, 464, 477, 478, 479):
        return "safety", "stack_room_check"
    if name == "armv8m.hpp" and line in (505, 506, 870):
        return "safety", "exception_frame_zero"
    if name == "native_call.hpp" and (
        80 <= line <= 88 or 197 <= line <= 208 or 628 <= line <= 671
    ):
        return "safety", "unwind_validation"
    if (
        name == "kernel.hpp"
        and 221 <= line <= 232
        or (name == "armv8m_svc.hpp" and line in (146, 147))
    ):
        return "safety", "native_route_gate"
    if name == "armv8m_svc.hpp" and line in (204, 216, 217):
        return "safety", "exit_outcome_or_scrub"
    if (
        name == "kernel_object.hpp"
        and 625 <= line <= 678
        or (name == "native_call.hpp" and 515 <= line <= 570)
    ):
        return "safety", "method_or_descriptor_validation"
    if name == "kernel_object.hpp" and line == 217:
        return "safety", "row_snapshot"
    if name == "native_call.hpp" and line in (349, 350):
        return "safety", "reject_kernel_target"
    if name == "kernel_object.hpp" and 466 <= line <= 485:
        return "safety", "return_grant_snapshot"
    if name == "native_call.hpp" and (60 <= line <= 74 or line in (222, 223, 273)):
        return "required", "ledger_stack"
    if name == "native_call.hpp" and 380 <= line <= 387 or name == "thread.hpp":
        return "required", "activation_identity"
    if name == "armv8m_svc.hpp" and line in (61, 62, 66):
        return "required", "exception_resume_registers"
    if name == "armv8m.hpp" and line in (428, 431, 448, 449, 527, 684, 691, 911, 958):
        return "required", "protection_state"
    if name == "armv8m_resume.hpp" and line in (14, 16, 17, 32):
        return "required", "protection_state"
    if name == "native_call.hpp" and line in (175, 216, 217, 256, 257, 259, 391):
        return "required", "protection_state"
    if name == "armv8m_svc.hpp" and line in (243, 244, 245, 246, 247, 249, 250, 251):
        return "required", "handler_abi"
    if name == "source":
        raise AssertionError(source)
    return "required", "call_or_unwind_state"


def annotate(elf, raw):
    instructions = [line.split("\t") for line in Path(raw).read_text().splitlines()]
    locations = source_locations(elf, instructions)
    old = "old-cost" in Path(raw).name
    sce = [i for i, row in enumerate(instructions) if row[2] == "svc #0"]
    assert len(sce) == 2
    entry = next(
        i for i, row in enumerate(instructions) if row[0] in ("20006ef4", "10009a7c")
    )
    phases = collections.Counter()
    classes = collections.Counter()
    purposes = collections.Counter()
    print(
        "seq\tpc\tbytes\tinstruction\tnext_pc\tbranch\tphase\tclass\tpurpose\taddr2line_innermost_first"
    )
    for i, (pc, code, asm) in enumerate(instructions):
        if i < 14:
            phase = "call_entry"
        elif i < entry:
            phase = "call_body"
        elif i < sce[1]:
            phase = "callee"
        elif i < sce[1] + 14:
            phase = "exit_entry"
        else:
            phase = "exit_body"
        phases[phase] += 1
        source = " | ".join(locations[pc])
        category, purpose = (
            ("-", "-") if old else classify(int(pc, 16), asm, locations[pc][0], phase)
        )
        classes[category] += 1
        purposes[purpose] += 1
        next_pc = (
            instructions[i + 1][0]
            if i + 1 < len(instructions)
            else f"{int(instructions[0][0], 16) + 2:08x}"
        )
        mnemonic = asm.split()[0].split(".")[0]
        target = re.fullmatch(r".*#0x([0-9a-f]+)", asm)
        conditional = mnemonic in {
            "beq",
            "bne",
            "bge",
            "bgt",
            "ble",
            "blt",
            "bcs",
            "bhs",
            "bcc",
            "blo",
            "bhi",
            "bls",
            "bmi",
            "bpl",
            "bvs",
            "bvc",
            "cbz",
            "cbnz",
        }
        branch = "-"
        if conditional:
            assert target, asm
            branch = (
                "taken" if int(next_pc, 16) == int(target[1], 16) else "fallthrough"
            )
        elif mnemonic in ("b", "bl", "blx", "bx", "tbb") or asm.endswith(", pc}"):
            branch = "transfer"
        print(
            i + 1,
            pc,
            code,
            asm,
            next_pc,
            branch,
            phase,
            category,
            purpose,
            source,
            sep="\t",
        )
    print(Path(raw).name, dict(phases), dict(classes), dict(purposes), file=sys.stderr)


if __name__ == "__main__":
    annotate(*sys.argv[1:])
