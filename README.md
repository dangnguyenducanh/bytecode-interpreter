# Tarn: a bytecode interpreter for my own scripting language, in C

A small dynamic language with a C bytecode VM, a Python oracle, a fair C tree-walking baseline, and the test and fuzzing machinery around them.

## 1. Project Introduction

I designed a small dynamic language, Tarn (`.tarn` files), and built it four times: a Python tree-walking
reference that serves as the test oracle, a C bytecode VM (lexer, Pratt parser fused with a single-pass
compiler, stack VM, closures with upvalues, mark-and-sweep GC), a C tree-walker on the same runtime so that
"bytecode is faster than a tree-walker" is measured against something fair, and the test and fuzzing
machinery around them. The language has records with methods and a `match` with list and record patterns,
which is the feature I added to the usual core. Nothing is copied from Lox or from any book's code; ideas
(Pratt parsing, upvalues, tri-colour marking, NaN-boxing, inline caches) are credited in `DESIGN.md`.

I built it to find out how much a bytecode VM really buys over a tree-walker when the comparison is fair, and to
check every piece of it (parser, compiler, VM, closures, collector) with tests that can fail. The problem with the
usual claim "bytecode is faster than a tree-walker" is the baseline: a Python tree-walker against a C VM measures C
against Python, so I built `tarn-tw`, a C tree-walker on the same runtime.

The headline result: the bytecode VM is **1.38x** faster than my tree-walker (geometric mean over `fib loops
strbuild methods bintrees`), not 10x, and it is *slower* than the tree-walker on tight arithmetic loops (`loops`
0.79x). Against production interpreters it is competitive, not better: faster than CPython 3.11 on 5 of 7 programs
and than Lua 5.5 on 3 of 7. Correctness is checked by 284 golden programs, 406,162 unit-test checks, 38,498 random
differential programs against the Python oracle (26,000 + 6,499 + 5,999, 0 mismatches) and about 7 CPU-hours of
libFuzzer on the parser and the VM (225,022,753 + 24,525,975 = about 249 million executions, 0 crashes).

## 2. Project Overview, Features and Results

### Features

- Language: `nil`, booleans, one numeric type (IEEE double), byte strings, lists, functions, closures that capture
  variables by reference, records with methods (no inheritance), and `match` with list and record patterns (the
  feature I added to the usual core). One page: `LANGUAGE.md`; exact error messages: `docs/ERRORS.md`.
- Four implementations under one contract: `ref` (Python tree-walker, the oracle), `tarn` (C bytecode VM), `tarn-tw`
  (C tree-walker on the same runtime), and a disassembler (`tarn --dis`).
- Mark-and-sweep GC with a stress mode (`--gc-stress`, collection before every allocation).
- Test and fuzzing machinery: golden suite, C unit tests, random program generator with a differential tester,
  libFuzzer harnesses, coverage and benchmark tooling.

### Architecture

```mermaid
flowchart LR
    src["source bytes (.tarn)"] --> lex["lexer<br/>on demand, 1 token lookahead"]
    lex --> comp["Pratt compiler<br/>rule table, nesting counter,<br/>scopes and slots resolved while parsing"]
    comp --> chunk["bytecode chunk per function<br/>54 opcodes, constants, line table"]
    chunk --> vm["stack VM<br/>call frames, value stack,<br/>computed goto"]
    vm --> rt["runtime<br/>NaN-boxed values, interned strings,<br/>records, closures + upvalues,<br/>inline caches"]
    rt --> gc["mark and sweep GC<br/>weak intern table, --gc-stress"]
    comp -. "same parser, builds a tree instead" .-> tw["tarn-tw<br/>C tree-walker, GC off"]
    tw --> rt
    src --> ref["ref: Python tree-walker<br/>(the oracle)"]
    ref --> diff{"golden files,<br/>random programs,<br/>byte-for-byte compare"}
    vm --> diff
    tw --> diff
    fz["libFuzzer harnesses<br/>fuzz_compile, fuzz_vm"] --> comp
    fz --> vm
```

| piece | files | lines |
|---|---|---|
| lexer, compiler, chunk, VM, runtime, GC (the product) | `src/*.c`, `src/*.h` | about 4,100 |
| C tree-walker | `src/tw/` | about 1,700 |
| Python reference | `ref/tarn_ref/` | about 1,600 |
| tests and tooling | `tests/`, `tools/`, `fuzz/` | golden programs 284, C unit tests, generator, differential tester |

Design decisions, each with the alternative I rejected and the trade-off, are in `DESIGN.md` (sections 1-14),
and section 15 is a list of 20 questions with short answers.

### The language in two minutes

One page: `LANGUAGE.md`. Exact error messages: `docs/ERRORS.md`. This program is `examples/tour.tarn`; its
output is checked by `ref/tests/test_examples.py`.

```
fn make_counter() {
  let n = 0;
  return fn() { n = n + 1; return n; };      # closures capture variables by reference
}
let c = make_counter();
c(); c();
print("counter:", c());                       # counter: 3

let fs = [];
for i in 0..3 { push(fs, fn() { return i; }); }   # every iteration has its own i
print(fs[0](), fs[1](), fs[2]());             # 0 1 2

rec Vec(x, y) {                               # records: fixed fields, methods, no inheritance
  fn add(self, o) { return Vec(self.x + o.x, self.y + o.y); }
  fn len2(self) { return self.x * self.x + self.y * self.y; }
}
let v = Vec(1, 2).add(Vec(3, 4));
print(v, v.len2());                           # Vec(4, 6) 52

fn describe(x) {                              # match: my own feature
  match x {
    [] => { return "empty list"; }
    [a] => { return "one element: " + str(a); }
    [a, ..rest] if a == 0 => { return "starts with zero, " + str(len(rest)) + " more"; }
    Vec(0, y) => { return "vector on the y axis at " + str(y); }
    3 => { return "the number three"; }
    _ => { return "something else"; }
  }
}
```

Types are `nil`, booleans, one numeric type (IEEE double), byte strings, lists, functions, record types and
instances. Only `nil` and `false` are falsy. A syntax error stops everything before any code runs (exit 65,
first error only); a runtime error prints `runtime error: ...` plus a stack trace (exit 70). The VM can show
what it compiled:

```
$ tarn --dis fib.tarn            # fn fib(n) { if n < 2 { return n; } return fib(n - 1) + fib(n - 2); }
== fib (arity 1, upvalues 0, max stack 12) ==
0000    1 GETL         0
0002    | CONST            0 '2'
0005    | LT
0006    | JMPF_POP     -> 0012
0009    | GETL         0
0011    | RET
0012    | GETG         12 'fib'
...
```

### Results

Every number below comes from a file under `results/`, written by the command in the last column. Timing
protocol: one pinned core of a shared host (Intel Core Ultra 9 285K, load average 27-46 from other users),
size `full`, one discarded warm-up run, 7 interleaved runs, medians; min-max, CPU time and the load average
before and after each benchmark are in the CSV files. Versions: clang 23.1.7 `-O2`, CPython 3.11.18, Lua 5.5.0
(`results/env.txt`). Only ratios of medians from one interleaved series are claims; the absolute seconds move
with the host's load.

| what | result | file, command |
|---|---|---|
| VM against my C tree-walker (`tarn-tw`), geometric mean over `fib loops strbuild methods bintrees` | **1.38x** faster; per benchmark 1.69x, 0.79x (slower), 1.61x, 2.09x, 1.13x | `results/summary.md`, `python tools/bench.py --size full --impls tarn-tw,tarn-base,tarn,cpython,lua --runs 7 --out results/bench_full` |
| VM against CPython 3.11 (median seconds, below 1 = Tarn faster) | `fib` 0.72, `loops` 1.39, `strbuild` 0.94, `methods` 0.59, `bintrees` 0.45, `sieve` 1.18, `closures` 0.71: faster on 5 of 7 | same |
| VM against Lua 5.5 | `fib` 1.33, `loops` 4.17, `strbuild` 0.93, `methods` 0.55, `bintrees` 0.75, `sieve` 2.53, `closures` 1.86: faster on 3 of 7 | same |
| Final VM against the VM as first written (16-byte values, `switch`, hash lookups) | 1.67x geometric mean over seven benchmarks (`loops` 2.76x, `strbuild` 2.58x, `methods` 1.65x, `sieve` 1.38x, `closures` 1.29x, `fib` 1.15x, `bintrees` 1.50x) | `results/bench_baseline_full.csv`, `PERF_LOG.md` |
| Ablation, three toggles on against off | 1.25x geometric mean; marginal NaN-boxing 1.18x, inline cache 1.045x (1.32x on `methods`), computed goto 1.02x | `results/ablation_full.csv`, `tools/run_all_bench.sh` |
| Golden programs (stdout, stderr, exit code) | 284 of 284 on `ref`, `tarn`, `tarn-tw`; 284 of 284 on `tarn` and `tarn-tw` under ASan+UBSan (`tarn` with `--gc-stress`, collection before every allocation), 0 reports; also 284 of 284 on each of the 8 toggle combinations | `make test`, `make test-asan-stress`, `make test-variants` |
| C unit tests | 406,162 checks, 0 failures, in each of 8 variants, with and without `--stress`, also under ASan+UBSan | `make test-variants` |
| Random differential programs against the Python oracle | 26,000 for `tarn`, 6,499 for `tarn` under ASan+UBSan `--gc-stress`, 5,999 for `tarn-tw`: 0 mismatches (stdout, stderr and exit code identical). Three programs hit the time limit: one (seed 5783, 65 MB of output) was re-run at 6x the limit and agrees, the other two are not in the counts | `results/difftest.txt`, `python tools/difftest.py --n N ref tarn` |
| Line coverage of `src/` and `src/tw/` | 96.4 % (golden suite, unit tests, CLI invocations); with the fuzz corpora added: 97.0 % (120 of 4,027 lines missed) | `results/coverage.txt`, `make cov`; `results/fuzz/coverage.txt` |
| Fuzzing, `fuzz_compile` (lexer and compiler under ASan+UBSan, 2 cores) | **5.03 CPU-hours** (9,057 s on 2 cores) on the final code, 225,022,753 executions, 0 crashes, 0 timeouts, 0 out-of-memory | `results/fuzz.md`, `fuzz/run_fuzz.sh fuzz_compile 9000` |
| Fuzzing, `fuzz_vm` (compile, then run, 2 cores) | **2.02 CPU-hours** (3,638 s on 2 cores), 24,525,975 executions, 0 crashes, 0 timeouts, 0 out-of-memory | `results/fuzz.md`, `fuzz/run_fuzz.sh fuzz_vm 3600` |

The honest reading of the first rows: the bytecode VM is **1.4x** faster than my tree-walker on average, not
10x, and it is *slower* than the tree-walker on tight arithmetic loops (`loops` 0.79x, rounded to 0.8x when I quote the 1.4x geometric mean; from `results/summary.md`). The tree-walker is a
conservative baseline (details under "Method"), so the true gap against a naive tree-walker would be larger.
Against production interpreters the VM is competitive, not better: it beats CPython on five of seven programs
and Lua on three of seven, and loses to Lua by 4x on `loops`.

![speedup over the tree-walker](results/speedup.png)

`results/speedup.png`: each group is one benchmark; bars are speedup over `tarn-tw` (log scale, above the line
at 1 is faster). Light blue is the VM with the three toggles off, dark blue the final VM. Generated by
`python tools/summary.py`.

![ablation](results/ablation.png)

`results/ablation.png`: the effect of each optimization toggle (all eight combinations are in
`results/summary.md` and `PERF_LOG.md`).

Medians in seconds at full size (`results/summary.md`; load average 34-46 during these series):

| benchmark | tarn | tarn-tw | CPython 3.11 | Lua 5.5 |
|---|---|---|---|---|
| fib(37) | 0.982 | 1.659 | 1.371 | 0.736 |
| loops (9000 x 9000) | 1.959 | 1.543 | 1.405 | 0.470 |
| strbuild | 0.456 | 0.734 | 0.485 | 0.491 |
| methods (5M calls) | 0.495 | 1.036 | 0.833 | 0.893 |
| bintrees (depth 16) | 0.748 | 0.847 | 1.655 | 0.997 |
| sieve (15M) | 1.258 | 1.216 | 1.063 | 0.497 |
| closures (25M calls) | 1.145 | 1.306 | 1.604 | 0.615 |

### Method

**Four implementations, one contract.** `ref` (Python) defines behaviour; `tarn` and `tarn-tw` must agree with
it on stdout, stderr and exit code for every program. The contract includes evaluation order (operands left to
right, then type checks; `DESIGN.md` section 5) and the exact first error message and line of every failure.
Three kinds of programs enforce it: 284 hand-written golden programs in 12 areas (every `.out` was reviewed
against the program by reasoning, and known-answer tests use values I know independently: fib(30) = 832040,
168 primes below 1000, 92 solutions of 8 queens, ackermann(3,3) = 61); a generator of random terminating
programs that covers all 87 grammar productions and pattern forms at least 100 times in 5000 programs
(`tools/GEN_COVERAGE.md`) and feeds `tools/difftest.py`; and a number-formatting check on 10^6 doubles
(`tools/fmt_check.py`, md5 of the Python output compared with the C output). I also checked that the test suite
can fail: putting five deliberate bugs into the reference one at a time (wrong `%`, nesting limit 201, `bool ==
num`, one environment for all `for` iterations, call depth off by one) made 2 to 41 golden programs fail each,
and a deliberate bug in the inline-cache hit test makes three of the cache programs fail.

**Memory safety.** The collector has a stress mode that collects before every allocation; the whole golden suite,
the unit tests and thousands of random programs run under ASan and UBSan in that mode. The heap-growth bound is
tested (`results/gc_bounded.txt`: a program that allocates 28x the first threshold in garbage keeps a 6 MB peak).

**Benchmarks.** Seven programs written three times (Tarn, Lua, Python) with identical output, checked on every
run: `fib`, `loops`, `strbuild`, `methods`, `bintrees`, `sieve`, `closures`. Sizes are in `bench/sizes.json` and
were fixed once so that the faster of Lua and CPython needs at least 0.5 s. The headline speedup is the geometric mean over
`fib loops strbuild methods bintrees` of `median(tarn-tw) / median(tarn)`. I did not use the Python reference
as the baseline: it is 50x slower than the C VM at small size (`results/bench_small.csv`), but that number is
the gap between C and Python, not between bytecode and tree-walking.

**The baseline `tarn-tw` is generous to the tree-walker, on purpose.** It is built on the same runtime as the
VM (same values, strings, tables, records, closures), so the ratio isolates what compiling buys. It is built
with the same compiler flags as the final VM, so it uses NaN-boxed values too, it never collects garbage (it
needs 0.5-0.6 GB at full size where the VM's peak heap on `bintrees` is 25 MB), and it shares the integer `%`,
number formatting and string hash fast paths. A naive tree-walker would lose by more.

**Optimization protocol.** Profile first (callgrind, valgrind 3.28, and an opcode and opcode-pair histogram
from a `TARN_STATS` build; gprof reported "no time accumulated" at the sizes it could handle), write the
hypothesis with the expected effect *before* measuring, change one thing per commit, keep every attempt in
`PERF_LOG.md` with its verdict. Three optimizations are compile-time toggles (computed goto, NaN-boxing, inline
caches) so the baseline stays reproducible and all eight combinations can be built and timed; three more live
in the shared runtime and are always on (integer fast path for `%`, hand-written digits in number formatting,
word-at-a-time string hash). Results are in the table above and in `PERF_LOG.md`.

| optimization | hypothesis (before) | measured | kept |
|---|---|---|---|
| computed goto | 5-15 % on cheap-opcode benchmarks | 1.02x marginal; 4-6 % on `fib`, `loops` | yes |
| NaN-boxing | 8-20 %, more on `sieve`, `bintrees` | 1.18x marginal; `sieve` 1.39x; `loops` 2.7 % slower alone | yes |
| inline cache for `GETF`/`SETF`/`INVOKE` | 10-20 % on `methods` | `methods` 1.32x marginal (-26.9 % alone) | yes |
| integer `%` | 20-30 % on `loops` | `loops` -64.6 % | yes |
| digits by hand in `fmt_num` | 15-25 % on `strbuild` | `strbuild` -34.6 % | yes |
| word-at-a-time hash | 10-20 % on `strbuild` | `strbuild` another -34 % | yes |

**Fuzzing.** Two libFuzzer targets built with ASan, UBSan and float-cast-overflow: `fuzz_compile` (input bytes
are a source file; every input is compiled and freed, inputs whose length is divisible by 4 compile in GC
stress mode so collections happen during compilation) and `fuzz_vm` (compile and run, with a step limit, a 64 MB
heap limit and output to `/dev/null`). Seeds are the golden programs and there is a 51-entry dictionary of Tarn
tokens. `-fork=2` on two cores. Details and exact counts: `results/fuzz.md`.

**Fuzzing result.** Two campaigns on the final code, both with `-fork=2` on cores 3 and 4 (`results/fuzz.md`, logs in
`results/fuzz/`, command `fuzz/run_fuzz.sh`): `fuzz_compile` 9,057 s wall = **5.03 CPU-hours**, 225 million
executions, 719 coverage points, 4,585 features; `fuzz_vm` 3,638 s wall = **2.02 CPU-hours**, 24.5 million
executions, 1,247 coverage points, 6,930 features. **0 crashes, 0 timeouts, 0 out-of-memory reports in either.**
With the two 5-minute smoke runs and the voided first `fuzz_vm` smoke run the total is **7.57 of the 8 CPU-hours**
allowed. Minimized corpora (`libFuzzer -merge=1`): 664 inputs / 514 KB for `fuzz_compile`, 947 inputs / 460 KB for
`fuzz_vm`. Replaying them once on a coverage build covers 92.6 % of the lines of `src/` (without `main.c`), and
together with the golden suite, unit tests and CLI runs 97.0 % of `src/` and `src/tw/` (`results/fuzz/coverage.txt`,
regenerated by `python tools/fuzz_report.py --minimize`, `--coverage` and without flags). `fuzz_compile` alone reaches
only the front end, 58.1 % of the lines of `src/`; that is by design, it never runs the VM.

I found no crash with the fuzzers, so there is no `tests/regress/fuzz_*` file and nothing to list as "found and
fixed". The bugs in this project were found by the differential tests and the golden suite (see below).

### What didn't work

Numbers are from `PERF_LOG.md`, `results/summary.md` and `PROGRESS.md`.

- **The bytecode VM is slower than my tree-walker on `loops` (0.79x) and level on `sieve` (0.97x).** In `loops`
  the VM runs 21 opcodes per inner iteration (6 for the loop increment, 4 for the test, `SETL POP` after each
  assignment) against about 12 node evaluations in the tree-walker. I found the cause from the opcode histogram and
  named the fix (fused compare-and-jump, increment-and-loop and `SETL_POP` instructions) but did not build it.
  Before the three toggles and the three profile-driven fixes the VM was only 1.13x faster than the tree-walker
  (0.73x to 1.49x).
- **Computed goto gave 1.02x, not the 5-15 % I wrote down.** The disassembly shows the toggle works (61 indirect
  jumps in the loop against 1 for the `switch`), but this CPU's indirect-branch predictor handles the shared
  `switch` jump well. On `sieve` the toggle alone measured 4.0 % slower, which is inside that benchmark's 10-15 %
  run-to-run spread, so I do not read it as an effect.
- **NaN-boxing made `loops` slower by 2.7 % when used alone** (ranges do not overlap): unboxing and re-boxing doubles
  for every `MUL`, `MOD` and `ADD` costs more than the halved stack traffic saves. The other six benchmarks gained
  11-28 %.
- **The inline cache did nothing for allocation-heavy code.** I expected 3-8 % on `bintrees`; alone it measured +3.2 %
  (slower) in a run whose min-max spread is 15-50 %, so I claim nothing either way. It is a 27-36 % win on `methods` and
  invisible elsewhere, as it should be.
- **The first ablation series was contaminated** (one variant's binary was rebuilt while the series ran) and I threw it
  away; the committed ablation is a clean rerun from the frozen final source.
- **gprof was useless.** At the sizes it could handle it printed "no time accumulated"; I used callgrind from conda-forge
  valgrind instead (`results/profile/`). The profiles were taken on the baseline VM and not repeated on the optimized
  builds.
- **The 50x number.** My first idea was to quote the speed-up over the Python reference. That measures C against Python,
  so I built `tarn-tw` and reworded the claim; it cost a whole extra interpreter (about 1,700 lines) and the honest
  figure is 36 times smaller.
- **A deviation from my own spec.** The spec said FNV-1a for string hashing; the profile put `string_intern` at 30 % of
  `strbuild`, so I replaced it with a word-at-a-time multiply-rotate hash (`strbuild` -34 % on top of the digits fix).
  The hash is internal and unobservable (equality is still a pointer compare, collisions still fall back to `memcmp`).
- **Bugs the tests found in my C code (fixed before the final numbers).** Differential testing found that the display
  form of a list that contains itself grows exponentially (now capped, error `display form too large`, a C-only limit)
  and that a program with 200 locals per frame at call depth 1000 overflowed the value stack (now 2^20 slots with a
  per-function `max_stack` computed by the compiler). The first smoke run of `fuzz_vm` reported two timeouts; both were
  the same input, an infinite allocating loop under `--gc-stress`, which took 12.5 s because every allocation marks the
  whole live set: a harness problem, fixed by a smaller step budget in stress mode, not a VM bug.
- **Dropped:** anything beyond `tarn-tw`, the VM and the reference (no register VM, no tail calls, no JIT).
- **The fuzzers found nothing, and the coverage curve explains why more hours did not help.** `fuzz_compile` reached
  719 coverage points after 276 s and never gained another one in the remaining 2.5 hours (the feature count rose
  from 4,140 to 4,585, which is new combinations of already-covered code). `fuzz_vm` gained its last point at 2,896 s of
  3,638. So the 7 CPU-hours bought confidence that the nesting limit, the error paths, the GC roots in the compiler and
  the stack bound hold, not new coverage; I count the hours because the claim is "no crashes in N hours", not because
  the last hours were productive. A grammar-aware generator (my `tools/gen_prog.py` already is one) reaches deeper
  states than byte mutation does; the differential runs on generated programs are what found the two real bugs above.

### Repository layout

```
LANGUAGE.md  docs/ERRORS.md  SPEC.md  DESIGN.md  PERF_LOG.md  PROGRESS.md
src/         lexer, Pratt compiler + emitter, chunk, VM, objects, GC, builtins, disassembler
src/tw/      the C tree-walker (tarn-tw)
ref/         the Python reference interpreter and its pytest suite
tests/       golden programs (tests/golden/*), regression tests, C unit tests (tests/c)
fuzz/        libFuzzer harnesses, dictionary, seeds, runner script
bench/       the seven benchmarks in Tarn, Lua and Python, bench/sizes.json
tools/       golden runner, program generator, differential tester, benchmark runner, profiler, report scripts
results/     every measured number (CSV, text, plots), results/fuzz/ for the fuzz logs
examples/    the language tour
```

## 3. Tech Stack, APIs, and Other Resources

- **Languages:** C (gnu11, built with clang 23.1.7 `-O2`), Python 3.11 (reference interpreter and tooling), shell and
  GNU make. The Mermaid diagram above is rendered by GitHub.
- **Tools:** libFuzzer, AddressSanitizer and UndefinedBehaviorSanitizer, llvm-cov (coverage), valgrind 3.28 (callgrind
  profiles), conda (`environment.yml`). Optional Python packages: pytest, numpy, matplotlib.
- **Comparison interpreters:** CPython 3.11.18 and Lua 5.5.0 run the same benchmark programs (`results/env.txt`).
- **External APIs:** none.
- **Datasets:** none. The golden programs, benchmark programs and random program generator are all my own, and the
  fuzz seeds are the golden programs; no data is downloaded or redistributed.
- **Prior work:** nothing is copied from Lox or from any book's code. Pratt parsing, upvalues, tri-colour marking,
  NaN-boxing and inline caches are ideas credited in `DESIGN.md`, which names Crafting Interpreters (Nystrom) as the
  source of ideas for Pratt parsing, upvalues, the tri-colour collector and NaN-boxing.

## 4. Getting Started: Setup and Running Instructions

Requirements: conda (or any environment with clang >= 18 incl. libFuzzer and llvm-cov, Python 3.11, GNU make,
Lua 5.5, valgrind; optional pytest, numpy, matplotlib). `environment.yml` lists them.

```
conda env create -f environment.yml && conda activate tarn
make                       # build/release/tarn (VM) and build/release/tarn-tw (tree-walker)
build/release/tarn examples/tour.tarn
make check                 # golden suite on ref, tarn, tarn-tw; C unit tests; pytest; GC bound; differential
                           # smoke; number-format checks (cores via CORES=3,4, JOBS=2)
make test-asan-stress      # ASan+UBSan builds with --gc-stress on the golden suite
make test-variants         # all 8 toggle combinations, also under ASan+UBSan
make cov                   # line coverage -> results/coverage.txt
python tools/difftest.py --n 20000 ref tarn       # random programs against the Python oracle
make fuzz-build && fuzz/run_fuzz.sh fuzz_compile 9000     # parser campaign, 2 cores, 2.5 h
fuzz/run_fuzz.sh fuzz_vm 3600                             # VM campaign, 2 cores, 1 h
python tools/fuzz_report.py --minimize && python tools/fuzz_report.py --coverage && python tools/fuzz_report.py
tools/run_all_bench.sh     # every timing CSV, summary.md and both plots; about an hour, pin to a quiet core
```

`make help` lists the targets. The Makefile takes the conda environment from `CONDA_PREFIX` (or `ENVDIR=...`);
`CORES` is the core set for tests and fuzzing. Do not run the benchmarks while a fuzz campaign runs.

## 5. How to Contribute and Report Issues

Open issues and pull requests at https://github.com/dangnguyenducanh/bytecode-interpreter. Before opening a pull
request, run the checks the repo already uses:

```
make check                 # golden suite on ref, tarn, tarn-tw; C unit tests; pytest; GC bound; differential smoke
make test-asan-stress      # ASan+UBSan builds with --gc-stress on the golden suite
make test-variants         # all 8 toggle combinations, also under ASan+UBSan
```

A change that alters behaviour needs a golden program under `tests/golden/` whose `.out` agrees with the Python
reference (`make bless` rewrites them from the reference; review the diff). Do not run the benchmarks while a fuzz
campaign runs.

## 6. Conclusion and License

Tarn shows what a bytecode VM buys over a fair tree-walker (about 1.4x, with a regression on tight loops), and that a
small interpreter can be checked end to end: two reference implementations that must agree byte for byte, a
collector tested under allocation stress, and fuzzing with a measured reach. The limits below are part of the result.

- **One core of a shared host.** The timing host ran at load average 27-46 from other users. Pinned medians of 7
  interleaved runs are stable to a few percent on most benchmarks, but `sieve` and `bintrees` have 10-15 % min-max
  spreads, and differences under about 4 % between two variants are not claims.
- **Doubles only.** Tarn has one numeric type. Lua and CPython use integers in `loops`, `sieve`, `closures`, `methods`
  and `fib`, so those rows are not like for like. In `strbuild` part (a) (`s = s + "x"` in a loop) Tarn and Lua copy
  the string each time, O(n^2), while CPython appends in place when the reference count is 1, O(n).
- **One machine, one compiler, one CPU family.** Computed goto and NaN-boxing results depend on the branch predictor
  and cache of this CPU (a 285K); they may differ elsewhere. `-O2` clang 23.1.7.
- **No Unicode** (strings are bytes), **no error recovery** (the first syntax error stops compilation), **no tail
  calls** (call depth limit 1000), **no modules**, no inheritance, no integer type, no incremental or generational GC
  (stop-the-world mark and sweep).
- **C-only limits** that the reference does not have: 256 locals and upvalues per function, 65,536 constants, 16-bit
  jump offsets, a value stack of 2^20 slots, a display form of at most 2^30 bytes (`DESIGN.md` 12.4, 12.7).
- **`tarn-tw` is not a production tree-walker.** It has no GC, so its memory use is not representative.
- **The fuzzing claim is about the fuzzer's reach**, not a proof: coverage of `src/` by the corpora is in
  `results/fuzz/coverage.txt`, and no fuzz run covers the golden suite's end-to-end behaviour (that is the
  differential test's job).

Next steps I named but did not build: fused compare-and-jump, increment-and-loop and `SETL_POP` instructions to fix
the `loops` regression, and a grammar-aware generator for the fuzzers (`tools/gen_prog.py` already is one for the
differential tests). Dropped: a register VM, tail calls and a JIT.

Licence: MIT, see `LICENSE`. The benchmark comparisons use CPython and Lua, which keep their own licences; neither is
redistributed in this repository.
