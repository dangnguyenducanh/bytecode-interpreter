#!/usr/bin/env python3
"""Time fib(22) on the reference interpreter (5 runs) and record it with the load average.

Writes results/ref_sanity.txt. This is only a sanity number for the oracle (SPEC step 1), not a benchmark.
"""

import os
import statistics
import subprocess
import sys
import time

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from impls import ROOT, command  # noqa: E402


def main():
    prog = os.path.join(ROOT, "bench", "sanity", "fib22.tarn")
    argv, env, _ = command("ref", prog)
    times, load0 = [], os.getloadavg()
    for _ in range(5):
        t = time.perf_counter()
        p = subprocess.run(argv, env=env, capture_output=True)
        times.append(time.perf_counter() - t)
        assert p.stdout == b"17711\n", p.stdout
    load1 = os.getloadavg()
    line = "ref fib(22) = 17711: median %.2f s, min %.2f s, max %.2f s over 5 runs; load average before %.1f, after %.1f; python %s" % (
        statistics.median(times), min(times), max(times), load0[0], load1[0], sys.version.split()[0])
    print(line)
    with open(os.path.join(ROOT, "results", "ref_sanity.txt"), "w") as f:
        f.write(line + "\n")


if __name__ == "__main__":
    main()
