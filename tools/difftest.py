#!/usr/bin/env python3
"""Differential test: run the same generated programs on two implementations.

  tools/difftest.py --n 1000 ref ref            smoke: the oracle against itself
  tools/difftest.py --n 1000 ref tarn           first C comparison
  tools/difftest.py --n 20000 --start 1000 ref tarn --log results/difftest.txt

Program number S comes from `gen_prog.generate(S)`, so every run is reproducible
from (start, n). stdout, stderr and exit code must be identical. A program on
which an implementation times out is counted separately and skipped (never
counted as agreement). Mismatching programs are saved in logs/difftest_fail/
with both outputs, so they can be reduced and turned into golden tests.
"""

import argparse
import datetime
import os
import subprocess
import sys
import tempfile
from concurrent.futures import ThreadPoolExecutor

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from impls import ROOT, IMPLS, command  # noqa: E402
from gen_prog import generate  # noqa: E402

FAIL_DIR = os.path.join(ROOT, "logs", "difftest_fail")


def run(impl, path):
    argv, env, timeout = command(impl, path)
    # A program the slower implementation needs more than the normal limit for (seed 5783 prints 65 MB and
    # takes the Python oracle 21 s) is run once more with a 6x limit before it counts as a timeout.
    for limit in (timeout, timeout * 6):
        try:
            p = subprocess.run(argv, env=env, capture_output=True, timeout=limit, stdin=subprocess.DEVNULL)
        except subprocess.TimeoutExpired:
            continue
        return p.returncode, p.stdout, p.stderr
    return None


def one(seed, a, b, tmp):
    text = generate(seed)[0]
    path = os.path.join(tmp, "p%d.tarn" % seed)
    with open(path, "w", encoding="latin-1") as f:
        f.write(text)
    ra, rb = run(a, path), run(b, path)
    os.remove(path)
    if ra is None or rb is None:
        return seed, "timeout", text, ra, rb
    if ra == rb:
        return seed, "same", text, ra, rb
    return seed, "diff", text, ra, rb


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("impl_a", choices=sorted(IMPLS))
    ap.add_argument("impl_b", choices=sorted(IMPLS))
    ap.add_argument("--n", type=int, default=1000)
    ap.add_argument("--start", type=int, default=0)
    ap.add_argument("--jobs", type=int, default=2)
    ap.add_argument("--log", help="append a one-line summary to this file")
    args = ap.parse_args()
    os.makedirs(FAIL_DIR, exist_ok=True)
    stats = {"same": 0, "diff": 0, "timeout": 0}
    codes = {0: 0, 65: 0, 70: 0}
    with tempfile.TemporaryDirectory(dir=os.path.join(ROOT, "logs") if os.path.isdir(os.path.join(ROOT, "logs")) else None) as tmp:
        with ThreadPoolExecutor(max_workers=args.jobs) as ex:
            futs = ex.map(lambda s: one(s, args.impl_a, args.impl_b, tmp), range(args.start, args.start + args.n))
            for seed, kind, text, ra, rb in futs:
                stats[kind] += 1
                if kind == "timeout":
                    # which side timed out matters: ref slow is a generator problem, tarn slow is a VM bug
                    print("TIMEOUT seed %d (%s: %s, %s: %s)" % (seed, args.impl_a, "timeout" if ra is None else "ok",
                                                               args.impl_b, "timeout" if rb is None else "ok"))
                if kind == "same":
                    codes[ra[0]] = codes.get(ra[0], 0) + 1
                elif kind == "diff":
                    base = os.path.join(FAIL_DIR, "seed%d" % seed)
                    with open(base + ".tarn", "w", encoding="latin-1") as f:
                        f.write(text)
                    for tag, r in (("a", ra), ("b", rb)):
                        with open("%s.%s.txt" % (base, tag), "wb") as f:
                            f.write(b"exit %d\n--- stdout\n" % r[0] + r[1] + b"--- stderr\n" + r[2])
                    print("MISMATCH seed %d (saved %s.tarn)" % (seed, os.path.relpath(base, ROOT)))
    line = "%s %s vs %s seeds %d..%d: %d identical (exit 0: %d, 65: %d, 70: %d), %d mismatches, %d timeouts" % (
        datetime.date.today(), args.impl_a, args.impl_b, args.start, args.start + args.n - 1,
        stats["same"], codes.get(0, 0), codes.get(65, 0), codes.get(70, 0), stats["diff"], stats["timeout"])
    print(line)
    if args.log:
        with open(args.log, "a") as f:
            f.write(line + "\n")
    return 1 if stats["diff"] else 0


if __name__ == "__main__":
    sys.exit(main())
