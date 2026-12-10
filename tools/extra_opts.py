#!/usr/bin/env python3
"""Before/after series for PERF_LOG entries 4-6 (the optimizations beyond the three toggles).

  tools/extra_opts.py            # builds each commit and runs the series, writes results/extra_opts.csv

Each stage is a commit of this repository, built with all three toggles on (the final VM) into build/extra/NAME/tarn
from `git archive`, so the numbers can be reproduced from the history alone:
  before  = the commit of the inline-cache entry (PERF_LOG entry 3)
  +fmod   = entry 4, +fmt = entry 5, +hash = entry 6
Runs tools/bench.py (pinned, interleaved, 7 runs, load recorded) on the benchmarks the entries are about plus `fib`
as a control.
"""
import os
import subprocess
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from bench import ENV  # noqa: E402
from impls import ROOT  # noqa: E402

STAGES = [("before", "a6d96db"), ("fmod", "515935a"), ("fmt", "ff942db"), ("hash", "93040a5")]
FLAGS = ["-std=gnu11", "-O2", "-DNDEBUG", "-DTARN_COMPUTED_GOTO=1", "-DTARN_NANBOX=1", "-DTARN_INLINE_CACHE=1"]


def build(name, commit):
    d = os.path.join(ROOT, "build", "extra", name)
    os.makedirs(d, exist_ok=True)
    src = os.path.join(d, "src_tree")
    os.makedirs(src, exist_ok=True)
    tar = subprocess.run(["git", "-C", ROOT, "archive", commit, "src"], capture_output=True, check=True).stdout
    subprocess.run(["tar", "-x", "-C", src], input=tar, check=True)
    files = [os.path.join(src, "src", f) for f in sorted(os.listdir(os.path.join(src, "src"))) if f.endswith(".c")]
    out = os.path.join(d, "tarn")
    subprocess.run(["taskset", "-c", "4", os.path.join(ENV, "bin", "clang")] + FLAGS + files + ["-o", out, "-lm"], check=True)
    return out


def main():
    bins = [(n, build(n, c)) for n, c in STAGES]
    impls = ",".join("bin:" + os.path.relpath(b, ROOT) for _, b in bins)
    benches = sys.argv[1] if len(sys.argv) > 1 else "fib,loops,strbuild,methods,closures"
    env = dict(os.environ, PYTHONNOUSERSITE="1", LC_ALL="C")
    subprocess.run([sys.executable, os.path.join(ROOT, "tools", "bench.py"), "--size", "full", "--impls", impls,
                    "--benches", benches, "--runs", "7", "--out", "results/extra_opts"], check=True, env=env)
    with open(os.path.join(ROOT, "results", "extra_opts_stages.txt"), "w") as f:
        for (n, c), (_, b) in zip(STAGES, bins):
            f.write("%s commit %s binary %s\n" % (n, c, os.path.relpath(b, ROOT)))


if __name__ == "__main__":
    main()
