#!/usr/bin/env python3
"""Check the direct exception call closure of an RP2350 ELF."""

import argparse
from bisect import bisect_right
from collections import Counter, defaultdict, deque
from dataclasses import dataclass
import re
import subprocess
import sys

SYMBOL = re.compile(r"^([0-9a-f]+)\s+(.{7})\s+(\S+)\s+([0-9a-f]+)\s+(?:\.hidden\s+)?(\S+)$")
LINE = re.compile(r"^\s*([0-9a-f]+):\t([.a-z][.a-z0-9]*)(?:[ \t]+(.*))?$")
BRANCH = re.compile(r"b(?:l|eq|ne|cs|hs|cc|lo|mi|pl|vs|vc|hi|ls|ge|lt|gt|le|al)?|cb(?:n)?z")
# GNU objdump emits a numeric address even for a branch inside a function.
TARGET = re.compile(r"^(?:\w+,)?([0-9a-f]+)(?:<.*>)?$")

PENDSV = "shizuku_armv8m_pendsv_entry"
SVC_FP = "shizuku_armv8m_svc_fp"
SVC = "shizuku_armv8m_svc_handler"
PROTECTED = {
    "shizuku_armv8m_fault_entry": "shizuku_fault_dispatch",
    "shizuku_armv8m_debugmon_entry": "shizuku_debug_dispatch",
}
# Runtime vector setup: boards/rp2350_pico2/board.cpp (exceptions, SIO, timer, task IRQ),
# usb_cdc.cpp (worker IRQ), TinyUSB dcd_rp2040.c (USBCTRL),
# pico_time/time.c (alarm pools), pico_multicore/multicore.c (FIFO lockout).
ROOTS = (
    SVC, SVC_FP, "shizuku_armv8m_svc_body", PENDSV, "shizuku_armv8m_systick_entry",
    "_ZN7shizuku6boards12_GLOBAL__N_114task_alarm_irqEv",
    "_ZN7shizuku6boards12_GLOBAL__N_114task_irq_entryEv",
    "_ZN7shizuku6boards12_GLOBAL__N_116quiesce_bell_irqEv",
    "_ZN7shizuku7objects12_GLOBAL__N_120usb_task_irq_handlerEv",
    "dcd_rp2040_irq", "alarm_pool_irq_handler", "multicore_lockout_handler",
    # Known targets of alarm_pool_irq_handler (pico_time/time.c and usb_cdc.cpp).
    "_ZN7shizuku7objects12_GLOBAL__N_114usb_task_timerElPv", "sleep_until_callback",
    # TinyUSB's built-in CDC driver table and EP0 completion callback.
    "cdcd_reset", "cdcd_open", "cdcd_control_xfer_cb", "cdcd_xfer_cb",
    # Outputs passed to the SDK formatter by vsnprintf.
    "_out_buffer", "_out_null",
)
# Registrations that can be absent in builds without their SDK/diagnostic feature.
WINDOW_SWITCH_IRQ = "_ZN7shizuku8selftest12_GLOBAL__N_117window_switch_irqEv"
OPTIONAL_ROOTS = (
    "hardware_alarm_irq_handler",
    WINDOW_SWITCH_IRQ,
    "shizuku_rp2350_boot_fault",
    "cyw43_gpio_irq_handler",  # Pico 2 W, pico_cyw43_driver/cyw43_driver.c
    "async_context_poll_requires_update",  # poll-mode .set_work_pending
    "gpio_default_irq_handler",  # SDK callback dispatcher, if linked
)
# pico_platform_panic/include/pico/platform/panic.h:31 and panic.c:32:
# forwards to the board's shizuku_panic_dump (board.cpp:473,487), whose panic_halt
# disables interrupts and loops (board.cpp:385). The SDK body also loops.
# boards/rp2350_pico2/rp2350_pico2.hpp:77 and board.cpp:437:
# board panic reports through panic_report and ends at the same halt.
# __assert_func is also noreturn (board.cpp:442) and calls panic_report_text.
NORETURN = ("panic", "__assert_func", "_ZN7shizuku6boards12rp2350_pico25panicEPKc")


def scrub(register):
    return tuple(f"vmov d{i},{register},{register}" for i in range(16))


CONTEXT_FP = ("vstmia r1!,{s16-s31}", "vldmia r0!,{s16-s31}", *scrub("r0"))
# VMRS's destination is chosen by the register allocator, so count FPSCR reads.
ALLOWED = {
    PENDSV: CONTEXT_FP,
    SVC_FP: ("vmrs fpscr", *scrub("r3")),
    # Inlines of lazy_fp_state::materialize (armv8m.hpp), also used on
    # basic-frame SVC dispatch paths which can unwind to an older FP frame.
    "_ZN7shizuku17armv8m_svc_detailL11exit_methodEmjNS_14basic_core_numINS_5archs6armv8mILj8ELj4EE16sio_cpuid_readerEEE":
        ("vmrs fpscr",) * 3,
    "_ZN7shizuku17armv8m_svc_detailL18forward_child_exitEmjNS_14basic_core_numINS_5archs6armv8mILj8ELj4EE16sio_cpuid_readerEEE":
        ("vmrs fpscr",) * 2,
    "_ZN7shizuku9templates6kernelINS0_11cpu_managerINS_5archs6armv8mILj8ELj4EEENS_5chips6rp23504chipENS_6boards12rp2350_pico2ELj2EEENS_15memory_managers8pico_sdkEE12svc_dispatchEPNS5_9context_tENS_14basic_core_numINS5_16sio_cpuid_readerEEE.constprop.0":
        ("vmrs fpscr",) * 6,
}


@dataclass(frozen=True)
class Instruction:
    address: int
    op: str
    args: str
    comment: str

    @property
    def signature(self):
        if self.op == "vmrs" and re.fullmatch(r"r(?:[0-9]|1[0-2]),fpscr", self.args):
            return "vmrs fpscr"
        return f"{self.op} {self.args}"

    @property
    def target(self):
        match = TARGET.fullmatch(self.args)
        if match:
            return int(match[1], 16)


class Image:
    def __init__(self, listing):
        self.names = defaultdict(set)
        self.functions = {}
        self.labels = {}
        self.instructions = {}
        self.words = {}
        for line in listing.splitlines():
            if match := SYMBOL.fullmatch(line):
                address, flags, section, size, name = match.groups()
                if section not in ("*ABS*", "*UND*"):
                    address = int(address, 16)
                    self.names[name].add(address)
                    if "F" in flags:
                        self.functions[address] = max(int(size, 16), self.functions.get(address, 0))
            elif match := re.fullmatch(r"([0-9a-f]+) <(.+)>:", line):
                self.labels[int(match[1], 16)] = match[2]
            elif match := LINE.fullmatch(line):
                addr, op, operand = match.groups()
                addr = int(addr, 16)
                args, _, comment = (operand or "").partition("@")
                if op == ".word":
                    self.words[addr] = int(args, 16)
                elif not op.startswith("."):
                    self.instructions[addr] = Instruction(
                        addr, op.removesuffix(".w").removesuffix(".n"),
                        "".join(args.lower().split()), comment.strip(),
                    )
        self.starts = sorted(self.functions)
        self.bodies = defaultdict(list)
        for address, insn in sorted(self.instructions.items()):
            if (owner := self.owner(address)) is not None:
                self.bodies[owner].append(insn)

    def owner(self, address):
        index = bisect_right(self.starts, address) - 1
        if index >= 0:
            start = self.starts[index]
            size = self.functions[start]
            if not size or address < start + size:
                return start

    def resolve(self, name):
        matches = self.names[name]
        if len(matches) == 1:
            return next(iter(matches))

    def name(self, address):
        return self.labels.get(address, f"{address:#x}")

    def veneer_target(self, address):
        body = self.bodies[address]
        if len(body) != 1 or not self.name(address).endswith("_veneer"):
            return None
        insn = body[0]
        if insn.op != "ldr" or not re.fullmatch(r"pc,\[pc(?:,#\d+)?\]", insn.args):
            return None
        # The literal comment gives the resolved PC-relative address. Thumb bit
        # 0 is set in the word stored by the linker.
        match = re.match(r"\(?([0-9a-f]+)\b", insn.comment)
        literal = self.words.get(int(match[1], 16)) if match else None
        return literal & ~1 if literal is not None and literal & 1 else None

    def direct_target(self, insn):
        if BRANCH.fullmatch(insn.op):
            return insn.target
        if insn.op == "blx":
            return insn.target
        return None


def fp_instruction(insn):
    return insn.op.startswith("v") or bool(
        re.fullmatch(r"(?:cdp|ldc|stc|mcrr?|mrr?c)\w*", insn.op)
        and re.match(r"(?:p)?1[01],", insn.args)
    )


def indirect_transfer(insn):
    if re.fullmatch(r"bl?x(?:eq|ne|cs|cc|mi|pl|vs|vc|hi|ls|ge|lt|gt|le)?", insn.op):
        return insn.target is None and insn.args not in ("lr", "r14")
    if insn.op == "ldr" and re.fullmatch(r"pc,\[sp\],#(?:0x)?[48]", insn.args):
        return False  # AAPCS epilogue
    return bool(re.match(r"(ldr|mov|add)\w*", insn.op) and insn.args.startswith("pc,"))


def dirty_address(load_reg, address):
    return (
        f"movw {load_reg},#{address & 0xffff}", f"movt {load_reg},#{address >> 16}",
        "mov r2,#3489660928", "ldr r2,[r2,#0]",
    )


def verify_protected(image, start, dispatch):
    """Check both save paths join at the unconditional mark, and the return suffix."""
    body = image.bodies[start]
    signatures = [insn.signature for insn in body]
    flag = image.resolve("shizuku_armv8m_fp_dirty")
    if flag is None:
        return False
    address_load = dirty_address("r1", flag)
    mark = [*address_load, "movs r3,#1", "strb r3,[r1,r2]"]
    endings = [
        "tst r3,#16", "bne", "add r0,r0,#4", "vldmia r0!,{s16-s31}", "b",
        *address_load, "ldrb r0,[r1,r2]", "cbz", "movs r0,#0", "strb r0,[r1,r2]",
        *scrub("r0"), "mov lr,r3", "bx lr",
    ]
    # Ignore alignment nops outside the actual function in older ELFs.
    while signatures and signatures[-1] == "nop ":
        signatures.pop()
        body = body[:-1]
    suffix = body[-len(endings):]
    if len(suffix) != len(endings):
        return False
    actual = [insn.op if insn.op in ("b", "bne", "cbz") else insn.signature for insn in suffix]
    if actual != endings:
        return False
    resume = suffix[-2].address
    if suffix[1].target != suffix[5].address or suffix[4].target != resume or suffix[10].target != resume:
        return False
    dispatches = [i for i, insn in enumerate(body) if insn.op == "bl"
                  and (image.veneer_target(insn.target) or insn.target) == image.resolve(dispatch)]
    if image.resolve(dispatch) is None or len(dispatches) != 1:
        return False
    index = dispatches[0]
    # CTX_SAVE's vstmia is immediately followed by its conditional mark.
    # Its basic-frame branch must land on the second, unconditional mark.
    mark_start = index - len(mark)
    save = mark_start - len(mark) - 3
    if save < 0 or signatures[save + 1:index] != ["add r1,r0,#40", CONTEXT_FP[0], *mark, *mark]:
        return False
    if body[save].op != "bne" or body[save].target != body[mark_start].address:
        return False
    restore = body[index + 1]
    prepare = image.resolve("shizuku_arm_prepare_restore")
    if prepare is None or restore.op != "bl" or (image.veneer_target(restore.target) or restore.target) != prepare:
        return False
    # No other branches, PC writes, table branches or returns can bypass the
    # mark/scrub in the entry itself. The pre-save diagnostic hooks are calls.
    for insn in body[:len(body) - len(suffix)]:
        if insn is body[save]:
            continue
        if (insn.op != "bl" and image.direct_target(insn) is not None
                or indirect_transfer(insn) or insn.op.startswith(("bx", "tbb", "tbh"))
                or insn.op.startswith(("pop", "ldm")) and re.search(r"\bpc\b", insn.args)):
            return False
    return True


def vector_roots(image, errors):
    start, end = (image.resolve(name) for name in ("__vectors", "__vectors_end"))
    if start is None or end is None or end - start < 64 or (end - start) % 4:
        errors.append("missing or invalid vector table")
        return []
    roots = []
    # Skip the reset SP and the reset handler, which do not return from an exception.
    for slot in range(start + 8, end, 4):
        value = image.words.get(slot)
        if value and value & 1:
            roots.append(value & ~1)
        elif value != 0:
            errors.append(f"invalid vector entry at {slot:#x}")
    return roots


def check(listing, roots=ROOTS, allowed=ALLOWED, noreturn=NORETURN, *,
          protected=PROTECTED, include_vectors=True):
    image = Image(listing)
    if not image.instructions or not image.bodies:
        return ["empty disassembly or missing function symbols"], []
    errors, indirect = [], []
    queue = deque()
    for name in (*roots, *protected):
        address = image.resolve(name)
        if address is None or address not in image.instructions or address not in image.functions:
            errors.append(f"missing or ambiguous root: {name}")
        elif name in protected:
            if not verify_protected(image, address, protected[name]):
                errors.append(f"{name}: missing unconditional FP dirty mark or CTX_RESTORE scrub")
            queue.append((address, (name,), True, True))
        else:
            queue.append((address, (name,), False, True))
    if include_vectors:
        protected_addresses = {image.resolve(name) for name in protected}
        for address in vector_roots(image, errors):
            if address not in protected_addresses:
                queue.append((address, (image.name(address),), False, True))

    # GCC/linker can choose a different display alias for a function address.
    expected = {image.resolve(name): Counter(ops) for name, ops in allowed.items()}
    stops = {image.resolve(name) for name in noreturn} - {None}
    visited = set()
    reported_indirect = set()
    while queue:
        address, path, scrubbed, enters_at_start = queue.popleft()
        if enters_at_start and address in stops:
            continue
        visit = address, scrubbed
        if visit in visited:
            continue
        visited.add(visit)
        origin = " -> ".join(path)
        if address not in image.instructions or address not in image.functions:
            errors.append(f"{origin}: missing code at {address:#x}")
            continue
        remaining = Counter() if scrubbed else expected.pop(address, Counter())
        veneer = image.veneer_target(address)
        if image.name(address).endswith("_veneer") and veneer is None:
            errors.append(f"{origin}: unresolved linker veneer")
        for insn in image.bodies[address]:
            location = f"{origin}: {insn.address:#x}: {insn.signature}"
            if not scrubbed and fp_instruction(insn):
                if remaining[insn.signature]:
                    remaining[insn.signature] -= 1
                else:
                    errors.append(f"{location}: unexpected FP instruction")
            target = veneer if veneer is not None else image.direct_target(insn)
            if target is not None:
                owner = image.owner(target)
                if target not in image.instructions or owner is None:
                    errors.append(f"{location}: unresolved direct target {target:#x}")
                elif owner != address:
                    queue.append((owner, (*path, image.name(owner)), scrubbed, target == owner))
            elif indirect_transfer(insn) and insn.address not in reported_indirect:
                indirect.append(location)
                reported_indirect.add(insn.address)
        for op, count in remaining.items():
            if count:
                errors.append(f"{origin}: missing {count} x {op}")
    for name in allowed:
        address = image.resolve(name)
        if address is None or address in expected:
            errors.append(f"missing FP allowance function: {name}")
    return errors, indirect


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("elf")
    parser.add_argument("--objdump", default="arm-none-eabi-objdump")
    parser.add_argument("--root", action="append", default=[])
    parser.add_argument("--require-window-switch-irq", action="store_true")
    args = parser.parse_args()
    try:
        listing = subprocess.check_output(
            [args.objdump, "-t", "-d", "--no-show-raw-insn", "--disassemble-zeroes", args.elf],
            text=True,
        )
    except (OSError, subprocess.CalledProcessError) as exc:
        parser.exit(2, f"objdump failed: {exc}\n")
    image = Image(listing)
    additional = set(args.root)
    additional.update(name for name in OPTIONAL_ROOTS if name in image.names)
    if args.require_window_switch_irq:
        additional.add(WINDOW_SWITCH_IRQ)
    roots = (*ROOTS, *sorted(additional))
    errors, indirect = check(listing, roots)
    for line in indirect:
        print("indirect:", line)
    for line in errors:
        print(line, file=sys.stderr)
    print(f"{len(errors)} errors, {len(indirect)} indirect transfers")
    return bool(errors)


if __name__ == "__main__":
    sys.exit(main())
