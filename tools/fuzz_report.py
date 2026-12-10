#!/usr/bin/env python3
"""Fuzzing report: results/fuzz.md from the libFuzzer logs kept in results/fuzz/.

  python tools/fuzz_report.py                 rewrite results/fuzz.md (reads results/fuzz/*.log and corpus.json)
  python tools/fuzz_report.py --minimize      libFuzzer -merge=1 of both campaign corpora into corpora/min_*,
                                              sizes written to results/fuzz/corpus.json
  python tools/fuzz_report.py --coverage      replay the minimized corpora on the coverage builds
                                              (make fuzz-cov-build) and write results/fuzz/coverage.txt

Log names: <kind>_<target>.log with kind = smoke | voided | campaign. The runs use -fork=2 on cores 3 and 4, so
CPU-hours = wall seconds x 2 / 3600 (SPEC section 8). The `#N` of the last status line is the parent's total of
executed inputs; `cov` and `ft` are libFuzzer's coverage points and features; `corp` is its corpus size.
"""

import glob
import json
import os
import re
import subprocess
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
LLVM = os.path.join(os.environ.get("ENVDIR") or sys.prefix, "bin")
TARGETS = ("fuzz_compile", "fuzz_vm")
CORES = 2
BUDGET_H = 8.0
LINE = re.compile(r"^#(\d+):\s+cov: (\d+) ft: (\d+) corp: (\d+).*oom/timeout/crash: (\d+)/(\d+)/(\d+) time: (\d+)s")
EXIT = re.compile(r"INFO: exiting: (\d+) time: (\d+)s")


def parse(path):
    last = None
    exit_info = None
    bad = []
    for line in open(path, errors="replace"):
        m = LINE.match(line)
        if m:
            last = tuple(int(x) for x in m.groups())
        m = EXIT.search(line)
        if m:
            exit_info = (int(m.group(1)), int(m.group(2)))
        if "ERROR: " in line or "SUMMARY: " in line:
            bad.append(line.strip())
    if last is None:
        raise SystemExit(f"{path}: no status line")
    runs, cov, ft, corp, oom, tmo, crash, t = last
    wall = exit_info[1] if exit_info else t
    return dict(runs=runs, cov=cov, ft=ft, corp=corp, oom=oom, timeout=tmo, crash=crash, wall=wall,
                exit=exit_info[0] if exit_info else None, errors=bad)


def sh(argv, **kw):
    return subprocess.run(argv, cwd=ROOT, **kw)


def count(d):
    files = [os.path.join(d, f) for f in os.listdir(d)]
    return len(files), sum(os.path.getsize(f) for f in files)


def minimize():
    out = {}
    for t in TARGETS:
        src = os.path.join(ROOT, "corpora", t)
        dst = os.path.join(ROOT, "corpora", "min_" + t)
        os.makedirs(dst, exist_ok=True)
        n0, b0 = count(src)
        r = sh(["taskset", "-c", "3,4", os.path.join("build/fuzz", t), "-merge=1", "-max_len=2048", "-rss_limit_mb=2048",
                "-timeout=5", dst, src], capture_output=True, text=True)
        sys.stdout.write(r.stderr[-600:])
        n1, b1 = count(dst)
        out[t] = dict(raw_files=n0, raw_bytes=b0, min_files=n1, min_bytes=b1)
    with open(os.path.join(ROOT, "results/fuzz/corpus.json"), "w") as f:
        json.dump(out, f, indent=1)
    print(out)


def coverage():
    prof = os.path.join(ROOT, "build", "fuzzcov", "prof")
    os.makedirs(prof, exist_ok=True)
    for f in glob.glob(os.path.join(prof, "*.profraw")):
        os.remove(f)
    for t in TARGETS:
        env = dict(os.environ, LLVM_PROFILE_FILE=os.path.join(prof, t + "-%p.profraw"))
        sh(["taskset", "-c", "3,4", os.path.join("build/fuzzcov", t), "-runs=0", "-max_len=2048", "-rss_limit_mb=2048",
            "-timeout=5", os.path.join("corpora", "min_" + t)], env=env, check=True, stdout=subprocess.DEVNULL,
           stderr=subprocess.DEVNULL)
    srcs = sorted(f for f in glob.glob(os.path.join(ROOT, "src", "*.c")) if not f.endswith("src/main.c"))
    text = "# line coverage of src/ (without main.c) when the minimized fuzz corpora are replayed once (tools/fuzz_report.py --coverage)\n"
    for label, tset in (("fuzz_compile corpus only", ("fuzz_compile",)), ("fuzz_vm corpus only", ("fuzz_vm",)),
                        ("both corpora", TARGETS)):
        raws = [f for t in tset for f in glob.glob(os.path.join(prof, t + "-*.profraw"))]
        data = os.path.join(prof, "m.profdata")
        sh([os.path.join(LLVM, "llvm-profdata"), "merge", "-sparse", "-o", data] + raws, check=True)
        objs = []
        for t in tset:
            objs += ["-object", os.path.join(ROOT, "build/fuzzcov", t)] if objs else [os.path.join(ROOT, "build/fuzzcov", t)]
        rep = sh([os.path.join(LLVM, "llvm-cov"), "report"] + objs + ["-instr-profile=" + data] + srcs,
                 capture_output=True, text=True, check=True).stdout.replace(ROOT + "/", "")
        text += f"\n## {label}\n{rep}"
    # union with the golden suite, unit tests and CLI invocations (make cov): same functions, different binaries
    base = os.path.join(ROOT, "build/cov/prof/all.profdata")
    if os.path.exists(base):
        raws = glob.glob(os.path.join(prof, "*.profraw"))
        data = os.path.join(prof, "union.profdata")
        sh([os.path.join(LLVM, "llvm-profdata"), "merge", "-sparse", "-o", data, base] + raws, check=True)
        objs = [os.path.join(ROOT, "build/cov/tarn"), "-object", os.path.join(ROOT, "build/cov/unit"), "-object",
                os.path.join(ROOT, "build/cov/tarn-tw")]
        allsrc = sorted(glob.glob(os.path.join(ROOT, "src", "*.c"))) + sorted(glob.glob(os.path.join(ROOT, "src", "tw", "*.c")))
        rep = sh([os.path.join(LLVM, "llvm-cov"), "report"] + objs + ["-instr-profile=" + data] + allsrc,
                 capture_output=True, text=True, check=True).stdout.replace(ROOT + "/", "")
        text += "\n## golden suite + unit tests + CLI invocations (make cov) plus both fuzz corpora\n" + rep
    with open(os.path.join(ROOT, "results/fuzz/coverage.txt"), "w") as f:
        f.write(text)
    print(text)


def report():
    rows = []
    for path in sorted(glob.glob(os.path.join(ROOT, "results/fuzz/*.log"))):
        name = os.path.basename(path)[:-4]
        kind, target = name.split("_", 1)
        rows.append((kind, target, parse(path)))
    order = {"smoke": 0, "voided": 1, "campaign": 2}
    rows.sort(key=lambda r: (order[r[0]], r[1]))
    corpus_path = os.path.join(ROOT, "results/fuzz/corpus.json")
    corpus = json.load(open(corpus_path)) if os.path.exists(corpus_path) else {}
    out = ["# Fuzzing report", "",
           "Generated by `python tools/fuzz_report.py` from the libFuzzer logs in `results/fuzz/`. Every run is `fuzz/run_fuzz.sh`",
           "(`-fork=2` under `taskset -c 3,4`, `-max_len=2048`, `-timeout=5`, `-rss_limit_mb=2048`, dictionary `fuzz/tarn.dict`, ASan + UBSan +",
           "float-cast-overflow, seeds = golden programs). CPU-hours = wall time x 2 cores. Executions are the fork-mode parent's total of executed",
           "inputs; `cov` = coverage points, `ft` = features, `corpus` = inputs kept, all as printed by libFuzzer at the end of the run.", "",
           "| run | target | wall s | CPU-h | executions | cov | ft | corpus | oom/timeout/crash | exit |",
           "|---|---|---|---|---|---|---|---|---|---|"]
    total = 0.0
    hours = {}
    for kind, target, r in rows:
        h = r["wall"] * CORES / 3600
        total += h
        hours[(kind, target)] = (h, r)
        out.append(f"| {kind} | {target} | {r['wall']} | {h:.3f} | {r['runs']:,} | {r['cov']} | {r['ft']} | {r['corp']} | "
                   f"{r['oom']}/{r['timeout']}/{r['crash']} | {r['exit']} |")
    out += ["", f"Total CPU-hours counted against the budget: **{total:.3f}** of {BUDGET_H:.0f} "
            "(smoke runs and the voided first `fuzz_vm` smoke are included; see below).", ""]
    comp = hours.get(("campaign", "fuzz_compile"))
    vm = hours.get(("campaign", "fuzz_vm"))
    if comp:
        h, r = comp
        out += [f"## Headline fuzz hours: {h:.2f} CPU-hours of `fuzz_compile` on the final code", "",
                f"- wall {r['wall']} s on 2 cores, {r['runs']:,} executions, `cov` {r['cov']}, `ft` {r['ft']}, corpus {r['corp']} inputs at the end, "
                f"{r['crash']} crashes, {r['timeout']} timeouts, {r['oom']} out-of-memory reports.", ""]
    if vm:
        h, r = vm
        out += [f"## `fuzz_vm` (compile and run) on the final code: {h:.2f} CPU-hours", "",
                f"- wall {r['wall']} s on 2 cores, {r['runs']:,} executions, `cov` {r['cov']}, `ft` {r['ft']}, corpus {r['corp']} inputs at the end, "
                f"{r['crash']} crashes, {r['timeout']} timeouts, {r['oom']} out-of-memory reports.", ""]
    if corpus:
        out += ["## Corpus minimization (`libFuzzer -merge=1`)", "",
                "| target | inputs before | bytes before | inputs after | bytes after |", "|---|---|---|---|---|"]
        for t in TARGETS:
            if t in corpus:
                c = corpus[t]
                out.append(f"| {t} | {c['raw_files']} | {c['raw_bytes']:,} | {c['min_files']} | {c['min_bytes']:,} |")
        out.append("")
    out += ["Coverage of `src/` with the minimized corpora replayed: `results/fuzz/coverage.txt`.", ""]
    with open(os.path.join(ROOT, "results/fuzz.md"), "w") as f:
        f.write("\n".join(out))
    print("\n".join(out))


if __name__ == "__main__":
    if "--minimize" in sys.argv:
        minimize()
    elif "--coverage" in sys.argv:
        coverage()
    else:
        report()
