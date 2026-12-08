#!/usr/bin/env python3
"""Compare RP2350 IPC instructions and heap between product ELF and svc_inline_loop ELF.

Normalizes only:
- line-start address -> function-relative offset (+0xNNNN),
- inter-function branch target hex address -> symbolic <symbol+offset>,
- PC-relative objdump comment address -> symbolic (<symbol+offset>), keeping #imm and raw bytes,
- literal-pool .word pointing to printable .rodata C strings -> <rodata_cstr:"...">, or
  within exact readelf-sized OBJECT/FUNC symbol bounds -> <symbol+offset>.

Any immediate constant difference, unmapped .word constant difference, intra-function branch
offset difference, cross-function branch target difference, or duplicate/ambiguous symbol match
fails closed.
"""

from __future__ import annotations

import argparse
import bisect
import hashlib
import re
import subprocess
import sys
from dataclasses import dataclass
from pathlib import Path
from typing import Callable

REQUIRED_HEAP_BYTES = 134984

EXACT_SYMBOLS = [
    "shizuku_armv8m_svc_entry",
    "shizuku_armv8m_svc_handler",
    "shizuku_armv8m_pendsv_entry",
    "shizuku_pendsv_dispatch",
    "shizuku_arm_prepare_restore",
    "shizuku_current_context",
]

OMITTED_EXPECTED = [
    ("armv8m_prepare_resume", "OMITTED_INLINED"),
    ("shizuku_restore_region_window", "OMITTED_GC_OR_UNUSED"),
]

SUBSTRING_SYMBOLS = [
    ("call_method", "armv8m_svc_detail::call_method"),
    ("call_descriptor", "armv8m_svc_detail::call_descriptor"),
    ("exit_method", "armv8m_svc_detail::exit_method"),
    ("forward_child_exit", "armv8m_svc_detail::forward_child_exit"),
    ("generic", "armv8m_svc_detail::generic"),
    ("pend_tail", "armv8m_svc_detail::pend_tail"),
    ("corrupt_ledger", "armv8m_svc_detail::corrupt_ledger"),
    ("armv8m_refresh_resume_grant", "armv8m_refresh_resume_grant"),
]

FORBIDDEN_SYMBOLS_CANDIDATE = [
    "g_svc_inline_cnt_scratch",
    "shizuku_svc_inline_cnt_call_entry",
    "shizuku_rp2350_svc_inline_cnt_record",
]

BRANCH_MNEMONICS = {
    "b", "b.n", "b.w", "bl", "blx", "bx",
    "beq", "bne", "bcs", "bhs", "bcc", "blo", "bmi", "bpl",
    "bvs", "bvc", "bhi", "bls", "bge", "blt", "bgt", "ble",
    "beq.n", "bne.n", "bcs.n", "bhs.n", "bcc.n", "blo.n",
    "bmi.n", "bpl.n", "bvs.n", "bvc.n", "bhi.n", "bls.n",
    "bge.n", "blt.n", "bgt.n", "ble.n",
    "beq.w", "bne.w", "bcs.w", "bhs.w", "bcc.w", "blo.w",
    "bmi.w", "bpl.w", "bvs.w", "bvc.w", "bhi.w", "bls.w",
    "bge.w", "blt.w", "bgt.w", "ble.w",
    "cbz", "cbnz", "adr", "adr.w",
}

INSN_RE = re.compile(r"^\s*([0-9a-fA-F]+):\s+([0-9a-fA-F ]+?)\s{2,}(.+)$")
WORD_RE = re.compile(r"^\.word\s+0x([0-9a-fA-F]+)(?:\s*(?:;|@).*)?$")
PC_COMMENT_RE = re.compile(
    r"(;\s*\(|@\s*\()([0-9a-fA-F]+)\s+(<[^>]+>)\)|((?:;|@)\s+)([0-9a-fA-F]+)\s+(<[^>]+>)\s*$"
)
TARGET_ADDR_RE = re.compile(r"\b([0-9a-fA-F]{4,8})\s+(<[^>]+>)")


@dataclass(frozen=True)
class SizedSymbol:
    addr: int
    size: int
    kind: str
    name: str


def run_cmd(cmd: list[str]) -> str:
    res = subprocess.run(cmd, check=True, capture_output=True, text=True)
    return res.stdout


def load_nm_symbols(elf: Path) -> tuple[list[tuple[int, str, str]], dict[str, list[int]]]:
    out = run_cmd(["arm-none-eabi-nm", "-n", str(elf)])
    entries: list[tuple[int, str, str]] = []
    by_name: dict[str, list[int]] = {}
    for line in out.splitlines():
        parts = line.split()
        if len(parts) < 3:
            continue
        try:
            addr = int(parts[0], 16)
        except ValueError:
            continue
        sym_type = parts[1]
        name = parts[2]
        entries.append((addr, sym_type, name))
        by_name.setdefault(name, []).append(addr)
    return entries, by_name


def parse_readelf_symbols(
    readelf_out: str, nm_entries: list[tuple[int, str, str]]
) -> tuple[dict[str, tuple[int, int]], dict[str, list[tuple[int, int]]], list[SizedSymbol]]:
    """Parse FUNC ranges and sized OBJECT/FUNC table; track duplicates explicitly."""
    ranges: dict[str, tuple[int, int]] = {}
    duplicates: dict[str, list[tuple[int, int]]] = {}
    sized_syms: list[SizedSymbol] = []
    zero_sized_funcs: set[str] = set()

    for line in readelf_out.splitlines():
        parts = line.split()
        if len(parts) < 8:
            continue
        sym_type = parts[3]
        if sym_type not in {"FUNC", "OBJECT"}:
            continue
        try:
            raw_val = int(parts[1], 16)
            size = int(parts[2], 0)
        except ValueError:
            continue
        name = parts[7]
        val = (raw_val & ~1) if sym_type == "FUNC" else raw_val
        if val != 0 and size > 0:
            sized_syms.append(SizedSymbol(val, size, sym_type, name))
        if sym_type != "FUNC":
            continue
        if size > 0:
            span = (val, val + size)
            if name in ranges or name in duplicates:
                duplicates.setdefault(name, [ranges[name]] if name in ranges else []).append(span)
                ranges.pop(name, None)
            else:
                ranges[name] = span
        elif val != 0:
            zero_sized_funcs.add(name)

    if zero_sized_funcs:
        text_syms = [
            (addr & ~1, name)
            for addr, stype, name in nm_entries
            if not name.startswith("$") and stype.upper() in {"T", "W"}
        ]
        text_syms.sort(key=lambda x: x[0])
        for idx, (addr, name) in enumerate(text_syms):
            if name not in zero_sized_funcs:
                continue
            for nxt_addr, _ in text_syms[idx + 1 :]:
                if nxt_addr > addr:
                    span = (addr, nxt_addr)
                    if name in ranges or name in duplicates:
                        duplicates.setdefault(
                            name, [ranges[name]] if name in ranges else []
                        ).append(span)
                        ranges.pop(name, None)
                    else:
                        ranges[name] = span
                    break

    sized_syms.sort(key=lambda s: (s.addr, -s.size, s.name))
    return ranges, duplicates, sized_syms


def find_match_by_substring(
    all_func_names: set[str], needle: str
) -> list[str]:
    if needle in {"call_method", "call_descriptor", "exit_method",
                  "forward_child_exit", "generic", "pend_tail", "corrupt_ledger"}:
        pat = re.compile(rf"_ZN7shizuku17armv8m_svc_detailL?\d*{re.escape(needle)}")
        return sorted(k for k in all_func_names if pat.search(k))
    return sorted(k for k in all_func_names if needle in k)


def read_rodata_cstr(
    elf: Path, addr: int, ro_start: int, ro_end: int
) -> str | None:
    if not (ro_start <= addr < ro_end):
        return None
    out = run_cmd(
        [
            "arm-none-eabi-objdump",
            "-s",
            f"--start-address=0x{addr:x}",
            f"--stop-address=0x{min(addr + 128, ro_end):x}",
            str(elf),
        ]
    )
    raw = bytearray()
    for line in out.splitlines():
        m = re.match(r"^\s*[0-9a-fA-F]+\s+([0-9a-fA-F ]{8,36})\s{2}", line)
        if not m:
            continue
        for tok in m.group(1).split():
            if len(tok) % 2 == 0:
                raw.extend(bytes.fromhex(tok))
    nul = raw.find(0)
    if nul <= 0:
        return None
    try:
        text = raw[:nul].decode("ascii")
    except UnicodeDecodeError:
        return None
    if all(32 <= ord(ch) < 127 for ch in text):
        return text
    return None


def resolve_sized_symbol(
    addr: int, sized_addrs: list[int], sized_syms: list[SizedSymbol]
) -> str | None:
    """Resolve addr only if it falls strictly within [sym.addr, sym.addr + sym.size)."""
    idx = bisect.bisect_right(sized_addrs, addr)
    best: SizedSymbol | None = None
    # Walk backwards over symbols starting at or before addr; stop once a symbol cannot reach addr.
    for j in range(idx - 1, -1, -1):
        cand = sized_syms[j]
        if cand.addr <= addr < cand.addr + cand.size:
            if best is None or cand.size < best.size:
                best = cand
        elif addr - cand.addr > 0x20000:
            break
    if best is None:
        return None
    off = addr - best.addr
    if best.kind == "FUNC":
        off &= ~1
    return f"<{best.name}+0x{off:x}>" if off else f"<{best.name}>"


def format_word_operand(
    val: int,
    sized_addrs: list[int],
    sized_syms: list[SizedSymbol],
    ro_range: tuple[int, int] | None,
    cstr_reader: Callable[[int], str | None],
) -> tuple[str, bool]:
    """Return (formatted_operand, is_symbolized). Unmapped constants stay exact raw hex."""
    if ro_range is not None and ro_range[0] <= val < ro_range[1]:
        cstr = cstr_reader(val)
        if cstr is not None:
            return f'<rodata_cstr:"{cstr}">', True
    sym_ref = resolve_sized_symbol(val, sized_addrs, sized_syms)
    if sym_ref is not None:
        return sym_ref, True
    return f"0x{val:08x}", False


def normalize_disassembly_lines(
    objdump_out: str,
    start: int,
    stop: int,
    sized_addrs: list[int],
    sized_syms: list[SizedSymbol],
    ro_range: tuple[int, int] | None,
    cstr_reader: Callable[[int], str | None],
) -> list[str]:
    normalized: list[str] = []
    for line in objdump_out.splitlines():
        m = INSN_RE.match(line)
        if not m:
            continue
        addr = int(m.group(1), 16)
        raw_bytes = " ".join(m.group(2).split())
        asm = " ".join(m.group(3).split())
        rel = addr - start

        # Case 1: literal pool .word 0xHEX
        wm = WORD_RE.match(asm)
        if wm:
            val = int(wm.group(1), 16)
            operand, symbolized = format_word_operand(
                val, sized_addrs, sized_syms, ro_range, cstr_reader
            )
            bytes_col = "<word-sym>" if symbolized else raw_bytes
            normalized.append(f"+0x{rel:04x}: {bytes_col:<11s} .word {operand}")
            continue

        # Normalize only PC-relative objdump comment annotations:
        # "@ (20028fac <sym+0x1ac>)" -> "@ (<sym+0x1ac>)" and
        # "@ 20028fbc <sym+0x1ac>" -> "@ <sym+0x1ac>".
        # Instruction immediate (#imm) and raw opcode bytes stay verbatim.
        asm_norm = PC_COMMENT_RE.sub(
            lambda mm: f"{mm.group(1)}{mm.group(3)})" if mm.group(1) is not None else f"{mm.group(4)}{mm.group(6)}",
            asm,
        )
        mnemonic = asm_norm.split()[0].lower()

        bytes_col = raw_bytes
        if mnemonic in BRANCH_MNEMONICS:
            tm = TARGET_ADDR_RE.search(asm_norm)
            if tm:
                target_addr = int(tm.group(1), 16)
                asm_norm = TARGET_ADDR_RE.sub(lambda mm: mm.group(2), asm_norm)
                # Intra-function branches keep raw opcode bytes too; only cross-function
                # branches normalize the PC-relative encoding while preserving <sym+off>.
                if not (start <= target_addr < stop):
                    bytes_col = "<branch>"

        normalized.append(f"+0x{rel:04x}: {bytes_col:<11s} {asm_norm}")
    return normalized


def disassemble_range(
    elf: Path,
    start: int,
    stop: int,
    sized_addrs: list[int],
    sized_syms: list[SizedSymbol],
    ro_range: tuple[int, int] | None,
) -> list[str]:
    out = run_cmd(
        [
            "arm-none-eabi-objdump",
            "-d",
            f"--start-address=0x{start:x}",
            f"--stop-address=0x{stop:x}",
            str(elf),
        ]
    )

    def _read_cstr(addr: int) -> str | None:
        assert ro_range is not None
        return read_rodata_cstr(elf, addr, ro_range[0], ro_range[1])

    return normalize_disassembly_lines(
        out, start, stop, sized_addrs, sized_syms, ro_range, _read_cstr
    )


def sha256_file(path: Path) -> str:
    h = hashlib.sha256()
    with path.open("rb") as f:
        for chunk in iter(lambda: f.read(65536), b""):
            h.update(chunk)
    return h.hexdigest()


def main() -> int:
    parser = argparse.ArgumentParser()
    parser.add_argument("--product-elf", required=True, type=Path)
    parser.add_argument("--candidate-elf", required=True, type=Path)
    parser.add_argument("--candidate-uf2", type=Path, default=None)
    parser.add_argument("--min-heap", type=int, default=REQUIRED_HEAP_BYTES)
    args = parser.parse_args()

    print(f"product_elf={args.product_elf} sha256={sha256_file(args.product_elf)}")
    print(f"candidate_elf={args.candidate_elf} sha256={sha256_file(args.candidate_elf)}")
    if args.candidate_uf2 is not None:
        print(f"candidate_uf2={args.candidate_uf2} sha256={sha256_file(args.candidate_uf2)}")

    prod_nm, prod_by_name = load_nm_symbols(args.product_elf)
    cand_nm, cand_by_name = load_nm_symbols(args.candidate_elf)
    prod_ranges, prod_dups, prod_sized = parse_readelf_symbols(
        run_cmd(["arm-none-eabi-readelf", "-s", "-W", str(args.product_elf)]), prod_nm
    )
    cand_ranges, cand_dups, cand_sized = parse_readelf_symbols(
        run_cmd(["arm-none-eabi-readelf", "-s", "-W", str(args.candidate_elf)]), cand_nm
    )

    def ro_bounds(by_name: dict[str, list[int]]) -> tuple[int, int] | None:
        s = by_name.get("__shizuku_rodata_start__", [])
        e = by_name.get("__shizuku_rodata_end__", [])
        if len(s) == 1 and len(e) == 1:
            return (s[0], e[0])
        return None

    prod_ro = ro_bounds(prod_by_name)
    cand_ro = ro_bounds(cand_by_name)

    heap_failed = False
    for label, by_name in [("product", prod_by_name), ("candidate", cand_by_name)]:
        hl = by_name.get("__HeapLimit", [])
        end = by_name.get("__end__", [])
        if len(hl) != 1 or len(end) != 1:
            print(f"ERROR: missing or duplicate __HeapLimit/__end__ in {label} ELF")
            heap_failed = True
        else:
            heap_bytes = hl[0] - end[0]
            ok = heap_bytes >= args.min_heap
            print(
                f"heap[{label}]: __HeapLimit=0x{hl[0]:08x} "
                f"__end__=0x{end[0]:08x} free={heap_bytes}B "
                f"(required>={args.min_heap}B) -> {'PASS' if ok else 'FAIL'}"
            )
            if not ok:
                heap_failed = True

    hook_failed = False
    for sym in FORBIDDEN_SYMBOLS_CANDIDATE:
        if sym in cand_by_name:
            print(f"ERROR: forbidden hook symbol present in candidate ELF: {sym}")
            hook_failed = True
        else:
            print(f"hook_absent[candidate]: {sym} -> ABSENT (PASS)")

    prod_all_funcs = set(prod_ranges) | set(prod_dups)
    cand_all_funcs = set(cand_ranges) | set(cand_dups)

    symbol_failed = False
    for sym_name, reason in OMITTED_EXPECTED:
        in_p = sorted(k for k in prod_all_funcs if sym_name in k)
        in_c = sorted(k for k in cand_all_funcs if sym_name in k)
        if in_p or in_c:
            print(
                f"omitted_symbol[{sym_name}]: UNEXPECTED_PRESENT "
                f"(product={in_p}, candidate={in_c})"
            )
            symbol_failed = True
        else:
            print(f"omitted_symbol[{sym_name}]: product={reason} candidate={reason}")

    pairs: list[tuple[str, str, str]] = []
    for exact in EXACT_SYMBOLS:
        if exact in prod_dups or exact in cand_dups:
            print(
                f"compare[{exact}]: AMBIGUOUS_MULTIPLE_MATCH "
                f"(prod_dups={prod_dups.get(exact)}, cand_dups={cand_dups.get(exact)})"
            )
            symbol_failed = True
            continue
        if exact not in prod_ranges or exact not in cand_ranges:
            print(
                f"compare[{exact}]: MISSING "
                f"(product={exact in prod_ranges}, candidate={exact in cand_ranges})"
            )
            symbol_failed = True
            continue
        pairs.append((exact, exact, exact))

    for needle, label in SUBSTRING_SYMBOLS:
        pm = find_match_by_substring(prod_all_funcs, needle)
        cm = find_match_by_substring(cand_all_funcs, needle)
        if len(pm) != 1 or len(cm) != 1 or pm[0] in prod_dups or cm[0] in cand_dups:
            status = "AMBIGUOUS_MULTIPLE_MATCH" if (len(pm) > 1 or len(cm) > 1 or any(m in prod_dups for m in pm) or any(m in cand_dups for m in cm)) else "MISSING"
            print(f"compare[{label}]: {status} (product={pm}, candidate={cm})")
            symbol_failed = True
            continue
        pairs.append((label, pm[0], cm[0]))

    prod_sized_addrs = [s.addr for s in prod_sized]
    cand_sized_addrs = [s.addr for s in cand_sized]

    diff_failed = False
    for label, psym, csym in pairs:
        p_start, p_stop = prod_ranges[psym]
        c_start, c_stop = cand_ranges[csym]
        p_insns = disassemble_range(
            args.product_elf, p_start, p_stop, prod_sized_addrs, prod_sized, prod_ro
        )
        c_insns = disassemble_range(
            args.candidate_elf, c_start, c_stop, cand_sized_addrs, cand_sized, cand_ro
        )
        if p_insns == c_insns:
            print(
                f"compare[{label}]: IDENTICAL "
                f"(size={p_stop - p_start}B, insns={len(p_insns)}, "
                f"prod=0x{p_start:08x}, cand=0x{c_start:08x})"
            )
        else:
            diff_failed = True
            print(
                f"compare[{label}]: DIFF "
                f"(prod_size={p_stop - p_start}B insns={len(p_insns)} @0x{p_start:08x}, "
                f"cand_size={c_stop - c_start}B insns={len(c_insns)} @0x{c_start:08x})"
            )
            max_len = max(len(p_insns), len(c_insns))
            shown = 0
            for idx in range(max_len):
                pl = p_insns[idx] if idx < len(p_insns) else "<EOF>"
                cl = c_insns[idx] if idx < len(c_insns) else "<EOF>"
                if pl != cl:
                    print(f"  - prod[{idx}]: {pl}")
                    print(f"  + cand[{idx}]: {cl}")
                    shown += 1
                    if shown >= 20:
                        print("  ... (more diffs truncated)")
                        break

    if heap_failed or hook_failed or symbol_failed or diff_failed:
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
