"""Stage 2 evidence for the reduction candidates (counts only; nothing is implemented here).

Usage: <venv>/bin/python candidates_evidence.py ELF
Reads raw/ (same inputs as aggregate_uu.py). Writes candidates-evidence.txt.

K1  redundant RBAR write: a region RBAR store whose value equals the value last
    written to that region in the same window (RNR tracked). Counts the
    instructions attributed to armv8m.hpp:931 (the RBAR store line of region_program)
    between that call's RNR store and its RLAR store, plus the whole span.
K2  canonical_region evaluated twice per region_program write: instructions at
    armv8m.hpp:714-715 whose inline chain runs through region_matches (first
    evaluation) and through region_program@936 (second evaluation).
K3  identity_object (thread.hpp:290): executions split by immediate caller.
K4  ensure_object_window entries: split by immediate caller.
"""

import collections
import os
import re
import subprocess
import sys

ELF = sys.argv[1]
HERE = os.path.dirname(os.path.abspath(__file__))
RAW = os.path.join(HERE, "raw")
TRACES = [("pp4", "nested-pp", "4"), ("pp33", "nested-pp", "33"),
          ("up4", "nested-up", "4"), ("up33", "nested-up", "33"),
          ("uu4", "nested-uu", "4"), ("uu33", "nested-uu", "33")]
MPU_LO, MPU_HI = 0xE000ED90, 0xE000EDB0
RNR, RBAR, RLAR = 0xE000ED98, 0xE000ED9C, 0xE000EDA0


def short(loc):
    loc = loc.split(" (discriminator")[0]
    return re.sub(r"^.*/(?=(?:arch|source|internal_headers|modules|firmware|shizuku)/)", "", loc)


rows_of, stores_of, pcs = {}, {}, set()
for name, kind, api in TRACES:
    rows = []
    for line in open(os.path.join(RAW, f"{kind}-{api}.raw")):
        a, code, text = line.rstrip("\n").split("\t", 2)
        rows.append((int(a, 16), text))
        pcs.add(int(a, 16))
    rows_of[name] = rows
    stores_of[name] = [(int(s), int(a, 16), int(v, 16))
                       for s, a, _z, v in (l.split("\t") for l in open(os.path.join(RAW, f"{kind}-{api}.stores")))]

out = subprocess.check_output(["arm-none-eabi-addr2line", "-a", "-f", "-C", "-i", "-e", ELF],
                              input="\n".join(f"{a:#x}" for a in sorted(pcs)), text=True)
frames_of = {}
for chunk in re.split(r"^0x", out, flags=re.M)[1:]:
    lines = chunk.splitlines()
    frames_of[int(lines[0], 16)] = [(fn, short(loc)) for fn, loc in zip(lines[1::2], lines[2::2])]

report = []


def say(s=""):
    report.append(s)
    print(s)


# K1
say("K1 redundant RBAR stores (region RBAR equal to the value last written in this window)")
for name in ("uu4", "uu33", "up4", "up33"):
    rows = rows_of[name]
    stores = [s for s in stores_of[name] if MPU_LO <= s[1] < MPU_HI]
    region, last_rbar, last_rnr_idx = None, {}, {}
    for seq, addr, val in stores:
        i = seq - 1
        if addr == RNR:
            region = val
            last_rnr_idx[region] = i
        elif addr == RBAR:
            if last_rbar.get(region) == val:
                # find the RLAR store of the same region after this RBAR
                rlar_i = next(s - 1 for s, a, _ in stores if a == RLAR and s - 1 > i)
                rnr_i = last_rnr_idx[region]
                span = range(rnr_i, rlar_i + 1)
                n931 = sum(1 for k in span if any(
                    fn_loc[1] == "arch/armv8m/armv8m.hpp:931" for fn_loc in [frames_of[rows[k][0]][0]]))
                say(f"  {name}: store insn {i} RBAR[region {region}]={val:#x} equal to last written; "
                    f"span {rnr_i}..{rlar_i} = {len(span)} insns, of which at armv8m.hpp:931 = {n931}")
            last_rbar[region] = val

# K2
say("K2 canonical_region evaluations in region_program (armv8m.hpp:714-715)")
for name, _, _ in TRACES:
    first = second = 0
    for a, _t in rows_of[name]:
        fr = frames_of[a]
        if fr[0][1].startswith("arch/armv8m/armv8m.hpp:71") and fr[0][1].rsplit(":", 1)[1] in ("714", "715"):
            chain = [l for _, l in fr]
            if any("armv8m.hpp:936" in l for l in chain):
                second += 1
            elif any("armv8m.hpp:718" in l for l in chain):
                first += 1
    say(f"  {name}: first evaluation (via region_matches) = {first}, second (via region_program@936) = {second}")

# K3 / K4: call-site locations (innermost frame of the element just outside the callee)
for label, fn_sub in (("K3 identity_object executions by call site", "identity_object"),
                      ("K4 ensure_object_window executions by call site", "ensure_object_window")):
    say(label)
    for name, _, _ in TRACES:
        cnt = collections.Counter()
        rows = rows_of[name]
        for i, (a, _t) in enumerate(rows):
            fr = frames_of[a]
            if fn_sub == "identity_object" and any(fn_sub in fn for fn, _ in fr):
                site = next((l for fn, l in fr if fn_sub not in fn), "-")
                cnt[site] += 1
            elif fn_sub == "ensure_object_window" and fr[0][0].find(fn_sub) >= 0 \
                    and fr[0][1].rsplit(":", 1)[1] == "968" and i > 0:
                cnt[short(frames_of[rows[i - 1][0]][0][1])] += 1  # previous insn = bl at call site
        if cnt:
            say(f"  {name}: " + "; ".join(f"{k} x{v}" for k, v in cnt.most_common()))

with open(os.path.join(HERE, "candidates-evidence.txt"), "w") as f:
    f.write("\n".join(report) + "\n")
