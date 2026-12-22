"""Aggregate replay traces into markdown tables by category and by function.

Usage: python report.py ELF PREFIX
Reads PREFIX-{pp,up,uu}-{4,33}.raw as written by replay.py and maps each address
to its DWARF inline chain with arm-none-eabi-addr2line (IPC_TRACE_ADDR2LINE).
"""

import collections
import os
import re
import subprocess
import sys

KINDS = ("pp", "up", "uu")
APIS = (4, 33)

DESCRIPTOR = "descriptor read"
RETURN_REGION = "return_region (seqlock + refresh)"
OBJECT_WINDOW = "object window"
GRANT_STACK = "grant + stack window + DSB"
USER_SIDE = "user side (worker, stubs)"
KERNEL = "kernel entry / checks / ledger / resume"
OTHER = "other (unknown function)"
CATEGORIES = (DESCRIPTOR, RETURN_REGION, OBJECT_WINDOW, GRANT_STACK, USER_SIDE, KERNEL, OTHER)

# First match wins; each set is searched in the whole inline chain.
RULES = (
    (DESCRIPTOR, {"snapshot_descriptor", "resolve_method_descriptor", "copy_descriptor"}),
    (RETURN_REGION, {"return_region", "armv8m_refresh_resume_grant"}),
    (OBJECT_WINDOW, {"ensure_object_window", "switch_caller_protection"}),
    (GRANT_STACK, {"apply_grant_window", "apply_stack_window", "mpu_sync"}),
)
USER_FUNCTIONS = {
    "u_cost_parent_worker",
    "u_cost_child_worker",
    "shizuku_armv8m_call_entry",
    "shizuku_armv8m_return_stub",
}
KERNEL_FUNCTIONS = {
    "shizuku_armv8m_svc_handler",
    "SVC_Handler",
    "call_descriptor",
    "call_method",
    "exit_method",
    "generic",
}


def short_name(function):
    """'a::b<x::y>::f(int) const [clone .x]' -> 'f'."""
    name = re.sub(r" \[clone [^\]]*\]", "", function)
    previous = None
    while previous != name:
        previous = name
        name = re.sub(r"<[^<>]*>|\([^()]*\)", "", name)
    name = re.sub(r"\s+const$", "", name.strip())
    name = name.split("::")[-1].strip()
    return name.split()[-1] if name else function


def classify(chain):
    """chain: function names, innermost first. Never drops an instruction."""
    names = [short_name(f) for f in chain]
    for category, functions in RULES:
        if functions.intersection(names):
            return category
    if names and names[-1] in USER_FUNCTIONS or "u_cost_parent_worker" in names:
        return USER_SIDE
    if KERNEL_FUNCTIONS.intersection(names):
        return KERNEL
    return OTHER


def read_trace(path):
    """Returns [(address, instruction text)]."""
    rows = []
    with open(path) as trace:
        for line in trace.read().splitlines():
            address, _, text = line.split("\t", 2)
            rows.append((int(address, 16), text))
    return rows


def symbolize(elf, addresses):
    """Returns {address: [function, ...]} with the innermost inline frame first."""
    tool = os.environ.get("IPC_TRACE_ADDR2LINE", "arm-none-eabi-addr2line")
    output = subprocess.run(
        [tool, "-a", "-f", "-C", "-i", "-e", elf],
        input="".join(f"0x{a:x}\n" for a in addresses),
        text=True, capture_output=True, check=True,
    ).stdout
    records = re.split(r"(?m)^(0x[0-9a-f]+)\n", output)
    return {int(a, 16): body.splitlines()[0::2] for a, body in zip(records[1::2], records[2::2])}


def aggregate(rows, chains):
    """Splits at the second svc (the callee's exit) into CALL and EXIT."""
    categories = collections.Counter()  # (category, "CALL"|"EXIT") -> count
    functions = collections.Counter()  # (innermost function, category) -> count
    svcs = 0
    for address, text in rows:
        if text.split()[0] == "svc":
            svcs += 1
        chain = chains.get(address) or ["??"]
        category = classify(chain)
        categories[category, "EXIT" if svcs >= 2 else "CALL"] += 1
        functions[short_name(chain[0]), category] += 1
    return categories, functions


def render(results):
    """results: {(kind, api): (categories, functions, total)}."""
    columns = [key for key in ((k, a) for a in (33, 4) for k in KINDS) if key in results]
    header = "| " + " | ".join(f"{k} API {a}" for k, a in columns) + " |"
    rule = "|---" * (len(columns) + 1) + "|"
    out = ["### instructions by category (CALL / EXIT)", "", "| category " + header, rule]
    for category in CATEGORIES:
        cells = [f"{results[c][0][category, 'CALL']} / {results[c][0][category, 'EXIT']}" for c in columns]
        out.append(f"| {category} | " + " | ".join(cells) + " |")
    out.append("| **total (round trip)** | " + " | ".join(f"**{results[c][2]}**" for c in columns) + " |")
    out += ["", "### instructions by innermost function (round trip)", "",
            "| function | category " + header, rule + "---|"]
    keys = set()
    for c in columns:
        keys.update(results[c][1])
    for key in sorted(keys, key=lambda k: (CATEGORIES.index(k[1]), -sum(results[c][1][k] for c in columns), k[0])):
        out.append(f"| {key[0]} | {key[1]} | " + " | ".join(str(results[c][1][key]) for c in columns) + " |")
    return "\n".join(out) + "\n"


def report(elf, prefix):
    traces = {(k, a): read_trace(f"{prefix}-{k}-{a}.raw") for k in KINDS for a in APIS}
    chains = symbolize(elf, sorted({address for rows in traces.values() for address, _ in rows}))
    results = {}
    for key, rows in traces.items():
        categories, functions = aggregate(rows, chains)
        assert sum(categories.values()) == len(rows) == sum(functions.values()), key
        results[key] = (categories, functions, len(rows))
    return render(results)


if __name__ == "__main__":
    if len(sys.argv) != 3:
        sys.exit(__doc__)
    sys.stdout.write(report(sys.argv[1], sys.argv[2]))
