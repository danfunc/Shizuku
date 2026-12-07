"""A (facts): aggregate the recorded P->P traces per function and check them.

Inputs: ce41059.elf and the after-depth1-{4,33}.raw traces (format written by
trace.py: "addr<TAB>hex<TAB>mnemonic op"; stores: "seq<TAB>addr<TAB>size<TAB>value").
Checks (all fail with AssertionError):
  1. every raw instruction's bytes equal the ELF bytes at that VMA (raw matches ELF)
  2. raw instruction count equals the TRACE count in after-depth1.log (479 / 452)
  3. every executed PC is attributed to a function by addr2line
Outputs: a per-function TSV and a summary printed to stdout.

Usage: aggregate_p2p.py ELF RAW4 RAW33 LOG OUT_TSV
Run with a python that has pyelftools (no unicorn needed).
"""

import collections
import re
import subprocess
import sys

from elftools.elf.elffile import ELFFile

elf_path, raw4, raw33, log_path, out_tsv = sys.argv[1:6]
EXPECT = {"4": 479, "33": 452}  # cut1 P->P values (after-depth1.log)


def read_raw(path):
    rows = []
    with open(path) as f:
        for line in f:
            addr, code, text = line.rstrip("\n").split("\t", 2)
            rows.append((int(addr, 16), code, text))
    return rows


def read_log_counts(path):
    counts = {}
    for line in open(path):
        m = re.match(r"TRACE depth1 (\d+) (\d+) ", line)
        if m:
            counts[m.group(1)] = int(m.group(2))
    return counts


def read_stores(path):
    out = []
    with open(path) as f:
        for line in f:
            seq, addr, size, value = line.split("\t")
            out.append((int(seq), int(addr, 16), int(size)))
    return out


# 1. ELF bytes by VMA (same mapping trace.py uses: p_vaddr + seg.data()).
segments = []
with open(elf_path, "rb") as f:
    for seg in ELFFile(f).iter_segments():
        if seg["p_type"] == "PT_LOAD" and seg["p_filesz"]:
            segments.append((seg["p_vaddr"], seg.data()))


def elf_bytes(addr, n):
    for base, data in segments:
        if base <= addr and addr + n <= base + len(data):
            off = addr - base
            return data[off : off + n]
    raise AssertionError(f"address {addr:08x} not in any PT_LOAD")


traces = {"4": read_raw(raw4), "33": read_raw(raw33)}
log_counts = read_log_counts(log_path)
for api, rows in traces.items():
    # 2. count
    assert len(rows) == EXPECT[api] == log_counts[api], (api, len(rows), EXPECT[api])
    # 1. bytes
    mismatch = [
        (hex(a), c, elf_bytes(a, len(c) // 2).hex())
        for a, c, _ in rows
        if elf_bytes(a, len(c) // 2).hex() != c
    ]
    assert not mismatch, mismatch[:5]

# 3. attribution (outermost real function, using -i like annotate.py)
pcs = sorted({a for rows in traces.values() for a, _, _ in rows})
out = subprocess.check_output(
    ["arm-none-eabi-addr2line", "-a", "-f", "-C", "-i", "-e", elf_path],
    input="\n".join(f"{a:#x}" for a in pcs),
    text=True,
)
owner = {}
for chunk in re.split(r"^0x", out, flags=re.M)[1:]:
    lines = chunk.splitlines()
    pc = int(lines[0], 16)
    frames = list(zip(lines[1::2], lines[2::2]))
    func, loc = frames[-1]  # outermost frame = real function containing the PC
    owner[pc] = (func, re.sub(r"^.*/(?=(?:arch|source|internal_headers|modules|firmware)/)", "", loc).split(" (discriminator")[0])
missing = [hex(p) for p in pcs if p not in owner]
assert not missing, missing[:5]

# function table
table = collections.defaultdict(lambda: {"4": 0, "33": 0, "loc": ""})
for api, rows in traces.items():
    for a, _, _ in rows:
        func, loc = owner[a]
        table[func][api] += 1
        table[func]["loc"] = table[func]["loc"] or loc.rsplit(":", 1)[0]

with open(out_tsv, "w") as f:
    f.write("function\tsource\tapi4\tapi33\n")
    for func, v in sorted(table.items(), key=lambda kv: -(kv[1]["4"] + kv[1]["33"])):
        f.write(f"{func}\t{v['loc']}\t{v['4']}\t{v['33']}\n")
tot4 = sum(v["4"] for v in table.values())
tot33 = sum(v["33"] for v in table.values())
assert (tot4, tot33) == (EXPECT["4"], EXPECT["33"]), (tot4, tot33)

# store / barrier summary
for api, rows in traces.items():
    stores = read_stores({"4": raw4, "33": raw33}[api].replace(".raw", ".stores"))
    mpu = [s for s in stores if 0xE000ED90 <= s[1] < 0xE000EDB0]
    ppb = [s for s in stores if s[1] >= 0x40000000]
    barriers = sum(1 for _, c, t in rows if t.split()[0] in ("dsb", "dmb", "isb"))
    svc = sum(1 for _, _, t in rows if t.startswith("svc"))
    print(f"api{api}: insns={len(rows)} stores_total={len(stores)} stores_ppb={len(ppb)} "
          f"mpu_stores(0xE000ED90..AF)={len(mpu)} dsb/dmb/isb={barriers} svc={svc}")
print(f"OK: bytes match ELF for all rows; totals api4={tot4} api33={tot33}")
