#!/usr/bin/env python3
"""Benchmark runner (SPEC 9.2).

  tools/bench.py --size full --out results/bench_full            # main table
  tools/bench.py --size small --impls ref,tarn-tw,tarn,cpython,lua --out results/bench_small
  tools/bench.py --size full --impls ablation --out results/ablation_full
  tools/bench.py --env                                           # results/env.txt

Protocol: every run is pinned with `taskset -c CORE` (default 3). Per benchmark one warm-up run of each
implementation is discarded, then --runs timed runs per implementation, interleaved: round r runs the
implementations in a rotated order, so slow drift of the shared host hits all of them equally. Wall time is
measured around the child, CPU time (user+sys) comes from os.wait4. The load average (1 minute) is read
before and after each benchmark series and written next to every number. The standard output of every
implementation must equal that of CPython for the same benchmark, otherwise the row is marked bad.

Sources are generated from bench/{tarn,lua,py}/NAME.* by replacing @KEY@ with the values of
bench/sizes.json[size][NAME] into build/bench/SIZE/. Writes OUT.csv (one row per benchmark and
implementation: median, min, max, CPU median, load before/after) and OUT_runs.csv (every timed run).
"""

import argparse
import csv
import json
import os
import platform
import re
import statistics
import subprocess
import sys
import tempfile
import time

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from impls import ROOT  # noqa: E402

ENV = os.environ.get("ENVDIR") or sys.prefix  # the conda env that holds python, lua and clang
PYBIN = os.path.join(ENV, "bin", "python")
LUABIN = os.path.join(ENV, "bin", "lua")
BENCHES = ["fib", "loops", "strbuild", "methods", "bintrees", "sieve", "closures"]
REQUIRED = ["fib", "loops", "strbuild", "methods", "bintrees"]  # the five behind the headline speedup (SPEC 9.3)

# name -> (language dir, extension, argv prefix)
def _tarn(path):
    return ("tarn", ".tarn", [os.path.join(ROOT, path)])

IMPLS = {
    "ref": ("tarn", ".tarn", ["env", "PYTHONPATH=" + os.path.join(ROOT, "ref"), "PYTHONNOUSERSITE=1", PYBIN, "-m", "tarn_ref"]),
    "tarn-tw": _tarn("build/release/tarn-tw"),
    "tarn": _tarn("build/release/tarn"),  # the default configuration (config.h)
    "tarn-base": _tarn("build/base/tarn"),
    "tarn-goto": _tarn("build/goto/tarn"),
    "tarn-nanbox": _tarn("build/nanbox/tarn"),
    "tarn-ic": _tarn("build/ic/tarn"),
    "tarn-goto-nanbox": _tarn("build/goto_nanbox/tarn"),
    "tarn-goto-ic": _tarn("build/goto_ic/tarn"),
    "tarn-nanbox-ic": _tarn("build/nanbox_ic/tarn"),
    "tarn-all": _tarn("build/all/tarn"),
    "cpython": ("py", ".py", [PYBIN, "-I"]),
    "lua": ("lua", ".lua", [LUABIN]),
}
GROUPS = {
    "ablation": ["tarn-base", "tarn-goto", "tarn-nanbox", "tarn-ic", "tarn-goto-nanbox", "tarn-goto-ic",
                 "tarn-nanbox-ic", "tarn-all"],
    "main": ["tarn-tw", "tarn-base", "tarn", "cpython", "lua"],
    "small": ["ref", "tarn-tw", "tarn-base", "tarn", "cpython", "lua"],
}


def impl_spec(name):
    """IMPLS[name]; `bin:PATH` is any tarn binary (used by tools/extra_opts.py for the commit-by-commit series)."""
    if name.startswith("bin:"):
        return _tarn(name[4:])  # relative to the repository root
    return IMPLS[name]


def load1():
    with open("/proc/loadavg") as f:
        return float(f.read().split()[0])


def make_sources(size, benches, sizes):
    out = os.path.join(ROOT, "build", "bench", size)
    os.makedirs(out, exist_ok=True)
    for b in benches:
        params = sizes[size][b]
        for lang, ext in (("tarn", ".tarn"), ("lua", ".lua"), ("py", ".py")):
            src = open(os.path.join(ROOT, "bench", lang, b + ext)).read()
            for k, v in params.items():
                src = src.replace("@%s@" % k, str(v))
            if re.search(r"@[A-Z0-9_]+@", src):
                sys.exit("unfilled parameter in %s/%s" % (lang, b))
            with open(os.path.join(out, lang + "_" + b + ext), "w") as f:
                f.write(src)
    return out


def run_once(argv, core, timeout):
    """Run argv pinned to `core`; returns (wall, cpu, stdout bytes, returncode, max_rss_kb)."""
    with tempfile.TemporaryFile() as outf:
        t0 = time.perf_counter()
        p = subprocess.Popen(["taskset", "-c", str(core)] + argv, stdout=outf, stderr=subprocess.DEVNULL,
                             stdin=subprocess.DEVNULL)
        status, ru = None, None
        while True:
            pid, status, ru = os.wait4(p.pid, os.WNOHANG)
            if pid:
                break
            if time.perf_counter() - t0 > timeout:
                p.kill()
                os.wait4(p.pid, 0)
                return None, None, b"", -9, 0
            time.sleep(0.001)
        wall = time.perf_counter() - t0
        p.returncode = os.waitstatus_to_exitcode(status)
        outf.seek(0)
        return wall, ru.ru_utime + ru.ru_stime, outf.read(), p.returncode, ru.ru_maxrss


def env_report():
    def sh(cmd):
        try:
            return subprocess.run(cmd, shell=True, capture_output=True, text=True).stdout.strip()
        except Exception as e:  # noqa: BLE001
            return "unavailable: %s" % e
    cpu = sh("grep -m1 'model name' /proc/cpuinfo | cut -d: -f2").strip()
    lines = [
        "cpu: %s (%d logical cpus on the host; timing runs are pinned to one core)" % (cpu, os.cpu_count()),
        "kernel: %s" % platform.release(),
        "clang: %s" % sh("%s/bin/clang --version | head -1" % ENV),
        "cpython: %s (%s)" % (sh("%s -c 'import sys; print(sys.version)'" % PYBIN), "<env>/bin/python"),
        "lua: %s (%s)" % (sh("%s -v" % LUABIN), "<env>/bin/lua"),
        "lua build flags (as far as readable from the binary): %s" % sh("strings -a %s | grep -m3 -E '^-O[0-3]|DLUA_|std=' | tr '\\n' ' '" % LUABIN),
        "tarn flags: -std=gnu11 -O2 -DNDEBUG (plus -DTARN_COMPUTED_GOTO/-DTARN_NANBOX/-DTARN_INLINE_CACHE per variant, see Makefile)",
        "git: %s" % sh("cd %s && git rev-parse --short HEAD" % ROOT),
        "load average at the time of writing: %s" % sh("cat /proc/loadavg"),
        "date: %s" % sh("date -u +%Y-%m-%dT%H:%M:%SZ"),
    ]
    path = os.path.join(ROOT, "results", "env.txt")
    with open(path, "w") as f:
        f.write("\n".join(lines) + "\n")
    print("\n".join(lines))


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--size", default="full", choices=["full", "small", "profile"])
    ap.add_argument("--impls", default="main", help="comma list of implementation names, or a group: " + ",".join(GROUPS))
    ap.add_argument("--benches", default=",".join(BENCHES))
    ap.add_argument("--runs", type=int, default=7)
    ap.add_argument("--core", type=int, default=3)
    ap.add_argument("--timeout", type=float, default=300)
    ap.add_argument("--out", default=None, help="path prefix for OUT.csv and OUT_runs.csv")
    ap.add_argument("--env", action="store_true")
    a = ap.parse_args()
    if a.env:
        env_report()
        return 0

    sizes = json.load(open(os.path.join(ROOT, "bench", "sizes.json")))
    benches = a.benches.split(",")
    impls = GROUPS[a.impls] if a.impls in GROUPS else a.impls.split(",")
    for i in impls:
        if i not in IMPLS and not i.startswith("bin:"):
            sys.exit("unknown implementation %s" % i)
        first = impl_spec(i)[2][0]
        if first != "env" and not first.startswith(ENV) and not os.path.exists(first):
            sys.exit("missing binary for %s: %s (make bench-build)" % (i, first))
    srcdir = make_sources(a.size, benches, sizes)
    out_prefix = os.path.join(ROOT, a.out) if a.out else None
    rows, runs_rows = [], []
    reference_out = {}
    for b in benches:
        def argv_of(impl):
            lang, ext, pre = impl_spec(impl)
            return pre + [os.path.join(srcdir, lang + "_" + b + ext)]
        # CPython defines the expected output (computed once per benchmark, also as the checksum reference)
        wall, cpu, out, rc, _ = run_once(argv_of("cpython"), a.core, a.timeout)
        reference_out[b] = out
        load_before = load1()
        for i in impls:  # warm-up, discarded (also fills the page cache)
            run_once(argv_of(i), a.core, a.timeout)
        samples = {i: [] for i in impls}
        bad = {i: False for i in impls}
        for r in range(a.runs):
            order = impls[r % len(impls):] + impls[:r % len(impls)]
            for i in order:
                wall, cpu, out, rc, rss = run_once(argv_of(i), a.core, a.timeout)
                ok = wall is not None and rc == 0 and out == reference_out[b]
                if not ok:
                    bad[i] = True
                    print("!! %s %s run %d: rc=%s output %s" % (b, i, r, rc, "ok" if out == reference_out[b] else "DIFFERS"), flush=True)
                if wall is not None:
                    samples[i].append((wall, cpu, rss))
                    runs_rows.append([b, a.size, i, r, "%.4f" % wall, "%.4f" % cpu, rss, "%.1f" % load1(), int(ok)])
        load_after = load1()
        for i in impls:
            s = samples[i]
            if not s:
                continue
            w = [x[0] for x in s]
            c = [x[1] for x in s]
            rows.append([b, a.size, i, "%.4f" % statistics.median(w), "%.4f" % min(w), "%.4f" % max(w),
                         "%.4f" % statistics.median(c), len(w), max(x[2] for x in s), "%.1f" % load_before,
                         "%.1f" % load_after, "bad" if bad[i] else "ok"])
        print("%-9s load %.1f -> %.1f  %s" % (b, load_before, load_after,
              "  ".join("%s %.3f" % (i, statistics.median([x[0] for x in samples[i]])) for i in impls if samples[i])), flush=True)
    if out_prefix:
        with open(out_prefix + ".csv", "w", newline="") as f:
            w = csv.writer(f)
            w.writerow(["benchmark", "size", "impl", "median_s", "min_s", "max_s", "cpu_median_s", "runs", "max_rss_kb",
                        "load_before", "load_after", "output"])
            w.writerows(rows)
        with open(out_prefix + "_runs.csv", "w", newline="") as f:
            w = csv.writer(f)
            w.writerow(["benchmark", "size", "impl", "run", "wall_s", "cpu_s", "rss_kb", "load_after_run", "output_ok"])
            w.writerows(runs_rows)
    return 1 if any(r[-1] == "bad" for r in rows) else 0


if __name__ == "__main__":
    sys.exit(main())
