#!/usr/bin/env python3
"""Line coverage of src/ by the test suites (llvm-cov), written to results/coverage.txt.

Runs, on the instrumented build (`make build/cov/tarn build/cov/unit build/cov/tarn-tw`):
  * the whole golden suite on `tarn-cov` and on `tarn-tw@cov`,
  * the C unit tests (normal and --stress),
  * a few command-line invocations that the golden runner cannot make
    (--dis, --gc-log, --stats, --gc-stress, --heap-limit-mb, stdin, usage and file errors).
Then merges the profiles and prints the llvm-cov report for src/*.c.
"""

import glob
import os
import subprocess
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from impls import ROOT  # noqa: E402

LLVM = os.path.join(os.environ.get("ENVDIR") or sys.prefix, "bin")
PROF = os.path.join(ROOT, "build", "cov", "prof")
TARN = os.path.join(ROOT, "build/cov/tarn")
UNIT = os.path.join(ROOT, "build/cov/unit")
TW = os.path.join(ROOT, "build/cov/tarn-tw")


def sh(argv, **kw):
    return subprocess.run(argv, cwd=ROOT, **kw)


def main():
    os.makedirs(PROF, exist_ok=True)
    for f in glob.glob(os.path.join(PROF, "*.profraw")):
        os.remove(f)
    env = dict(os.environ, LLVM_PROFILE_FILE=os.path.join(PROF, "p-%p-%m.profraw"))
    py = sys.executable
    sh([py, "tools/run_golden.py", "tarn-cov", "tarn-tw@cov"], env=env, check=True)
    sh([UNIT], env=env, check=True)
    sh([UNIT, "--stress"], env=env, check=True)
    prog = "tests/golden/algorithms/01_fib20.tarn"
    prog = sorted(glob.glob(os.path.join(ROOT, "tests/golden/functions/*.tarn")))[0]
    quiet = dict(stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL, env=env)
    for extra in (["--dis", prog], ["--gc-log", prog], ["--stats", prog], ["--gc-stress", prog],
                  ["--heap-limit-mb", "64", prog], ["--bogus"], [], ["/nonexistent.tarn"], ["a", "b"]):
        sh([TARN] + extra, **quiet)
    sh([TARN, "-"], input=b"print(1);", **quiet)
    sh([TARN, "--dis", "-"], input=b"let x = ;", **quiet)
    # disassemble every golden program: exercises every opcode's operand decoder
    for p in sorted(glob.glob(os.path.join(ROOT, "tests/golden/*/*.tarn"))):
        sh([TARN, "--dis", p], **quiet)
    raws = glob.glob(os.path.join(PROF, "*.profraw"))
    data = os.path.join(PROF, "all.profdata")
    sh([os.path.join(LLVM, "llvm-profdata"), "merge", "-sparse", "-o", data] + raws, check=True)
    srcs = sorted(glob.glob(os.path.join(ROOT, "src", "*.c"))) + sorted(glob.glob(os.path.join(ROOT, "src", "tw", "*.c")))
    rep = sh([os.path.join(LLVM, "llvm-cov"), "report", TARN, "-object", UNIT, "-object", TW, "-instr-profile=" + data] + srcs,
             capture_output=True, text=True, check=True).stdout
    # the report names every file with its full path: shorten to repo-relative
    rep = rep.replace(ROOT + "/", "")
    out = os.path.join(ROOT, "results", "coverage.txt")
    with open(out, "w") as f:
        f.write("# line coverage of src/ and src/tw/ by tools/coverage.py (golden suite + unit tests + CLI invocations)\n")
        f.write(rep)
    print(rep)


if __name__ == "__main__":
    main()
