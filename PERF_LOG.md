# PERF_LOG

Performance work on the Tarn VM, in the order I did it. Every entry has a hypothesis written **before** the change was measured,
the profile evidence it rests on, the change, a before/after table, and a verdict. Entries that did not help stay in.

## Method

- Benchmarks: `bench/{tarn,lua,py}/NAME.*` (seven programs, same algorithm in three languages, identical output checked on every run),
  sizes in `bench/sizes.json` (`full`: the faster of Lua and CPython takes at least 0.5 s). Runner `tools/bench.py`.
- Protocol: pinned to one core with `taskset -c 3`, one discarded warm-up run per implementation, 7 timed runs per implementation,
  interleaved (round robin, rotating order), median with min-max, CPU time from `wait4`, load average read before and after each
  benchmark and written next to the numbers. The host is shared and runs at load 30-40 from other users; the pinned core is
  quiet enough that min-max stays within a few percent, but only ratios of medians from one interleaved series are claims.
- Machine and versions: `results/env.txt` (Intel Core Ultra 9 285K, clang 23.1.7 `-O2`, CPython 3.11.18, Lua 5.5.0).
- Language gap: Tarn numbers are doubles; Lua and CPython use integers in `loops`, `sieve`, `closures`, `methods`, `fib`.
  In `strbuild` part (a) CPython appends in place (reference count 1), Lua and Tarn copy.
- Profiling (SPEC D16): callgrind from conda-forge valgrind 3.28 works on this CPU, so gprof was not needed
  (gprof's flat profile says "no time accumulated" at the sizes callgrind can handle). `tools/profile.py` writes
  `results/profile/callgrind_NAME.txt` (instructions executed, `Ir`, per function) and `results/profile/opcodes_NAME.txt`
  (opcode and opcode-pair counts from the `TARN_STATS` build) for every benchmark at the tiny `profile` size.

## Baseline (before any optimization)

`results/bench_baseline_full.csv` (command: `python tools/bench.py --size full --impls tarn-base,cpython,lua --runs 7 --out results/bench_baseline_full`).
`tarn-base` is the VM of Step 2 with all three toggles off (16-byte values, `switch` dispatch, hash lookups).

| benchmark | tarn baseline (s) | CPython 3.11 (s) | Lua 5.5 (s) | tarn / CPython | tarn / Lua | load (before -> after) |
|---|---|---|---|---|---|---|
| fib | 1.129 (1.099-1.172) | 1.385 (1.349-1.462) | 0.743 (0.729-0.771) | 0.82 | 1.52 | 36.4 -> 36.2 |
| loops | 5.404 (5.370-5.485) | 1.414 (1.405-1.448) | 0.473 (0.468-0.477) | 3.82 | 11.43 | 34.8 -> 33.6 |
| strbuild | 1.177 (1.160-1.184) | 0.505 (0.488-0.541) | 0.495 (0.493-0.510) | 2.33 | 2.38 | 33.6 -> 31.6 |
| methods | 0.818 (0.804-0.839) | 0.844 (0.832-0.915) | 0.916 (0.886-1.005) | 0.97 | 0.89 | 31.6 -> 33.4 |
| bintrees | 1.119 (1.015-1.332) | 1.982 (1.667-2.231) | 1.104 (1.016-1.208) | 0.56 | 1.01 | 33.6 -> 36.1 |
| sieve | 1.739 (1.677-1.748) | 1.088 (1.067-1.110) | 0.500 (0.481-0.534) | 1.60 | 3.48 | 36.4 -> 35.1 |
| closures | 1.476 (1.474-1.506) | 1.587 (1.573-1.634) | 0.626 (0.593-0.705) | 0.93 | 2.36 | 35.1 -> 31.9 |

Reading: the baseline is already as fast as CPython or faster on call- and allocation-heavy code (`fib`, `methods`, `bintrees`,
`closures`), and slower on arithmetic loops (`loops` 3.8x CPython, 11x Lua), on list indexing (`sieve`) and on string building.

## What the profile says (tiny sizes, `results/profile/`)

- `fib`: 11 opcodes per call; `GETL` 22.7 %, `CONST` 18.2 %, then `GETG`, `CALL`, `RET`, `LT`, `JMPF_POP`, `SUB` 9.1 % each. About 85 % of the
  instructions retired are inside `run()` itself (callgrind: `vm_interpret` 83.6 % of `Ir`), `call_value` 15.8 %. So dispatch and value traffic dominate.
- `loops`: `fmod` is 23.1 % of all instructions (`MOD` is 4.7 % of the opcodes). `GETL` 33 % of the opcodes.
- `strbuild`: `string_intern` 29.9 % (hashing and comparing the long concatenation results), `__printf_fp_l` plus `vfprintf` plus `hack_digit` 26.5 %
  (`str(i % 100)` goes through `snprintf("%.0f")`).
- `methods`: `GETF` 15.2 % of the opcodes, `table_get` 9.4 % of the instructions, `malloc`/`free` about 12 %.
- `bintrees`: `GETF` 7.9 %, `call_value` 12.7 %, `malloc`/`free` about 14 %, the collector 574 ms of a 1.4 s run at full size (`--stats`).

## Entries

Each of the three toggles lives in its own commit and is a compile-time switch in `src/config.h`; `make` builds the 8 ablation variants into `build/NAME/`.
