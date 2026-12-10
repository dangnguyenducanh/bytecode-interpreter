#!/usr/bin/env python3
"""Golden-file runner.

For every tests/**/X.tarn there is X.out (exact stdout) and optionally X.err
(exact stderr). The expected exit code is implied by X.err (none: 0, "[line":
65, "runtime error": 70). Each implementation named on the command line runs
every test on at most 2 workers and gets a pass/fail summary; the exit status
is 1 if anything failed.

  tools/run_golden.py ref
  tools/run_golden.py tarn tarn-asan-stress --filter match
  tools/run_golden.py ref --bless        # rewrite X.out/X.err from `ref`

--bless exists for `make bless`: it only ever runs `ref`, and its output must be
reviewed (git diff) before it is committed.
"""

import argparse
import glob
import os
import subprocess
import sys
from concurrent.futures import ThreadPoolExecutor

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from impls import ROOT, IMPLS, command, expected_code  # noqa: E402

TEST_DIRS = ["tests/golden", "tests/regress"]


def find_tests(filt):
    files = []
    for d in TEST_DIRS:
        files += glob.glob(os.path.join(ROOT, d, "**", "*.tarn"), recursive=True)
    files.sort()
    if filt:
        files = [f for f in files if filt in os.path.relpath(f, ROOT)]
    return files


def read(path):
    try:
        with open(path, "rb") as f:
            return f.read()
    except FileNotFoundError:
        return b""


def run_one(impl, path):
    argv, env, timeout = command(impl, path)
    try:
        p = subprocess.run(argv, env=env, capture_output=True, timeout=timeout, stdin=subprocess.DEVNULL)
    except subprocess.TimeoutExpired:
        return None, b"", b"", "timeout after %ds" % timeout
    return p.returncode, p.stdout, p.stderr, None


def check(impl, path):
    base = path[:-5]
    want_out, want_err = read(base + ".out"), read(base + ".err")
    code, out, err, problem = run_one(impl, path)
    if problem:
        return problem
    want_code = expected_code(want_err.decode("latin-1"))
    why = []
    if code != want_code:
        why.append("exit %s, want %d" % (code, want_code))
    if out != want_out:
        why.append("stdout differs")
    if err != want_err:
        why.append("stderr differs")
    return "; ".join(why) or None


def bless(path):
    code, out, err, problem = run_one("ref", path)
    if problem:
        return problem
    base = path[:-5]
    with open(base + ".out", "wb") as f:
        f.write(out)
    if err:
        with open(base + ".err", "wb") as f:
            f.write(err)
    elif os.path.exists(base + ".err"):
        os.remove(base + ".err")
    try:
        want = expected_code(err.decode("latin-1"))
    except ValueError as e:
        return str(e)
    return None if code == want else "exit code %d does not match stderr" % code


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("impls", nargs="+", choices=sorted(IMPLS))
    ap.add_argument("--filter", default="", help="only tests whose path contains this text")
    ap.add_argument("--jobs", type=int, default=2, help="parallel workers (default 2)")
    ap.add_argument("--bless", action="store_true", help="write expected files from ref")
    ap.add_argument("-v", "--verbose", action="store_true")
    args = ap.parse_args()
    tests = find_tests(args.filter)
    if not tests:
        print("no tests found")
        return 1
    status = 0
    for impl in args.impls:
        if args.bless:
            if impl != "ref":
                ap.error("--bless only works with ref")
            fn = bless
        else:
            fn = lambda p, impl=impl: check(impl, p)  # noqa: E731
        with ThreadPoolExecutor(max_workers=args.jobs) as ex:
            results = list(ex.map(fn, tests))
        failed = [(t, r) for t, r in zip(tests, results) if r]
        word = "blessed" if args.bless else "passed"
        print("%s: %d/%d %s" % (impl, len(tests) - len(failed), len(tests), word))
        for t, r in failed:
            print("  FAIL %s: %s" % (os.path.relpath(t, ROOT), r))
        if failed:
            status = 1
    return status


if __name__ == "__main__":
    sys.exit(main())
