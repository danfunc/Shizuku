"""B (estimate): static U-only candidates inside the MPU-switch functions.

Method (estimate, not a measurement):
  - the instructions of each function come from `arm-none-eabi-objdump -d` of ce41059.elf
  - an instruction is "P-executed" if the recorded P->P trace (after-depth1-{4,33}.raw)
    executed that PC
  - the remaining instructions are "not executed in P->P". They contain the U-only blocks
    (U->U adds them) plus blocks that are simply not taken in P->P. The count is therefore an
    UPPER BOUND for the U->U extra path, not the executed count.
  - file:line comes from arm-none-eabi-addr2line -i (outermost frame), like annotate.py.

Usage: static_u_paths.py DIS ELF RAW4 RAW33 OUT_TSV
DIS is `arm-none-eabi-objdump -d -C --no-show-raw-insn ELF`.
"""

import collections
import re
import subprocess
import sys

dis_path, elf, raw4, raw33, out_tsv = sys.argv[1:6]
FUNCS = [
    "shizuku::armv8m_svc_detail::call_method(",
    "shizuku::armv8m_svc_detail::call_descriptor(",
    "shizuku::armv8m_svc_detail::exit_method(",
    "shizuku::archs::armv8m<8u, 4u>::ensure_object_window(",
    "void shizuku::armv8m_refresh_resume_grant<",
]

# symbol table from the disassembly headers
headers = []
insns = {}  # pc -> text
cur = None
for line in open(dis_path):
    m = re.match(r"^([0-9a-f]+) <(.*)>:$", line)
    if m:
        headers.append((int(m.group(1), 16), m.group(2)))
        continue
    m = re.match(r"^\s*([0-9a-f]+):\t(.*)$", line)
    if m and headers:
        insns[int(m.group(1), 16)] = m.group(2).strip()
headers.sort()
starts = [h[0] for h in headers]


def func_range(prefix):
    for i, (a, name) in enumerate(headers):
        if name.startswith(prefix):
            end = starts[i + 1] if i + 1 < len(starts) else a
            return name, a, end
    raise SystemExit(f"symbol not found: {prefix}")


def executed(path):
    pcs = set()
    with open(path) as f:
        for line in f:
            pcs.add(int(line.split("\t", 1)[0], 16))
    return pcs


ex4, ex33 = executed(raw4), executed(raw33)
ex_any = ex4 | ex33

rows = []
for prefix in FUNCS:
    name, lo, hi = func_range(prefix)
    body = sorted(pc for pc in insns if lo <= pc < hi)
    not_p = [pc for pc in body if pc not in ex_any]
    rows.append((name, lo, hi, body, not_p))

# outermost source location for the non-P instructions
allpc = [pc for _, _, _, _, np in rows for pc in np]
out = subprocess.check_output(
    ["arm-none-eabi-addr2line", "-a", "-f", "-C", "-i", "-e", elf],
    input="\n".join(f"{a:#x}" for a in allpc), text=True)
loc = {}
for chunk in re.split(r"^0x", out, flags=re.M)[1:]:
    lines = chunk.splitlines()
    frames = list(zip(lines[1::2], lines[2::2]))
    # innermost frame = the source line that holds the instruction (inlined bodies)
    loc[int(lines[0], 16)] = re.sub(
        r"^.*/(?=(?:arch|source|internal_headers|modules|firmware)/)", "",
        frames[0][1]).split(" (discriminator")[0]

groups = collections.Counter()
for name, lo, hi, body, not_p in rows:
    for pc in not_p:
        groups[(name.split("(")[0][:60], loc.get(pc, "?"))] += 1

with open(out_tsv, "w") as f:
    f.write("function\tsource_line\tstatic_insns_not_executed_in_PP\n")
    for (fn, src), n in groups.most_common():
        f.write(f"{fn}\t{src}\t{n}\n")
    for name, lo, hi, body, not_p in rows:
        f.write(f"# {name[:70]} @ {lo:#x}..{hi:#x}: static={len(body)} "
                f"executed_api4={sum(pc in ex4 for pc in body)} "
                f"executed_api33={sum(pc in ex33 for pc in body)} not_executed={len(not_p)}\n")
for name, lo, hi, body, not_p in rows:
    print(f"{name[:60]:60s} {lo:#x}..{hi:#x} static={len(body):4d} "
          f"P4={sum(pc in ex4 for pc in body):4d} P33={sum(pc in ex33 for pc in body):4d} "
          f"not_in_P={len(not_p):4d}")
