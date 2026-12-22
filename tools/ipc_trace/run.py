"""One ELF in, the six-route instruction tables out.

Usage: python run.py ELF [--python PY] [--out DIR]
PY (or $IPC_TRACE_PYTHON) is an interpreter with unicorn, capstone and
pyelftools. Traces and report.md are written to DIR (default: a temp dir).
"""

import argparse
import os
import pathlib
import subprocess
import sys
import tempfile

import report

TIMEOUT_SECONDS = 60


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("elf")
    parser.add_argument("--python", default=os.environ.get("IPC_TRACE_PYTHON", sys.executable))
    parser.add_argument("--out")
    args = parser.parse_args()
    out = pathlib.Path(args.out or tempfile.mkdtemp(prefix="ipc-trace-"))
    out.mkdir(parents=True, exist_ok=True)
    replay = str(pathlib.Path(__file__).with_name("replay.py"))
    jobs = {k: subprocess.Popen([args.python, "-I", replay, args.elf, str(out / f"trace-{k}"), k])
            for k in report.KINDS}
    failed = []
    try:
        for kind, job in jobs.items():
            if job.wait(timeout=TIMEOUT_SECONDS) != 0:
                failed.append(f"{kind}: exit {job.returncode}, see {out / f'trace-{kind}.log'}")
    finally:
        for job in jobs.values():
            if job.poll() is None:
                job.kill()
    if failed:
        sys.exit("replay failed: " + "; ".join(failed))
    text = report.report(args.elf, str(out / "trace"))
    (out / "report.md").write_text(text)
    sys.stdout.write(text)
    print(f"written: {out / 'report.md'}", file=sys.stderr)


if __name__ == "__main__":
    main()
