# PROGRESS

## Status
- [x] SPEC.md written (spec step). Build steps 1-4 defined in SPEC.md "Build steps".
- [x] Step 1: language, Python reference, golden tests (M1-M3): done, see "Step 1 report" below
- [x] Step 2: C VM, GC, sanitizers, fuzz harnesses (M4-M6 harness): done, see "Step 2 report" below
- [ ] Step 3: benchmarks, optimizations, tarn-tw (M7-M8)
- [ ] Step 4: fuzz campaign, README (M6 campaign, M9)

## Host checks done while writing the spec
- swecy: clang 23.1.7 (libFuzzer + ASan + UBSan work, planted-bug fuzz test found in <1 s), llvm-cov/llvm-profdata work, Lua 5.5.0, Python 3.11.18 with numpy/matplotlib/pytest.
- CPU: Intel Core Ultra 9 285K, 48-bit virtual addresses (NaN-boxing safe). Host load average 27-41 during checks.
- Sanity timings (core 3, fib(32), load ~27): Lua 5.5 0.07 s, CPython 3.11 0.13 s; so the `full` benchmark sizes must be about 4-8x larger than a first guess.
- Reachable: conda-forge, PyPI, lua.org, craftinginterpreters.com, llvm.org, gcc.gnu.org. valgrind 3.28 exists on conda-forge. No perf; gprof exists.

## Decisions
Full table with reasons is SPEC.md section 2 (D1-D20). Summary:
1. Language "Tarn" (`.tarn`); own feature = `match` patterns; records with fixed fields and methods (no inheritance); single double number type.
2. First syntax error only, exit 65 / 70 runtime; on-demand lexer with one-token lookahead in all front ends; nesting limit 200, call depth 1000.
3. Globals resolved to slots at compile time; inline-cache key is a monotonic shape id, not a pointer.
4. Python tree-walker is the oracle; a C tree-walker `tarn-tw` (shared runtime, GC off) is added so [X] compares like with like; dropped and [X] reworded if not finished by end of Step 3.
5. Optimizations are compile-time toggles (NaN-boxing, computed goto, inline cache) with an 8-variant ablation.
6. Fuzz budget 7.33 CPU-h planned of 8 (smoke 0.33, parser 5, VM 2) plus 0.67 reserve; parser fuzzing counts as [H] only for the last clean run on final code.
7. Baselines: swecy CPython 3.11.18 and Lua 5.5.0 (PUC, conda-forge).
8. Plain Makefile build; profiling with callgrind if it runs on this CPU, else gprof plus an opcode histogram.

## Step 1 report (language, Python reference, golden tests; M1-M3)

### What was built
- M1: `LANGUAGE.md` (60 lines, <= 100 columns), `docs/ERRORS.md` (every message once, with where it is reported; a pytest checks that the file and the reference sources contain exactly the same messages), `DESIGN.md` first draft (why / alternative / trade-off per component, plus the evaluation-order contract).
- M2: `ref/tarn_ref/` = `lexer.py` (on-demand, one-token lookahead), `parser.py` (Pratt rule table, same structure and depth counter the C compiler will have, scope resolution during parsing), `nodes.py`, `interp.py` (tree-walker), `values.py` (display form, equality), `main.py` (CLI, big-stack thread, latin-1 I/O). Standard library only.
- M3: 277 golden programs in `tests/golden/<area>/` (lexer 20, expressions 25, statements 20, functions 25, records 21, match 25, builtins 24, syntax_errors 40, runtime_errors 36, gc 10, algorithms 11, limits 20), `tools/run_golden.py` (runner for any implementation and `--bless`), `tools/gen_prog.py` (random terminating programs, `--report`), `tools/difftest.py`, `tools/fmt_check.py` (Python side), `tools/impls.py`, `Makefile`, `ref/tests` (89 pytest tests).

### Commands and measured numbers (host load average 30-38 during all runs, cores 3-4)
- `make test` = `python tools/run_golden.py ref` -> **277/277 passed** (about 5 s for the whole suite on 2 workers) and `python -m pytest -q ref/tests` -> **89 passed**.
- `make check` (test + `difftest --n 200 ref ref` + `fmt_check --selfcheck 100000`) is green.
- Reference speed sanity, `make ref-sanity` -> `results/ref_sanity.txt`: fib(22) = 17711 in **median 0.10 s** (min 0.09, max 0.17, 5 runs, load 38; python 3.11.18). fib(25) (242 785 calls) takes 0.39 s, so about 1.5 us per Tarn call: the oracle is fast enough for `small` benchmark sizes.
- `python tools/gen_prog.py --report --n 5000 --write tools/GEN_COVERAGE.md`: all 87 grammar productions and pattern forms are produced at least 100 times (smallest: `builtin_pop` 586, `pat_rec` 723, `rec_decl_empty` 523 counted on the parsed AST; the table says which rows are counted on the AST and which on generator counters). 6 % of programs end in a deliberate runtime error and 6 % carry one mutated character (syntax-error paths).
- `python tools/difftest.py --n 1000 ref ref --log results/difftest.txt`: 1000 identical (exit 0: 869, 65: 47, 70: 84), 0 mismatches, 0 timeouts (smoke of the tool; the real C comparison is Step 2).
- `python tools/fmt_check.py --selfcheck 1000000` -> 0 failures (round trip, integer form below 1e15, shortest digit count); `results/fmt_python.md5` holds the md5 of the first 10^6 `--emit` lines so Step 2 can compare the C side without a 30 MB file in git.
- Depth limits (golden `limits/`, pytest `test_limits.py`): 198 nested parentheses in an initializer compile, 199 fail with `nesting too deep`; 100 nested blocks compile, 101 fail; 197 nested list patterns compile, 198 fail; 194 `else if` branches compile, 195 fail; call depth 1000 works, 1001 is `stack overflow` (also for mutual recursion and method calls); 255 parameters/arguments work, 256 are compile errors.
- Mutation check of the suite: 5 deliberate bugs put into `ref` one at a time (python `%` instead of fmod, nesting limit 201, `bool == num`, one environment shared by all `for` iterations, call-depth off by one) each made 2 to 41 golden tests fail; then restored (277/277).

### Review of the blessed outputs
Every `.out`/`.err` was produced by `make bless` and then read against its program: arithmetic by hand where the program has a known answer (fib(30) = 832040, 168 primes below 1000, 92 solutions of 8 queens and the first solution [0,4,7,5,2,6,1,3], 2^10 - 1 hanoi moves, 120 permutations, Pascal row 10, ackermann(3,3) = 61, gcd(1071,462) = 21, Collatz 97/118, Euler 1 = 233168, digit sums 26/27), evaluation order and error lines by tracing the program. Two wrong expectations of mine were found and fixed in the program (not in the output): `match/04` claimed a list pattern was unreachable, `builtins/11` reversed a string the wrong way round.

### Decisions (additions to SPEC section 2; D1-D20 stand)
| # | Decision | Reason |
|---|----------|--------|
| D21 | `fn` at the start of a statement is always a declaration and needs a name; an expression statement cannot start with an anonymous function (`expected function name`). Anonymous functions are fine everywhere else, e.g. `let f = fn() {};`, `print(fn(x){...}(1))`. | One-token lookahead cannot tell `fn name(` from `fn (` after consuming `fn` without a second lookahead token; the single-pass C compiler would need the same restriction. |
| D22 | Parameters and the function body share one scope (`let a` for a parameter `a` is a redeclaration error); a `for` loop variable has its own scope and the body block is nested inside it, a match arm's bindings have their own scope and the arm block is nested inside it. | Matches how a single-pass compiler lays out slots (SPEC 4.2); shadowing a loop variable inside the body is allowed. |
| D23 | Nesting counter increments on entry of `parse_precedence`, `declaration`, `statement`, `pattern`; error `nesting too deep` at the current token when it exceeds 200. | Makes `else if` chains and blocks count (they recurse); the exact boundaries are golden tests. |
| D24 | Error messages not listed in SPEC 3.3 were fixed in `docs/ERRORS.md` (operator type errors, `'return' outside of a function`, `'break' outside of a loop`, duplicate parameter, `can't have more than 255 ...`, `'..' must be the last element ...` reported at the comma, lexer error texts). | The SPEC says ERRORS.md is written in M1 and frozen. |
| D25 | Runtime error lines: `for` header errors use the `for` token's line, `no match arm matched` the `match` token's, record-pattern errors the pattern name's, builtin errors the `(` of the call, method-call errors the `.`. Method frames are named by the method name. | D19 extended to constructs without an operator token. |
| D26 | A record pattern checks `Name` is a record and the arity matches *before* looking at the subject; `stack overflow` is checked after the arity check; `%` checks zero divisor before finiteness. | Matches the order of the planned bytecode (REC_TEST pops both then errors; CALL checks arity then pushes the frame). |
| D27 | Display nesting: the outermost container is level 0; a list or instance at level 17 or deeper prints `...`. | Defines "deeper than 16" exactly. |
| D28 | List and record patterns accept at most 255 sub-patterns (`can't have more than 255 patterns in one list or record pattern`). | The planned `LEN_EQ`/`REC_TEST` operands are u8; making it a language rule keeps both implementations identical. |
| D29 | The end-of-input token is on the line after the last newline; a NUL byte in the source is an ordinary unexpected byte (the C lexer must use an end pointer, not a terminator). | Pinned by golden tests `syntax_errors/05`, `31` and `lexer/16`. |
| D30 | `print`'s arity range 0..255 never fails (255 is the call-argument limit), so natives report arity errors with the single `expected %d arguments but got %d` text. | One message template for all arity errors. |

### Problems and notes
- The shared `~/.local` site-packages breaks `pytest` plugin loading unless `PYTHONNOUSERSITE=1` is set; the Makefile exports it.
- The host runs at load 30-38, so timings are only sanity numbers; no benchmark was run in this step.
- Nothing is running in the background; no jobs are left behind.

## Step 2 report (C VM, GC, sanitizers, fuzz harnesses; M4, M5, M6 harness)

### What was built
- M4: `src/` = lexer, Pratt compiler fused with a single-pass emitter, stack VM with call frames, closures and upvalues, records with methods, lists, `match`, the 12 natives, disassembler and instruction trace (`--dis`, `--trace`), CLI (`tarn [--dis] [--trace] [--gc-stress] [--gc-log] [--stats] [--heap-limit-mb N] FILE`). Baseline representation: 16-byte tagged values, `switch` dispatch, hash lookups; the inline-cache operands are emitted but unused. Every source file starts with a header comment.
- M5: mark-and-sweep collector with a weak intern table, `--gc-stress`, `--gc-log`, `--stats`, heap limit; `tests/c/unit.c` (2691 checks: tables, interning, line table, number formatting, lexer, random object graphs with cycles, weak string table, bounded heap, shape ids, heap-limit unwind, whole programs); `tools/gc_check.py`; `tests/regress/shape_id_01` (D18).
- M6 harness: `fuzz/fuzz_compile.c`, `fuzz/fuzz_vm.c`, `fuzz/tarn.dict` (51 entries), `fuzz/seeds/` (274 golden programs, 1.1 MB), `fuzz/run_fuzz.sh`, `make fuzz-build`.
- Makefile variants `release`, `debug`, `asan` (ASan+UBSan), `cov`, `fuzz`; targets `test`, `test-asan-stress`, `gc-check`, `check`, `cov`, `fuzz-build`.

### Commands and measured numbers (host load average 41-44 during these runs, cores 3-4)
- `make test`: golden suite **279/279 on `ref` and 279/279 on `tarn`** (the 277 of Step 1, plus `limits/21_deep_calls_many_locals` and `tests/regress/shape_id_01`), 2691 unit checks, 0 failures in release, release `--stress`, ASan+UBSan and ASan+UBSan `--stress`; pytest 89 passed.
- `make test-asan-stress` (ASan+UBSan build with `--gc-stress`, collection before every allocation): **279/279 passed, 0 sanitizer reports**.
- `make check`: green (test, `gc-check`, difftest smoke 200, fmt selfcheck 100000, C-vs-Python number format).
- `make fmt-c`: the C display form of the 10^6 doubles of `fmt_check --emit` has md5 5d5336176513dd99af51493f4b77f3a1, equal to `results/fmt_python.md5`.
- `make gc-check` -> `results/gc_bounded.txt`: a program that allocates 34.8x the first `next_gc` in garbage: 21 collections, 36.5 MB freed, peak heap 9.5 MB, heap at exit 7.6 MB -> bounded.
- `make cov` -> `results/coverage.txt`: line coverage of `src/` by golden suite + unit tests + CLI invocations **96.2 %** (98 of 2605 lines missed; regions 93.8 %, branches 86.7 %); the lowest file is `main.c` at 86.5 %. The minimum was 85 %.
- Differential testing (`tools/difftest.py`, lines in `results/difftest.txt`): `ref` vs `tarn` seeds 0..999 identical; seeds 1000..20999: 19999 identical, 0 mismatches, 1 timeout; that one (seed 5783) prints 65 MB and takes the Python oracle 21 s, so the tool now repeats a timed-out program once with a 6x limit, and it agrees (identical). Total **21 000 programs, 0 mismatches**. In addition `ref` vs `tarn-asan-stress` seeds 30000..33499: 3500 identical, 0 mismatches, 0 timeouts. Exit codes over the 20 000-program run: 0 for 17590, 65 for 814, 70 for 1595.
- Fuzz smoke (counts toward the 8 CPU-hour budget; 2 cores each, `fuzz/run_fuzz.sh`, seeds = golden programs, dictionary on): `fuzz_compile` 313 s wall = 0.174 CPU-h, about 8.2 million executions, `cov` 714, `ft` 4104, corpus 802, **0 crashes**; `fuzz_vm` 315 s wall = 0.175 CPU-h, about 4.6 million executions, `cov` 1178, `ft` 6495, corpus 1057, **0 crashes** (second run, after the harness fix below; the first `fuzz_vm` run of 300 s = 0.167 CPU-h is counted too). Smoke total 0.516 CPU-h, so 0.35 of the 0.67 reserve is gone; campaigns in Step 4 must plan for 7.33 + 0.17 = 7.5 h, still under 8 h.

### Findings
- The first `fuzz_vm` smoke reported 2 `timeout` artifacts (5 s limit). Both were the same program: `while n < 3 { push(fs, fn() {...}); }` (an infinite loop that keeps allocating). Cause: harness, not VM. In stress mode every allocation runs a collection that marks all live objects, so 200000 steps with a growing live set take 12.5 s under ASan. Fix in `fuzz_vm.c`: `max_steps = 20000` when `gc_stress`, 200000 otherwise; the two reproducers now run in 0.17 s. They are not VM crashes, so there is no regression test; they were moved to `private/crashes_triaged/`.
- `fuzz_vm` found no real VM bug in 4.6 million executions; two earlier differential findings were already fixed before this report and live in the commits: display form of a self-containing list has exponential size (`display form too large` at 2^30 bytes, C-only limit, D-note in DESIGN 12.7), and the value stack was enlarged to 2^20 slots after the 200-locals-at-depth-1000 case (DESIGN 12.4).

### Decisions (additions)
| # | Decision | Reason |
|---|----------|--------|
| D31 | C-only limits: value stack 2^20 slots (`stack overflow`), display form of one value 2^30 bytes (`display form too large`), `--heap-limit-mb`; `ObjFunction.max_stack` computed by the compiler so the run loop never checks `sp`. | The reference has no such limits; the generator never produces programs near them, and DESIGN 12.4 and 12.7 say so. |
| D32 | `fuzz_vm` runs 20000 steps in gc-stress mode and 200000 otherwise. | Quadratic cost of stress mode on a growing live set (finding above). |
| D33 | `difftest` repeats a timed-out program once with a 6x limit and prints which side timed out. | A slow oracle is a generator/limit issue, a slow `tarn` would be a VM bug; both must be visible. |
| D34 | Differential testing also runs against the ASan+stress build (3500 programs). | The 20 000 release runs do not exercise the GC-root rules; stress mode does. |

### Notes
- Nothing is running in the background; the fuzz corpora (`corpora/`, 1057 and 802 files), logs and `private/` are gitignored. Step 3 must not time anything while a fuzz job runs on cores 3-4 (none is left).
- Not done in this step by design: benchmarks, optimizations, `tarn-tw`, README.
