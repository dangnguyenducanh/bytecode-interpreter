#!/usr/bin/env python3
"""Profile the baseline VM on the benchmarks (SPEC D16, M7). Writes results/profile/.

  tools/profile.py            # opcode histograms + callgrind for every benchmark

For each benchmark at the tiny `profile` size (bench/sizes.json):
  results/profile/opcodes_NAME.txt    executed opcodes and opcode pairs (TARN_STATS build, `--stats`)
  results/profile/callgrind_NAME.txt  callgrind_annotate output of the baseline build (all toggles off, -O2 -g)
valgrind lives in .tools/valgrind (conda-forge, gitignored). callgrind works on this CPU, so the gprof fallback
of D16 is not needed (gprof at this size shows "no time accumulated").
"""
import os
import subprocess
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from bench import BENCHES, ENV, make_sources  # noqa: E402
from impls import ROOT  # noqa: E402
import json  # noqa: E402

CORE = "4"  # profiling is not timing; keep core 3 free for the benchmark runs


def sh(argv, **kw):
    return subprocess.run(["taskset", "-c", CORE] + argv, capture_output=True, text=True, **kw)


def main():
    sizes = json.load(open(os.path.join(ROOT, "bench", "sizes.json")))
    src = make_sources("profile", BENCHES, sizes)
    out = os.path.join(ROOT, "results", "profile")
    os.makedirs(out, exist_ok=True)
    vg = os.path.join(ROOT, ".tools", "valgrind", "bin", "valgrind")
    ann = os.path.join(ROOT, ".tools", "valgrind", "bin", "callgrind_annotate")
    for b in BENCHES:
        prog = os.path.join(src, "tarn_%s.tarn" % b)
        r = sh([os.path.join(ROOT, "build/stats/tarn"), "--stats", prog])
        with open(os.path.join(out, "opcodes_%s.txt" % b), "w") as f:
            f.write("# %s, size profile; build/stats/tarn --stats (baseline VM, opcode counts)\n" % b)
            f.write(r.stderr)
        cg = os.path.join(ROOT, "build", "profile_cg_%s.out" % b)
        sh([vg, "--tool=callgrind", "--callgrind-out-file=" + cg, os.path.join(ROOT, "build/cg/tarn"), prog])
        r = sh([ann, "--auto=no", "--threshold=97", cg])
        with open(os.path.join(out, "callgrind_%s.txt" % b), "w") as f:
            f.write("# %s, size profile; callgrind of build/cg/tarn (baseline, -O2 -g); Ir = instructions executed\n" % b)
            f.write(r.stdout.replace(ROOT, "."))
        os.remove(cg)
        print("profiled", b, flush=True)


if __name__ == "__main__":
    main()
