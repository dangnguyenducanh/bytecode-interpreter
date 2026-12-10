#!/usr/bin/env python3
"""Two extra experiments of SPEC 9.4, written to results/.

  tools/extras.py [CORE]     # default core 4

  results/gc_bintrees.txt   `tarn --stats` on bintrees at full size: collections, bytes freed, GC milliseconds, peak heap, wall time
  results/stress_cost.txt   wall time of the whole golden suite on `tarn` and on `tarn --gc-stress` (collection before every allocation)
Both use the final release build. The suite is run on one worker pinned to CORE, the load average is written next to the numbers.
"""
import os
import subprocess
import sys
import time

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from impls import ROOT  # noqa: E402

CORE = sys.argv[1] if len(sys.argv) > 1 else "4"


def load():
    return open("/proc/loadavg").read().split()[0]


def main():
    prog = os.path.join(ROOT, "build", "bench", "full", "tarn_bintrees.tarn")
    if not os.path.exists(prog):
        sys.exit("run tools/bench.py once (it generates build/bench/full/)")
    tarn = os.path.join(ROOT, "build/release/tarn")
    l0 = load()
    t = time.perf_counter()
    p = subprocess.run(["taskset", "-c", CORE, tarn, "--stats", prog], capture_output=True, text=True)
    wall = time.perf_counter() - t
    with open(os.path.join(ROOT, "results", "gc_bintrees.txt"), "w") as f:
        f.write("# bintrees, size full, build/release/tarn --stats (all optimizations on); wall %.2f s; load average before %s, after %s\n"
                % (wall, l0, load()))
        f.write(p.stderr)
    env = dict(os.environ, PYTHONNOUSERSITE="1")
    times = {"tarn": [], "tarn-stress": []}
    reps = 10
    for _ in range(reps):  # interleaved
        for impl in ("tarn", "tarn-stress"):
            t = time.perf_counter()
            r = subprocess.run(["taskset", "-c", CORE, sys.executable, os.path.join(ROOT, "tools", "run_golden.py"), impl, "--jobs", "1"],
                               capture_output=True, text=True, env=env)
            times[impl].append(time.perf_counter() - t)
            assert "284/284" in r.stdout or "passed" in r.stdout, r.stdout
    prof = os.path.join(ROOT, "build", "bench", "profile", "tarn_bintrees.tarn")
    one = {"tarn": [], "tarn-stress": []}
    if os.path.exists(prof):
        for _ in range(5):
            for impl, extra in (("tarn", []), ("tarn-stress", ["--gc-stress"])):
                t = time.perf_counter()
                subprocess.run(["taskset", "-c", CORE, tarn] + extra + [prof], capture_output=True)
                one[impl].append(time.perf_counter() - t)
    med = lambda xs: sorted(xs)[len(xs) // 2]  # noqa: E731
    with open(os.path.join(ROOT, "results", "stress_cost.txt"), "w") as f:
        f.write("# cost of --gc-stress (collection before every allocation), build/release/tarn, core %s, interleaved runs; load average before %s, after %s\n"
                % (CORE, l0, load()))
        f.write("golden suite (%d programs, one worker, %d runs each, includes the Python runner): tarn median %.2f s, tarn --gc-stress median %.2f s, slowdown %.2fx\n"
                % (284, reps, med(times["tarn"]), med(times["tarn-stress"]), med(times["tarn-stress"]) / med(times["tarn"])))
        if one["tarn"]:
            f.write("bintrees at the tiny profile size (max depth 10), 5 runs each: tarn median %.3f s, tarn --gc-stress median %.3f s, slowdown %.1fx\n"
                    % (med(one["tarn"]), med(one["tarn-stress"]), med(one["tarn-stress"]) / med(one["tarn"])))
    print(open(os.path.join(ROOT, "results", "stress_cost.txt")).read())


if __name__ == "__main__":
    main()
