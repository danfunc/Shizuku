"""Stage 2 aggregation: U-mode IPC traces -> function, location, label and uu-pp tables.

Usage (run in this directory; ELF is the ce41059 image, read-only):
  <venv>/bin/python aggregate_uu.py ELF

Inputs (raw/, copied from the trace_uu.py runs):
  {nested-pp,nested-up,nested-uu,depth1-pp}-{4,33}.raw    trace, steady round 1
  {same}-{4,33}.stores                                    "seq addr size value"
  counts.txt                                              COUNT lines of the runs

Outputs (this directory):
  per-function.tsv    (a) outermost function x trace
  per-location.tsv    (b) innermost file:line x inline chain x trace
  diff-uu-pp.tsv      (c) per location+chain: delta uu - pp, and the MPU-window part
  labels-uu-pp.tsv    (c) the same delta grouped into logical labels (LABELS below)
  calls.tsv           entry counts of real (non-inlined) functions per trace
  barriers.tsv        positions and enclosing code of every dsb/dmb/isb
  diff-summary.txt    totals and the window split

Checks (AssertionError on failure):
  1. every raw row's bytes equal the ELF bytes at that VMA
  2. instruction counts equal the COUNT lines (513/484, 632/602, 838/810, 479/452)
  3. every executed PC is attributed by addr2line -i
  4. each MPU store's instruction (seq-1) is a str/stm mnemonic; 12/5/0 stores
  5. sum over locations == total per trace (per-function, per-location)
  6. sum of label deltas == 325 (API4) / 326 (API33); window split sums to the total
"""

import collections
import os
import re
import subprocess
import sys

from elftools.elf.elffile import ELFFile

ELF = sys.argv[1]
HERE = os.path.dirname(os.path.abspath(__file__))
RAW = os.path.join(HERE, "raw")

TRACES = [
    ("pp4", "nested-pp", "4"), ("pp33", "nested-pp", "33"),
    ("up4", "nested-up", "4"), ("up33", "nested-up", "33"),
    ("uu4", "nested-uu", "4"), ("uu33", "nested-uu", "33"),
    ("d1pp4", "depth1-pp", "4"), ("d1pp33", "depth1-pp", "33"),
]
EXPECT = {"pp4": 513, "pp33": 484, "up4": 632, "up33": 602, "uu4": 838, "uu33": 810,
          "d1pp4": 479, "d1pp33": 452}
MPU_LO, MPU_HI = 0xE000ED90, 0xE000EDB0

# Logical labels: (path substring, first line, last line, label). First match wins.
LABELS = [
    ("armv8m/armv8m.hpp", 968, 984, "L1 ensure_object_window: fast-path/version test"),
    ("armv8m/armv8m.hpp", 780, 789, "L2 snapshot_object_window: seqlock copy"),
    ("armv8m/armv8m.hpp", 925, 941, "L3 region_program: MPU writes and shadow update"),
    ("armv8m/armv8m.hpp", 714, 719, "L4 canonical_region + region_matches (shadow compare)"),
    ("armv8m/armv8m.hpp", 944, 946, "L5 mpu_sync: dsb when dirty"),
    ("armv8m/armv8m.hpp", 996, 996, "L6 switch_caller_protection call"),
    ("armv8m/armv8m.hpp", 547, 547, "L7 shrink_stack_limit"),
    ("armv8m/armv8m.hpp", 480, 480, "L7 record_return_sp"),
    ("armv8m/armv8m.hpp", 456, 456, "L8 set_region_window"),
    ("armv8m_resume.hpp", 9, 49, "L9 resume: grant/stack window + in-place ceiling check"),
    ("templates/kernel_object.hpp", 484, 502, "L10 return_region: seqlock read of 3 fields"),
    ("templates/kernel_object.hpp", 474, 482, "L11 return_region_is_closed"),
    ("templates/kernel_object.hpp", 218, 218, "L12 row_load: atomic load"),
    ("templates/thread.hpp", 290, 290, "L13 identity_object"),
    ("native_call.hpp", 240, 290, "L14 return/pop path: caller privilege and close test"),
]

# Real (non-inlined) functions whose entry counts we report (substring of the nm name).
CALL_PARTS = {
    "ensure_object_window": "armv8m<8u, 4u>::ensure_object_window(",
    "snapshot_object_window": "armv8m<8u, 4u>::snapshot_object_window(",
    "region_program": "armv8m<8u, 4u>::region_program(",
    "return_region": "kernel_object<shizuku::templates::kernel<",
    "prepare_resume": "armv8m_prepare_resume<",
    "shrink_stack_limit": "armv8m<8u, 4u>::shrink_stack_limit(",
    "mpu_sync": "armv8m<8u, 4u>::mpu_sync(",
}


def read_raw(path):
    rows = []
    with open(path) as f:
        for line in f:
            addr, code, text = line.rstrip("\n").split("\t", 2)
            rows.append((int(addr, 16), code, text))
    return rows


def read_stores(path):
    out = []
    with open(path) as f:
        for line in f:
            seq, addr, size, _value = line.split("\t")
            out.append((int(seq), int(addr, 16), int(size)))
    return out


# 2. counts from the COUNT lines (round 1 = steady state)
counts_log = {}
for line in open(os.path.join(RAW, "counts.txt")):
    m = re.match(r"COUNT (\S+) (\S+) api (\d+) round (\d+) insns (\d+)", line)
    if m and m.group(4) == "1":
        counts_log[(m.group(1), m.group(2), m.group(3))] = int(m.group(5))
kind_of = {"nested-pp": ("nested", "pp"), "nested-up": ("nested", "up"),
           "nested-uu": ("nested", "uu"), "depth1-pp": ("depth1", "pp")}
for name, kind, api in TRACES:
    shape, k = kind_of[kind]
    assert counts_log[(shape, k, api)] == EXPECT[name], (name, counts_log[(shape, k, api)])

# 1. bytes vs ELF
segments = []
with open(ELF, "rb") as f:
    for seg in ELFFile(f).iter_segments():
        if seg["p_type"] == "PT_LOAD" and seg["p_filesz"]:
            segments.append((seg["p_vaddr"], seg.data()))


def elf_bytes(addr, n):
    for base, data in segments:
        if base <= addr and addr + n <= base + len(data):
            off = addr - base
            return data[off:off + n]
    raise AssertionError(f"address {addr:08x} not in any PT_LOAD")


rows_of, stores_of = {}, {}
for name, kind, api in TRACES:
    rows = read_raw(os.path.join(RAW, f"{kind}-{api}.raw"))
    assert len(rows) == EXPECT[name], (name, len(rows))
    bad = [(hex(a), c) for a, c, _ in rows if elf_bytes(a, len(c) // 2).hex() != c]
    assert not bad, (name, bad[:5])
    rows_of[name] = rows
    stores_of[name] = read_stores(os.path.join(RAW, f"{kind}-{api}.stores"))

# 3. addr2line -i attribution (innermost frame first)
pcs = sorted({a for rows in rows_of.values() for a, _, _ in rows})
out = subprocess.check_output(
    ["arm-none-eabi-addr2line", "-a", "-f", "-C", "-i", "-e", ELF],
    input="\n".join(f"{a:#x}" for a in pcs), text=True)


def short(loc):
    loc = loc.split(" (discriminator")[0]
    return re.sub(r"^.*/(?=(?:arch|source|internal_headers|modules|firmware|shizuku)/)", "", loc)


frames_of = {}
for chunk in re.split(r"^0x", out, flags=re.M)[1:]:
    lines = chunk.splitlines()
    pc = int(lines[0], 16)
    frames_of[pc] = [(fn, short(loc)) for fn, loc in zip(lines[1::2], lines[2::2])]
missing = [hex(p) for p in pcs if p not in frames_of]
assert not missing, missing[:5]

# 4. MPU window per trace: [first, last] instruction index that stores to an MPU register
window_of, mpu_n = {}, {}
for name, _, _ in TRACES:
    rows = rows_of[name]
    idx = []
    for seq, addr, _size in stores_of[name]:
        if MPU_LO <= addr < MPU_HI:
            i = seq - 1
            mn = rows[i][2].split()[0]
            assert mn.startswith("str") or mn.startswith("stm"), (name, i, rows[i][2])
            idx.append(i)
    window_of[name] = (min(idx), max(idx)) if idx else None
    mpu_n[name] = len(idx)
assert mpu_n["uu4"] == 12 and mpu_n["uu33"] == 12 and mpu_n["up4"] == 5 and mpu_n["up33"] == 5
assert mpu_n["pp4"] == 0 and mpu_n["pp33"] == 0 and mpu_n["d1pp4"] == 0

# 5. nm entry addresses for the real functions
nm_addr = {}
for line in subprocess.check_output(["arm-none-eabi-nm", "-C", ELF], text=True).splitlines():
    parts = line.split(maxsplit=2)
    if len(parts) == 3:
        nm_addr.setdefault(parts[2], int(parts[0], 16))
entry_of = {}
for label, part in CALL_PARTS.items():
    entry_of[label] = {v for n, v in nm_addr.items() if part in n}

func_tab = collections.defaultdict(collections.Counter)
func_src = {}
loc_tab = collections.defaultdict(collections.Counter)
loc_meta = {}
in_win = collections.defaultdict(collections.Counter)
call_tab = {label: collections.Counter() for label in CALL_PARTS}
barrier_rows = []
for name, _, _ in TRACES:
    win = window_of[name]
    for i, (a, code, text) in enumerate(rows_of[name]):
        frames = frames_of[a]
        outer_fn, outer_loc = frames[-1]
        func_tab[outer_fn][name] += 1
        func_src.setdefault(outer_fn, outer_loc.rsplit(":", 1)[0])
        inner_fn, inner_loc = frames[0]
        chain = " < ".join(f"{fn}@{l}" for fn, l in frames[1:]) or "-"
        key = (inner_loc, inner_fn, chain)
        loc_tab[key][name] += 1
        loc_meta[key] = chain
        if win and win[0] <= i <= win[1]:
            in_win[key][name] += 1
        for label, addrs in entry_of.items():
            if a in addrs:
                call_tab[label][name] += 1
        if text.split()[0] in ("dsb", "dmb", "isb"):
            barrier_rows.append((name, i, text.split()[0], outer_fn, inner_loc))

# (a)
with open(os.path.join(HERE, "per-function.tsv"), "w") as f:
    f.write("function\tsource\t" + "\t".join(n for n, _, _ in TRACES) + "\n")
    for fn, c in sorted(func_tab.items(), key=lambda kv: -kv[1]["uu4"]):
        f.write(f"{fn}\t{func_src[fn]}\t" + "\t".join(str(c[n]) for n, _, _ in TRACES) + "\n")
for name, _, _ in TRACES:
    assert sum(c[name] for c in func_tab.values()) == EXPECT[name]

# (b)
with open(os.path.join(HERE, "per-location.tsv"), "w") as f:
    f.write("location\tfunction\tinline_chain\t" + "\t".join(n for n, _, _ in TRACES) + "\n")
    for key, c in sorted(loc_tab.items(), key=lambda kv: -kv[1]["uu4"]):
        f.write(f"{key[0]}\t{key[1]}\t{key[2]}\t" + "\t".join(str(c[n]) for n, _, _ in TRACES) + "\n")
for name, _, _ in TRACES:
    assert sum(c[name] for c in loc_tab.values()) == EXPECT[name]


def label_for(loc):
    path, _, ln = loc.rpartition(":")
    ln = int(ln) if ln.isdigit() else -1
    for sub, lo, hi, label in LABELS:
        if sub in path and lo <= ln <= hi:
            return label
    return "other"


# (c) uu - pp per location+chain, with the MPU-window part
tot = collections.Counter()
diff_rows = []
label_tab = collections.defaultdict(collections.Counter)
for key in loc_tab:
    c, w = loc_tab[key], in_win[key]
    d4 = c["uu4"] - c["pp4"]
    d33 = c["uu33"] - c["pp33"]
    w4 = w["uu4"] - w["pp4"]
    w33 = w["uu33"] - w["pp33"]
    tot.update({"d4": d4, "d33": d33, "w4": w4, "w33": w33})
    lab = label_for(key[0])
    label_tab[lab].update({"d4": d4, "d33": d33, "w4": w4, "w33": w33})
    if d4 or d33:
        diff_rows.append((key, d4, d33, w4, w33, lab))
with open(os.path.join(HERE, "diff-uu-pp.tsv"), "w") as f:
    f.write("location\tfunction\tinline_chain\tlabel\tdelta4\tdelta33\tdelta4_in_window\tdelta33_in_window\n")
    for key, d4, d33, w4, w33, lab in sorted(diff_rows, key=lambda r: -(abs(r[1]) + abs(r[2]))):
        f.write(f"{key[0]}\t{key[1]}\t{key[2]}\t{lab}\t{d4}\t{d33}\t{w4}\t{w33}\n")

# 6. label totals and exact sums
assert tot["d4"] == EXPECT["uu4"] - EXPECT["pp4"] == 325, tot
assert tot["d33"] == EXPECT["uu33"] - EXPECT["pp33"] == 326, tot
assert sum(v["d4"] for v in label_tab.values()) == 325
assert sum(v["d33"] for v in label_tab.values()) == 326
assert sum(v["w4"] + 0 for v in label_tab.values()) == tot["w4"]
with open(os.path.join(HERE, "labels-uu-pp.tsv"), "w") as f:
    f.write("label\tdelta4\tdelta33\tdelta4_in_window\tdelta33_in_window\tdelta4_outside\tdelta33_outside\n")
    for lab, v in sorted(label_tab.items(), key=lambda kv: -(abs(kv[1]["d4"]) + abs(kv[1]["d33"]))):
        f.write(f"{lab}\t{v['d4']}\t{v['d33']}\t{v['w4']}\t{v['w33']}\t{v['d4'] - v['w4']}\t{v['d33'] - v['w33']}\n")

with open(os.path.join(HERE, "calls.tsv"), "w") as f:
    f.write("function\t" + "\t".join(n for n, _, _ in TRACES) + "\n")
    for label in CALL_PARTS:
        f.write(f"{label}\t" + "\t".join(str(call_tab[label][n]) for n, _, _ in TRACES) + "\n")

with open(os.path.join(HERE, "barriers.tsv"), "w") as f:
    f.write("trace\tindex\tmnemonic\touter_function\tinnermost_location\n")
    for name, i, mn, fn, loc in barrier_rows:
        f.write(f"{name}\t{i}\t{mn}\t{fn}\t{loc}\n")

lines = [
    f"api4 : uu={EXPECT['uu4']} pp={EXPECT['pp4']} delta={tot['d4']}",
    f"       inside MPU window: uu={sum(in_win[k]['uu4'] for k in in_win)} pp=0 delta={tot['w4']}",
    f"       outside MPU window delta={tot['d4'] - tot['w4']}",
    f"api33: uu={EXPECT['uu33']} pp={EXPECT['pp33']} delta={tot['d33']}",
    f"       inside MPU window: uu={sum(in_win[k]['uu33'] for k in in_win)} pp=0 delta={tot['w33']}",
    f"       outside MPU window delta={tot['d33'] - tot['w33']}",
    "MPU window = [first, last] instruction index of an MPU-register store: "
    + " ".join(f"{n}={window_of[n]}" for n in ("uu4", "uu33", "up4", "up33")),
]
with open(os.path.join(HERE, "diff-summary.txt"), "w") as f:
    f.write("\n".join(lines) + "\n")
print("\n".join(lines))
print("OK: bytes match ELF; counts", {n: EXPECT[n] for n, _, _ in TRACES})
