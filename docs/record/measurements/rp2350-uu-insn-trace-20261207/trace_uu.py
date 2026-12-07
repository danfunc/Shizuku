"""U-mode IPC instruction trace (unicorn).

STATUS (2026-12-07): executed. nested pp / up / uu and depth1 pp all run to DONE
with every assertion passing. Numbers are in the log files written to the scratch
prefix (PREFIX.log). Table and commit not yet made (intermediate report).

Header:, P->P / U->P / U->U, API 4 and 33.

Usage (the venv launcher must be the first token; see the .md):
  venv/bin/python trace_uu.py ELF PREFIX depth1|nested pp|up|uu

Shapes:
  depth1  boot thread calls the child directly (trace.py depth1). pp only.
  nested  boot thread calls parent P (CALL_METHOD, depth 0 -> 1), P calls child
          C (depth 1 -> 2 -> 1), P returns (depth 0). This is the structure of
          the product's own measurement (rp2350_u_cost, ce41059: CALL_METHOD(P)
          from the root, cmd 2/3 inside P).

Kinds:
  pp  caller P privileged, callee C privileged
  up  caller P unprivileged (OBJECT_UNPRIVILEGED), callee C privileged
  uu  caller P unprivileged, callee C unprivileged

Product code executed in the emulator: kernel boot (as trace.py), the object
svcs (CREATE_OBJECT, CALL_METHOD, CREATE_METHOD_DESCRIPTOR), the arch helpers
set_object_bounds and the scoped_code_window ctor, u_cost_parent_worker (cmd 1
/ 14 / 17), u_cost_child_worker, and the svc entry/exit path.
Direct memory writes are logged in DIRECT_WRITE lines and listed in the .md.

Unicorn does not enforce the MPU, so U-mode is modelled only through
CONTROL.nPRIV and the MPU register stores, which are recorded.
"""

import sys, subprocess, struct, collections
from elftools.elf.elffile import ELFFile
from unicorn import *
from unicorn.arm_const import *
from capstone import *

ELF, PREFIX, SHAPE, KIND = sys.argv[1:5]
# Log goes to a scratch file so the launch command needs no shell redirection.
sys.stderr = open(PREFIX + ".log", "w", buffering=1)
assert SHAPE in ("depth1", "nested") and KIND in ("pp", "up", "uu"), (SHAPE, KIND)
if KIND != "pp" and SHAPE != "nested":
    sys.exit("[blocked] a U caller at depth 0 needs a SPAWNed U thread; PendSV is not emulated")
CALLER_U = KIND in ("up", "uu")
CALLEE_U = KIND == "uu"
OBJECT_UNPRIVILEGED = 1 << 1
PARENT_ID, CHILD_ID = 54, 55
MPU_BASE = 0xE000ED90
MPU_CTRL, MPU_RNR, MPU_RBAR, MPU_RLAR = 0xE000ED94, 0xE000ED98, 0xE000ED9C, 0xE000EDA0
CTOR_OBJ = 0x20080F00  # scratch for scoped_code_window object (below MSP top 0x20081800)

syms = {}
for line in subprocess.check_output(["arm-none-eabi-nm", "-C", ELF], text=True).splitlines():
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
svc_ctrl = []  # CONTROL at each svc entry inside the window
leaf_ctrl = []  # CONTROL at each child-worker instruction inside the window
mem_writes = []  # every direct (python-side) memory write, for the report
msp_reads = []  # (nPRIV, MSP as read) at each svc entry: probe for the RAZ question
record = False
stop_at = {STOP}
last = collections.deque(maxlen=16)
total = 0
next_pc = None
stop_at_svc = False
init_overrides = {}
LEAF = None
kernel = None
for name in ["malloc", "puts", "printf", "__wrap_printf", "__wrap_puts"]:
    if name in syms:
        init_overrides[syms[name]] = 0x20056000 if name == "malloc" else 0


def dwrite(what, addr, data):
    mem_writes.append((what, addr, len(data)))
    u.mem_write(addr, data)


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
    # CONTROL.nPRIV is not written here: the product's return_resumed writes it
    # (msr control, next_control = context->control & 1) before this exception return.
    w(XPSR, frame[-1])
    w(CTRL, r(CTRL) | 2)
    w(PSP, stack + 32 + (4 if frame[-1] & 512 else 0))
    for reg, v in zip(R[:6], frame):
        w(reg, v)
    return frame[-2]


def to_exception(pc):
    # Measured: in Thread mode with CONTROL.nPRIV=1, unicorn reads PSP and MSP as 0
    # (RAZ), and writes to CONTROL.nPRIV are ignored (CONTROL stays 0x3). The hardware
    # exception entry switches to handler mode first, and handler mode is privileged.
    # So: keep the thread xPSR for the frame, set IPSR=11 (entry), then read PSP/MSP.
    caller_ctrl = r(CTRL)
    thread_xpsr = r(XPSR)
    w(XPSR, (1 << 24) | 11)
    print("HANDLER_VIEW caller_ctrl=%#x psp=%#x msp=%#x" % (
        caller_ctrl, r(PSP), r(MSP)), file=sys.stderr)
    return to_exception_body(pc, caller_ctrl, thread_xpsr)


def to_exception_body(pc, caller_ctrl, thread_xpsr):
    # SPSEL must be 1 (thread on PSP); nPRIV is whatever the caller runs with.
    assert caller_ctrl & 2, hex(caller_ctrl)
    # Probe: is MSP readable from Thread mode with nPRIV=1? Record it, then check
    # MSP only in privileged Thread mode; from_exception checks it in handler mode.
    msp_reads.append((caller_ctrl & 1, r(MSP)))
    assert r(MSP) == msp, (hex(r(MSP)), hex(msp))  # handler view: readable for U callers too
    print("SVC_ENTRY pc=%#x psp=%#x ctrl=%#x msp=%#x r0=%#x" % (
        pc, r(PSP), r(CTRL), r(MSP), r(R[0])), file=sys.stderr)
    if record:
        svc_ctrl.append(caller_ctrl)
    stack = r(PSP)
    aligned = stack & ~7
    frame = [r(i) for i in R[:6]] + [pc + 2, thread_xpsr | (512 if aligned != stack else 0)]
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
        if pc == LEAF:
            leaf_ctrl.append(r(CTRL))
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


def real_psp():
    # PSP as the hardware holds it: unicorn RAZ/WIs PSP in thread mode with nPRIV=1,
    # so read it in handler view (IPSR=11), then restore the thread xPSR.
    x = r(XPSR)
    w(XPSR, (1 << 24) | 11)
    v = r(PSP)
    w(XPSR, x)
    return v


def mpu_writes(stores_):
    # Decode the MPU register stores in order: (name, region-at-time, value).
    out = []
    region = None
    for _, addr, _, value in stores_:
        if addr == MPU_RNR:
            region = value
            out.append(("RNR", region, value))
        elif addr == MPU_RBAR:
            out.append(("RBAR", region, value))
        elif addr == MPU_RLAR:
            out.append(("RLAR", region, value))
        elif addr == MPU_CTRL:
            out.append(("CTRL", None, value))
        elif MPU_BASE <= addr < MPU_BASE + 0x40:
            out.append(("OTHER", region, addr, value))
    return out


if __name__ == "__main__":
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
    dwrite("boot stack ledger (stack slot at SP)", r(SP), p32(ledger, cap))
    invoke(sym("::bootstrap("), kernel, STOP | 1, base, sz)
    msp = r(MSP)

    print("booted", hex(r(CTRL)), hex(r(SP)), hex(r(PSP)), file=sys.stderr)
    worker = syms["u_cost_parent_worker"]
    leaf = syms["u_cost_child_worker"]
    LEAF = leaf
    svc_site = next(
        i.address
        for i in cs.disasm(u.mem_read(worker, 0x1C0), worker)
        if i.mnemonic == "svc"
    )
    p_pool = syms["u_cost_p_data_pool"]
    c_pool = syms["u_cost_c_data_pool"]

    def svc_call(*args, stop=None):
        # Same convention as trace.py: the svc is issued from the worker's own svc site.
        # PSP is accessed in handler view (see real_psp); a thread-mode U caller cannot.
        x = r(XPSR)
        w(XPSR, (1 << 24) | 11)
        old = r(PSP)
        w(PSP, (old & ~31) - 64)
        w(XPSR, x)
        print("SVC_CALL", args, "psp=%#x ctrl=%#x" % (old, r(CTRL)), file=sys.stderr)
        regs(list(args) + [0] * (5 - len(args)) + [0])
        done = svc_site + 2 if stop is None else stop
        stop_at.add(done)
        go(svc_site)
        stop_at.remove(done)
        if stop is None:
            x = r(XPSR)
            w(XPSR, (1 << 24) | 11)
            w(PSP, old)
            w(XPSR, x)
        return r(R[0]), r(R[1])

    if SHAPE == "depth1":
        child = 55
        assert svc_call(1, child, leaf | 1, 0) == (0, child)
        err, desc = svc_call(32, child, 0, 0)
        assert (err, desc) == (0, 0)
        dwrite("p_pool[0..3] = child, leaf|1, desc, rounds", p_pool, p32(child, leaf | 1, desc, 1))
        caller = worker
    else:
        parent, child = PARENT_ID, CHILD_ID
        if CALLER_U:
            # Steps 1 and 1b of ce41059 rp2350_u_cost: object bounds for P and C
            # (5th argument of set_object_bounds is the stack slot at SP).
            dwrite("set_object_bounds 5th arg (stack slot at SP)", r(SP), p32(0))
            invoke(
                sym("armv8m<8u, 4u>::set_object_bounds("),
                parent, p_pool, p_pool + 256, 0,
            )
            invoke(
                sym("armv8m<8u, 4u>::set_object_bounds("),
                child, c_pool, c_pool + 256, 0,
            )
            # Code window RO+X (region 1) via the product's scoped_code_window ctor.
            invoke(
                sym(
                    "scoped_code_window<shizuku::archs::armv8m<8u, 4u>, "
                    "shizuku::selftest::rp2350_u_cost()::{lambda()#1} const>::scoped_code_window("
                ),
                CTOR_OBJ,
                syms["u_cost_code_begin"],
                syms["u_cost_code_end"],
            )
        # Shared data pool as ce41059 steps 3: zero, then [child, leaf|1, desc, rounds].
        dwrite("p_pool zero-fill (256 B)", p_pool, bytes(256))
        dwrite("p_pool[0..1] = child, leaf|1 (before cmd 1)", p_pool, p32(child, leaf | 1))
        assert svc_call(1, parent, worker | 1, OBJECT_UNPRIVILEGED if CALLER_U else 0) == (0, parent)
        # Enter P at its worker entry (P runs at depth 1, its own privilege).
        # Child creation uses the same harness svc for every kind (flags only differ).
        # The product's cmd 1 path (CALL_METHOD(P,1) returning to root) is not used:
        # after that root call returned, the root read as CONTROL=0x3 (see the log).
        svc_call(4, parent, 0, 0, stop=worker)
        assert last[-1] == worker
        assert svc_call(1, child, leaf | 1, OBJECT_UNPRIVILEGED if CALLEE_U else 0) == (0, child)
        err, desc = svc_call(32, child, 0, 0)
        assert (err, desc) == (0, 0)
        dwrite("p_pool[0..3] = child, leaf|1, desc, rounds", p_pool, p32(child, leaf | 1, desc, 1))
        caller = worker

    entry_state = u.context_save()
    print(
        "ENTRY", SHAPE, KIND, "caller_ctrl=%#x" % r(CTRL), "caller_nPRIV=%d" % (r(CTRL) & 1),
        "expected_nPRIV=%d" % int(CALLER_U), file=sys.stderr,
    )
    if SHAPE == "nested":
        assert (r(CTRL) & 1) == int(CALLER_U), hex(r(CTRL))
    for api in (4, 33):
        for rnd in (0, 1):
            trace.clear()
            events.clear()
            stores.clear()
            svc_ctrl.clear()
            leaf_ctrl.clear()
            u.context_restore(entry_state)
            w(LR, STOP | 1)
            regs([14 if api == 4 else 17, 0, 0, 0])
            stop_at_svc = True
            go(caller)
            stop_at_svc = False
            svc = last[-1]
            assert u.mem_read(svc, 2) == b"\x00\xdf"
            assert r(R[0]) == api and real_psp() % 32 == 0
            assert tuple(r(x) for x in R[1:4]) == (
                (child, 0, 41) if api == 4 else (desc, 41, 0)
            )
            # The caller's svc is issued at the caller's own privilege.
            assert (r(CTRL) & 1) == int(CALLER_U), hex(r(CTRL))
            stop_at.add(svc + 2)
            record = True
            go(svc)
            record = False
            stop_at.remove(svc + 2)
            result = r(R[0]), r(R[1])
            initial_depth = int(SHAPE == "nested")
            print(
                "TRACE", SHAPE, KIND, api, "round", rnd, len(trace), result,
                [(n, hex(sp), list(map(hex, v)), d) for n, sp, v, d in events],
                file=sys.stderr,
            )
            # Round trip: the call returns the product's reply with no error.
            assert result == (0, 42), result
            assert [e[3] for e in events] == [
                initial_depth,
                initial_depth + 1,
                initial_depth + 1,
                initial_depth,
            ]
            assert [e[0] for e in events] == ["svc", "return", "svc", "return"]
            # The caller resumes with its own nPRIV.
            assert (r(CTRL) & 3) == (2 | int(CALLER_U)), hex(r(CTRL))
            assert events[0][2][0] == api and events[2][2][0] == 2 and events[2][2][4] == 0xA55A
            assert events[0][1] == events[1][1] == events[3][1]
            assert events[3][2][6] == svc + 2
            # Privilege of each side: the child runs at the callee's privilege, and
            # the svc entries show the caller (first) and the child (second) privilege.
            assert len(svc_ctrl) == 2, svc_ctrl
            assert (svc_ctrl[0] & 1) == int(CALLER_U), hex(svc_ctrl[0])
            assert (svc_ctrl[1] & 1) == int(CALLEE_U), hex(svc_ctrl[1])
            assert leaf_ctrl and all((c & 1) == int(CALLEE_U) for c in leaf_ctrl), leaf_ctrl
            assert [pc for pc, _, _ in trace].count(syms["SVC_Handler"]) == 2
            assert leaf in [pc for pc, _, _ in trace] and trace[0][0] == svc
            if syms["SVC_Handler"] >= 0x20000000:
                assert not any(addr >= 0x40000000 and not (MPU_BASE <= addr < MPU_BASE + 0x40)
                               for _, addr, _, _ in stores)
                assert all(0x20000440 <= pc < 0x20033484 for pc, _, _ in trace)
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
            dsb = sum(
                1
                for pc, _, code in trace
                if next(cs.disasm(code, pc)).mnemonic in ("dsb", "dmb", "isb")
            )
            mpu = mpu_writes(stores)
            mpu_count = sum(1 for _, addr, _, _ in stores if MPU_BASE <= addr < MPU_BASE + 0x40)
            print(
                "COUNT", SHAPE, KIND, "api", api, "round", rnd,
                "insns", len(trace), "svc_entries", len(svc_ctrl),
                "mpu_store_insns", mpu_count, "dsb_dmb_isb", dsb,
                file=sys.stderr,
            )
            for item in mpu:
                print("MPU", SHAPE, KIND, api, "round", rnd, item, file=sys.stderr)
            if SHAPE == "depth1" and KIND == "pp":
                assert len(trace) == (479 if api == 4 else 452), len(trace)
            if rnd == 1:
                with open(f"{PREFIX}-{api}.raw", "w") as out:
                    for addr, size, code in trace:
                        i = next(cs.disasm(code, addr))
                        print(
                            f"{addr:08x}\t{code.hex()}\t{i.mnemonic} {i.op_str}".rstrip(),
                            file=out,
                        )
                with open(f"{PREFIX}-{api}.stores", "w") as out:
                    for seq, addr, size, value in stores:
                        print(f"{seq}\t{addr:08x}\t{size}\t{value:0{size * 2}x}", file=out)
    for what, addr, n in mem_writes:
        print("DIRECT_WRITE", what, hex(addr), n, file=sys.stderr)
    print("DONE", SHAPE, KIND, file=sys.stderr)
