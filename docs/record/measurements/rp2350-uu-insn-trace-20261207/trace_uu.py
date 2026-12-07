"""UNEXECUTED / UNVERIFIED copy of rp2350-ipc-insn-audit-20261207/trace.py.

Status (2026-12-07): py_compile only. Not run. No unicorn in this session
(sandbox denies sysctl hw.cachelinesize; see the .md). The P->P path is the
original trace.py code, unchanged. The U->U and U->P additions are NOT
implemented: the U state (thread object window, stack window, MPU shadow
pre-state, CONTROL.nPRIV) is not derivable from the ELF alone without the
selftest object setup, so `setup_unprivileged_state` raises NotImplementedError.

Evidence for what the U state must contain (product code, ce41059):
  - nPRIV source: context.control bit0 -> CONTROL at return_resumed
      internal_headers/shizuku/armv8m_svc.hpp:65
  - privileged / unprivileged context: set_priv / context_unprivileged
      arch/armv8m/armv8m.hpp:434-435, :555
  - region indices: REGION_STACK=2, REGION_DATA=3, REGION_MMIO=4, GRANT=5
      arch/armv8m/armv8m.hpp:566-569
  - MPU shadow: s_programmed_region[core][region], initial 0xFFFFFFFF
      arch/armv8m/armv8m.hpp:704-710
  - U resume (grant + stack window + switch_caller_protection + mpu_sync)
      internal_headers/shizuku/armv8m_resume.hpp:41-53
  - U callee window (ensure_object_window on call)
      internal_headers/shizuku/native_call.hpp:456-461, arch/armv8m/armv8m.hpp:987-992
  - U caller window restore on exit
      internal_headers/shizuku/native_call.hpp:298-306
Not yet verified: how the selftest builds a U caller/callee pair and the
steady-state shadow values (reference: exp/ipc-uu-inline-cnt-20261207
source/selftest/rp2350_svc_inline_cnt.cpp, lines 1155-1156, 1248, 1281-1282).

Run for the P->P case only, as before: trace_uu.py ELF PREFIX depth1|nested|cost
"""

import sys, subprocess, struct, collections, os
from elftools.elf.elffile import ELFFile
from unicorn import *
from unicorn.arm_const import *
from capstone import *

ELF = sys.argv[1]
syms = {}
for line in subprocess.check_output(
    ["arm-none-eabi-nm", "-C", ELF], text=True
).splitlines():
    if len(line.split(maxsplit=2)) != 3:
        continue

    a, t, n = line.split(maxsplit=2)
    syms[n] = int(a, 16)


def sym(part):
    matches = [v for n, v in syms.items() if part in n]
    assert len(matches) == 1, (part, matches)
    return matches[0]


def p32(*a):
    return struct.pack("<" + "I" * len(a), *a)


def u32(a):
    return struct.unpack("<" + "I" * (len(a) // 4), a)


u = Uc(UC_ARCH_ARM, UC_MODE_THUMB | UC_MODE_MCLASS)
u.ctl_set_cpu_model(UC_CPU_ARM_CORTEX_M33)
for base, size in [
    (0x10000000, 0x200000),
    (0x20000000, 0x200000),
    (0xD0000000, 0x1000),
    (0xE0000000, 0x100000),
    (0x40000000, 0x1000000),
]:
    u.mem_map(base, size)
with open(ELF, "rb") as f:
    elf = ELFFile(f)
    for seg in elf.iter_segments():
        if seg["p_type"] == "PT_LOAD" and seg["p_filesz"]:
            u.mem_write(seg["p_vaddr"], seg.data())
R = [
    UC_ARM_REG_R0,
    UC_ARM_REG_R1,
    UC_ARM_REG_R2,
    UC_ARM_REG_R3,
    UC_ARM_REG_R12,
    UC_ARM_REG_LR,
    UC_ARM_REG_PC,
    UC_ARM_REG_XPSR,
]
SP = UC_ARM_REG_SP
PSP = UC_ARM_REG_PSP
MSP = UC_ARM_REG_MSP
CTRL = UC_ARM_REG_CONTROL
PC = UC_ARM_REG_PC
LR = UC_ARM_REG_LR
XPSR = UC_ARM_REG_XPSR
r = u.reg_read
w = u.reg_write
msp = 0x20081800
w(XPSR, 1 << 24)
w(MSP, msp)
STOP = 0x2007F000
cs = Cs(CS_ARCH_ARM, CS_MODE_THUMB | CS_MODE_MCLASS)
trace = []
events = []
stores = []
record = False
stop_at = {STOP}
last = collections.deque(maxlen=16)
total = 0
next_pc = None
stop_at_svc = False
init_overrides = {}
for name in ["malloc", "puts", "printf", "__wrap_printf", "__wrap_puts"]:
    if name in syms:
        init_overrides[syms[name]] = 0x20056000 if name == "malloc" else 0


def depth():
    # Both audited images load core 0's current thread at kernel+0x14
    # and its ledger depth at thread+0x0c in call_method.
    (thread,) = u32(u.mem_read(kernel + 0x14, 4))
    return u32(u.mem_read(thread + 0x0C, 4))[0]


def from_exception():
    assert r(XPSR) & 0x1FF == 11, hex(r(XPSR))
    assert r(MSP) == msp, (hex(r(MSP)), hex(msp))
    stack = r(PSP)
    frame = u32(u.mem_read(stack, 32))
    events.append(("return", stack, frame, depth()))
    w(XPSR, frame[-1])
    w(CTRL, r(CTRL) | 2)
    w(PSP, stack + 32 + (4 if frame[-1] & 512 else 0))
    for reg, v in zip(R[:6], frame):
        w(reg, v)
    return frame[-2]


def to_exception(pc):
    assert r(CTRL) & 7 == 2, hex(r(CTRL))
    assert r(MSP) == msp, (hex(r(MSP)), hex(msp))
    stack = r(PSP)
    aligned = stack & ~7
    frame = [r(i) for i in R[:6]] + [pc + 2, r(XPSR) | (512 if aligned != stack else 0)]
    events.append(("svc", aligned - 32, frame, depth()))
    u.mem_write(aligned - 32, p32(*frame))
    w(PSP, aligned - 32)
    w(XPSR, (1 << 24) | 11)
    w(LR, 0xFFFFFFFD)
    return syms["SVC_Handler"]


def hook(uc, pc, size, data):
    global total, next_pc
    total += 1
    last.append(pc)
    if pc in stop_at or (stop_at_svc and bytes(u.mem_read(pc, 2)) == b"\x00\xdf"):
        u.emu_stop()
        return
    if record:
        assert pc not in init_overrides
    if not record and pc in init_overrides:
        w(R[0], init_overrides[pc])
        w(PC, r(LR))
        return
    if record:
        trace.append((pc, size, bytes(u.mem_read(pc, size))))
    if bytes(u.mem_read(pc, 2)) == b"\x00\xdf":
        next_pc = to_exception(pc)
        u.emu_stop()


def intr(uc, i, data):
    global next_pc
    if i == 8:
        next_pc = from_exception()
        u.emu_stop()
    else:
        raise RuntimeError(("interrupt", i, hex(r(PC)), hex(r(XPSR)), hex(r(LR))))


u.hook_add(UC_HOOK_CODE, hook)


def watch_store(uc, access, address, size, value, data):
    if record:
        stores.append((len(trace), address, size, value & ((1 << (size * 8)) - 1)))


u.hook_add(UC_HOOK_MEM_WRITE, watch_store)

u.hook_add(UC_HOOK_INTR, intr)
u.hook_add(
    UC_HOOK_MEM_INVALID,
    lambda uc, t, a, s, v, d: (
        print("bad memory", t, hex(a), s, hex(r(PC)), file=sys.stderr),
        False,
    )[1],
)


def go(pc):
    global next_pc
    total_start = total
    try:
        while True:
            next_pc = None
            u.emu_start(pc | 1, 0, count=500000)
            if next_pc is None:
                assert last[-1] in stop_at or stop_at_svc, (
                    hex(r(PC)),
                    total - total_start,
                )
                break
            pc = next_pc
    except Exception:
        for addr in last:
            print(
                "%08x" % addr,
                [
                    (i.mnemonic, i.op_str)
                    for i in cs.disasm(u.mem_read(addr, 4), addr, count=1)
                ],
                file=sys.stderr,
            )
        raise


def regs(args):
    for reg, v in zip(R, args):
        w(reg, v)


def invoke(addr, *args, stop=STOP):
    w(LR, STOP | 1)
    regs(args)
    stop_at.add(stop)
    go(addr)
    stop_at.discard(stop) if stop != STOP else None


def setup_unprivileged_state(caller_kind, callee_kind):
    """UNIMPLEMENTED. U->U / U->P need the U caller and callee objects, their
    stack windows, the object windows, and the steady-state MPU shadow.
    None of these is derivable from the ELF in this session (see module docstring).
    Do not fill these by guessing: leave it raising until the selftest setup is read."""
    raise NotImplementedError(
        f"U->{'U' if callee_kind == 'u' else 'P'} state not implemented: "
        f"caller={caller_kind} callee={callee_kind}"
    )


if __name__ == "__main__":
    assert len(sys.argv) == 4, "usage: trace_uu.py ELF PREFIX depth1|nested|cost"
    print("init", file=sys.stderr)
    u.mem_write(0xE000ED08, p32(syms.get("ram_vector_table", 0x20000000)))

    for n, v in syms.items():
        if (
            "::cpu_manager<" in n
            and n.endswith("::init()")
            and n.startswith("shizuku::templates::cpu_manager")
        ):
            print(n, hex(v), file=sys.stderr)

            init_overrides[v] = 0
    kernel = sym("shizuku::kernel_instance")
    kobj = sym("shizuku::kernel_object_instance")
    k_init = [
        v
        for n, v in syms.items()
        if n.startswith("shizuku::templates::kernel<") and n.endswith("::init()")
    ][0]
    init_overrides[sym("shizuku::boards::rp2350_pico2::init(")] = 0

    invoke(k_init, kernel)
    invoke(
        next(
            v
            for n, v in syms.items()
            if n.startswith("shizuku::templates::kernel_object<")
            and n.endswith("::init()")
        ),
        kobj,
    )
    print("kobj done", file=sys.stderr)
    invoke(sym("::handler_entry()"))
    invoke(sym("::set_object_handler("), kernel, r(R[0]), 0)
    invoke(sym("::lend_boot_stack()"), 0x2007E000, kobj)
    base, sz, ledger, cap = u32(u.mem_read(0x2007E000, 16))
    print("stack", hex(base), sz, hex(ledger), cap, file=sys.stderr)
    u.mem_write(r(SP), p32(ledger, cap))
    invoke(sym("::bootstrap("), kernel, STOP | 1, base, sz)
    msp = r(MSP)

    print("booted", hex(r(CTRL)), hex(r(SP)), hex(r(PSP)), file=sys.stderr)
    mode = sys.argv[3]
    worker = syms["u_cost_parent_worker"]
    leaf = (
        syms["u_cost_child_worker"]
        if mode != "cost"
        else sym(
            "armv8m_abi::wrapper<&shizuku::selftest::(anonymous namespace)::cost_leaf>"
        )
    )
    caller = sym("::op_call(") if mode == "cost" else worker
    svc = next(
        i.address
        for i in cs.disasm(u.mem_read(caller, 0x1C0), caller)
        if i.mnemonic == "svc"
    )

    def svc_call(*args, stop=None):
        # Equivalent stack slot convention to armv8m_abi::syscall before the audited window.
        old = r(PSP)
        w(PSP, (old & ~31) - 64)
        regs(list(args) + [0] * (5 - len(args)) + [0])
        done = svc + 2 if stop is None else stop
        stop_at.add(done)
        go(svc)
        stop_at.remove(done)
        if stop is None:
            w(PSP, old)
        return r(R[0]), r(R[1])

    parent, child = 54, 55
    if mode == "nested":
        assert svc_call(1, parent, worker | 1, 0) == (0, parent)
        svc_call(4, parent, 0, 0, stop=worker)
        assert last[-1] == worker
    if mode == "cost":
        child = 36
    assert svc_call(1, child, leaf | 1, 0) == (0, child)
    if mode != "cost":
        err, desc = svc_call(32, child, 0, 0)
        assert (err, desc) == (0, 0)
    if mode != "cost":
        u.mem_write(syms["u_cost_p_data_pool"], p32(child, leaf | 1, desc, 1))
    entry_state = u.context_save()
    for api in (4,) if mode == "cost" else (4, 33):
        trace.clear()
        events.clear()
        stores.clear()
        u.context_restore(entry_state)
        w(LR, STOP | 1)
        regs([41 if mode == "cost" else (14 if api == 4 else 17), 0, 0, 0])
        stop_at_svc = True
        go(caller)
        stop_at_svc = False
        svc = last[-1]
        assert u.mem_read(svc, 2) == b"\x00\xdf"
        assert r(R[0]) == api and r(PSP) % 32 == 0
        assert tuple(r(x) for x in R[1:4]) == (
            (child, 0, 41) if api == 4 else (desc, 41, 0)
        )
        stop_at.add(svc + 2)
        record = True
        go(svc)
        record = False
        stop_at.remove(svc + 2)
        result = r(R[0]), r(R[1])
        print(
            "TRACE",
            mode,
            api,
            len(trace),
            result,
            [(n, hex(sp), list(map(hex, v)), d) for n, sp, v, d in events],
            file=sys.stderr,
        )
        assert result == (0, 42)
        initial_depth = int(mode == "nested")
        assert [e[3] for e in events] == [
            initial_depth,
            initial_depth + 1,
            initial_depth + 1,
            initial_depth,
        ]
        assert r(CTRL) == 2
        assert [e[0] for e in events] == ["svc", "return", "svc", "return"]
        assert (
            events[0][2][0] == api
            and events[2][2][0] == 2
            and events[2][2][4] == 0xA55A
        )
        assert events[0][1] == events[1][1] == events[3][1]
        assert events[3][2][6] == svc + 2
        assert [pc for pc, _, _ in trace].count(syms["SVC_Handler"]) == 2
        assert leaf in [pc for pc, _, _ in trace] and trace[0][0] == svc
        if syms["SVC_Handler"] >= 0x20000000:
            assert not any(addr >= 0x40000000 for _, addr, _, _ in stores)
            assert not any(
                next(cs.disasm(code, pc)).mnemonic in ("dsb", "dmb", "isb")
                for pc, _, code in trace
            )
            assert all(0x20000440 <= pc < 0x20033484 for pc, _, _ in trace)
        else:
            assert mode == "cost"
            assert [addr for _, addr, _, _ in stores if addr >= 0x40000000] == [
                0xE000ED98,
                0xE000ED9C,
                0xE000EDA0,
            ] * 2
        for role in (
            "call_method" if api == 4 else "call_descriptor",
            "exit_method",
            "generic",
        ):
            matches = [
                v
                for n, v in syms.items()
                if ("armv8m_svc_detail::" + role + "(") in n and "[clone" not in n
            ]
            assert len(matches) == 1, (role, matches)
            assert [pc for pc, _, _ in trace].count(matches[0]) == (
                0 if role == "generic" else 1
            )
        with open(f"{sys.argv[2]}-{api}.raw", "w") as out:
            for addr, size, code in trace:
                i = next(cs.disasm(code, addr))
                print(
                    f"{addr:08x}\t{code.hex()}\t{i.mnemonic} {i.op_str}".rstrip(),
                    file=out,
                )
        with open(f"{sys.argv[2]}-{api}.stores", "w") as out:
            for seq, addr, size, value in stores:
                print(f"{seq}\t{addr:08x}\t{size}\t{value:0{size * 2}x}", file=out)
