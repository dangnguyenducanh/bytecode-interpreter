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
`tarn-base` in this table is the VM exactly as Step 2 left it (16-byte values, `switch` dispatch, hash lookups, `fmod`, byte-wise FNV hash). In the ablation tables below "none" means the three toggles off but the always-on entries 4-6 in, so it is faster than this baseline on `loops` and `strbuild`.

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

### 2. NaN-boxing (`TARN_NANBOX=1`)

**Hypothesis (written before measuring).** A baseline value is 16 bytes (4-byte tag, padding, 8-byte payload); every `GETL`, `PUSH` and `POP` moves two words
and every list slot, instance field, global and stack slot costs twice the cache footprint. A NaN-boxed value is one `uint64_t` (doubles stored as themselves,
tags and pointers in the unused NaN payload, as in SpiderMonkey and JavaScriptCore; Crafting Interpreters ch. 30). I expect 8-20 % on the stack-heavy numeric
benchmarks (`fib`, `loops`, `closures`), a larger gain on `sieve` (a 15M-element list is 240 MB with 16-byte values, 120 MB boxed, and the loop is
memory-bound) and on `bintrees` (instances shrink from 24+8+8+2x16 = 72 to 56 bytes, so `malloc` rounds 80 to 64). The type checks become mask-and-compare
instead of a tag load, which should cost nothing measurable. I expect no regression anywhere; `values_equal` gets one more branch for numbers.

**Evidence.** `GETL` is 22-35 % of the executed opcodes in every benchmark (`results/profile/opcodes_*.txt`), `sieve` executes 19 M opcodes on a 300 k list,
and the callgrind profile of `bintrees` shows `malloc`/`free` plus `new_instance` at about 17 % of the instructions.

**Change.** `src/value.h` has both representations behind `TARN_NANBOX`; nothing else in the runtime touches a field of `Value`
(`builtins.c` and `object.c` switched from `v.type` to `value_type(v)`). `QNAN = 0x7ffc000000000000`, nil/false/true/undefined are `QNAN | 1..4`, an object is
`SIGN_BIT | QNAN | pointer`. `NUM_VAL` copies bits with `memcpy` (no aliasing problem, one `movq`). `values_equal` compares numbers as doubles (`nan != nan`, `0 == -0`)
and everything else as bits. `reallocate()` aborts if a pointer does not fit in 48 bits. A NaN produced by arithmetic is the default NaN (`0x7ff8...` or `0xfff8...`,
bit 50 clear), which is never mistaken for a tag; Tarn has no way to make a NaN with a payload (checked in `tests/c/unit.c`, `test_values`, on 0/0, inf-inf, inf*0,
fmod(inf, x), sqrt(-1) and their negations).

**Tests.** 2756 unit checks pass on `nanbox` and on the ASan+UBSan build with and without `--stress`; the golden suite passes 279/279 on `build/nanbox` and under
ASan+UBSan with `--gc-stress` (`build/asan_nanbox`).

**Result and verdict.** See "Results" and "Verdicts" below.

### 3. Inline caching for `GETF`, `SETF` and `INVOKE` (`TARN_INLINE_CACHE=1`)

**Hypothesis (written before measuring).** Every field read or method call does a hash lookup (`table_get`: hash, probe, pointer compare, plus the loads of the
table header) and a second lookup for `INVOKE` when the name is a field. Records have fixed shapes, so a per-site cache `{shape_id, field number or method}` turns that
into one compare of the instance's record shape against the site's. Monomorphic caches only (Deutsch and Schiffman 1984; Holzle, Chambers, Ungar 1991): a site that sees
two shapes misses and re-fills, which costs one lookup more than the baseline. I expect 10-20 % on `methods` (which executes 3 `INVOKE` and 8 `GETF` per iteration),
3-8 % on `bintrees` (2 `GETF` per node visited, but `malloc`, `free` and the collector dominate), and nothing on `fib`, `loops`, `sieve`, `closures`, `strbuild`
(no property access) except noise and a slightly larger `ObjFunction`.

**Evidence.** `methods` profile: `GETF` is 15.2 % of the executed opcodes and `INVOKE` 4.5 %; `table_get` alone is 9.4 % of all instructions and `find_entry`
is inlined into it. `bintrees`: `GETF` 7.9 % of the opcodes.

**Change.** The key is the monotonic `shape_id` of the record (D18), not its address: a freed record's address can be reused by a new one, a shape id never is
(32-bit counter, one per `rec` declaration executed; 4 billion declarations would be needed to wrap it). `ObjFunction.ics` is an array of `ic_count`
entries allocated by the compiler when the function ends (zero = empty, shape ids start at 1); the operand of `GETF`/`SETF`/`INVOKE` that the compiler
already emitted in Step 2 indexes it. A hit never touches the constant table or the hash tables; a miss does the old lookup and fills the entry; errors are
never cached. The cache holds an unmarked `ObjClosure*`: it is only used when the instance's record has that shape id, and that record owns the closure
(methods are only added while the declaration executes, before any instance exists), so the closure is alive whenever it is used.

**Tests.** Five new golden programs (`records/22`-`26`): a site that sees two records with the same field names in different orders, writes and calls through a site that alternates
between a field holding a function and a method of the same name, records declared in a loop (new shape, same layout, closures capturing different variables, GC pressure),
and errors reported after a cached hit. A deliberate bug (the hit test ignoring the shape id) makes three of them fail. Golden 284/284 on `base`, `ic`, `all` and on the ASan+UBSan
`--gc-stress` build of `all`; unit tests pass in all four modes.

**Result and verdict.** See "Results" and "Verdicts" below.

## Optimizations beyond the three toggles (always on, shared runtime)

The profile pointed at three costs that are not about dispatch, value representation or property access. They sit in code that the VM and `tarn-tw`
share (`value.h`, `object.c`), so they speed both up and do not change the `tarn-tw / tarn` ratio. They are not toggles: each is measured as
before/after on the final VM (all three toggles on) on the benchmark that exercises it.

### 4. Integer fast path for `%` (`tarn_fmod` in `value.h`)

**Hypothesis (before measuring).** `fmod` is 23.1 % of the instructions retired by `loops` (callgrind), and `loops` is the one benchmark where Tarn is 11x slower than Lua.
`fmod` on doubles is a long generic routine; when both operands are integers below 2^53 the exact result is the integer remainder (`int64_t %`, one `idiv`), which is
about ten times cheaper. I expect `loops` to drop by 20-30 % and nothing else to change except `methods` and `closures` (they take `% 1000003` once per iteration, so a few percent).

**Change.** `tarn_fmod(a, b)` checks `|a|, |b| < 2^53` and that both convert to `int64_t` and back unchanged, then returns `(double)(ia % ib)` (with the sign of a zero result kept: `-4 % 2` is `-0`, as with `fmod`);
everything else (fractions, large values) falls back to `fmod`. Callers have already rejected `b == 0` and non-finite operands. The VM and `tarn-tw` both call it.
`tests/c/unit.c` (`test_fmod`) compares it with `fmod` bit for bit on 400 special pairs and 200 000 pseudo-random pairs (negative, fractional, near 2^53, huge).

**Result and verdict.** See "Results" and "Verdicts" below.

### 5. Digits by hand for integral numbers in `fmt_num`

**Hypothesis (before measuring).** `str(i % 100)` in `strbuild` part (b) prints a small integer through `snprintf("%.0f")`; callgrind puts `__printf_fp_l`, `vfprintf` and `hack_digit` at 26.5 % of the
instructions of the whole benchmark (part (b) runs 7 million times at `full` size). Printing the digits of an `int64_t` by hand cannot be slower than the generic floating-point printer. I expect
`strbuild` to drop by 15-25 %; nothing else prints numbers in a loop.

**Change.** `fmt_num` (`src/value.c`): the integral case below 1e15 converts to `int64_t` and writes the decimal digits directly (the output is defined as "the integer", so it is identical to `%.0f` there).
`tests/c/unit.c` compares it with `snprintf("%.0f")` on 200 000 integers (small, large, negative); `make fmt-c` still gives the md5 of the Python side on 10^6 doubles.

**Result and verdict.** See "Results" and "Verdicts" below.

### 6. Word-at-a-time string hash (replaces FNV-1a)

**Hypothesis (before measuring).** `string_intern` is 29.9 % of the instructions of `strbuild` (callgrind), and in wall time more, because FNV-1a is a chain of one `xor` and one 32-bit `imul` per byte
(about 4 cycles per byte, no instruction-level parallelism). `s = s + "x"` interns a new string as long as the old one on every step, so part (a) hashes O(n^2) bytes (450 MB at `full` size, n = 30000).
Mixing 8 bytes per step (multiply, rotate, multiply; length mixed in first; murmur-style final avalanche so the low bits that index the tables depend on every byte) should cut that cost by about 4x and
`strbuild` by 10-20 %. It does not change anything observable (the hash is internal), but it deviates from SPEC 4.1/5.5, which name FNV-1a: recorded as decision D36 in PROGRESS.md.

**Change.** `hash_bytes` in `src/object.c`; `tests/c/unit.c` has a spread test (numbered keys, long keys that differ in one byte: longest bucket at load factor 1/2 must stay at 12 or less).

**Result and verdict.** See "Results" and "Verdicts" below.


## Results

All tables below are copied from `results/summary.md` (generated by `python tools/summary.py` from the CSV files; the series are
`tools/run_all_bench.sh`: ablation, main table, small sizes, commit-by-commit series; run on core 3 of the shared host, load average
27-46 from other users, 7 interleaved runs per cell). Medians; min-max are in the CSV files. Differences under 3-4 % between two variants are inside the run-to-run
noise of the allocation-heavy benchmarks (`sieve`, `bintrees`: min-max spans of 10-15 % in the CSV) and should not be read as effects.

### Ablation table (size `full`, final code, the eight combinations of the three toggles)

Cells: median seconds and change against `none` (negative = faster).

| toggles | fib | loops | strbuild | methods | bintrees | sieve | closures | geomean change |
|---|---|---|---|---|---|---|---|---|
| none | 1.134 (+0.0%) | 2.118 (+0.0%) | 0.539 (+0.0%) | 0.770 (+0.0%) | 0.986 (+0.0%) | 1.734 (+0.0%) | 1.431 (+0.0%) | +0.0% |
| goto | 1.066 (-5.9%) | 2.026 (-4.3%) | 0.536 (-0.5%) | 0.767 (-0.4%) | 0.957 (-2.9%) | 1.804 (+4.0%) | 1.412 (-1.4%) | -1.7% |
| nanbox | 1.007 (-11.1%) | 2.175 (+2.7%) | 0.458 (-15.0%) | 0.626 (-18.7%) | 0.853 (-13.5%) | 1.248 (-28.0%) | 1.153 (-19.5%) | -15.2% |
| ic | 1.135 (+0.1%) | 2.150 (+1.5%) | 0.538 (-0.1%) | 0.563 (-26.9%) | 1.018 (+3.2%) | 1.772 (+2.1%) | 1.435 (+0.3%) | -3.4% |
| goto+nanbox | 0.991 (-12.6%) | 1.982 (-6.4%) | 0.439 (-18.4%) | 0.618 (-19.8%) | 0.890 (-9.7%) | 1.275 (-26.5%) | 1.124 (-21.4%) | -16.7% |
| goto+ic | 1.086 (-4.2%) | 2.041 (-3.6%) | 0.535 (-0.6%) | 0.551 (-28.5%) | 0.944 (-4.2%) | 1.714 (-1.2%) | 1.407 (-1.7%) | -6.8% |
| nanbox+ic | 1.013 (-10.7%) | 2.152 (+1.6%) | 0.463 (-14.1%) | 0.487 (-36.8%) | 0.786 (-20.3%) | 1.261 (-27.3%) | 1.142 (-20.2%) | -19.1% |
| all | 0.992 (-12.5%) | 1.956 (-7.6%) | 0.457 (-15.2%) | 0.496 (-35.6%) | 0.817 (-17.2%) | 1.280 (-26.2%) | 1.125 (-21.4%) | -19.9% |

Marginal effect of each toggle (geometric mean over the seven benchmarks of median(without) / median(with), averaged over the four combinations of the other two toggles; above 1 = the toggle helps):

| toggle | fib | loops | strbuild | methods | bintrees | sieve | closures | geomean |
|---|---|---|---|---|---|---|---|---|
| goto | 1.036x | 1.074x | 1.016x | 1.005x | 1.006x | 0.990x | 1.018x | 1.020x |
| nanbox | 1.104x | 1.009x | 1.182x | 1.184x | 1.168x | 1.387x | 1.251x | 1.179x |
| ic | 0.993x | 1.000x | 0.988x | 1.322x | 1.038x | 1.004x | 1.002x | 1.045x |

All three on against all three off: geometric mean speedup **1.25x** over the seven benchmarks.


### Extra optimizations (entries 4-6), final VM, size `full`

| stage (commit) | fib | loops | strbuild | methods | closures |
|---|---|---|---|---|---|
| before (a6d96db) | 0.988 (+0.0%) | 5.558 (+0.0%) | 1.077 (+0.0%) | 0.536 (+0.0%) | 1.206 (+0.0%) |
| fmod (515935a) | 0.992 (+0.3%) | 1.969 (-64.6%) | 1.070 (-0.6%) | 0.490 (-8.5%) | 1.120 (-7.1%) |
| fmt (ff942db) | 0.985 (-0.3%) | 1.980 (-64.4%) | 0.704 (-34.6%) | 0.491 (-8.3%) | 1.121 (-7.0%) |
| hash (93040a5) | 0.996 (+0.8%) | 1.982 (-64.3%) | 0.461 (-57.2%) | 0.493 (-8.1%) | 1.115 (-7.5%) |

Percentages are against the `before` stage (the final VM at the inline-cache commit).


### tarn (final) against tarn-tw

Geometric mean over the five required benchmarks of median(tarn-tw) / median(tarn): **1.38x**; min-max across the five: 0.79x (loops) to 2.09x (methods).

| benchmark | tarn-tw s | tarn s | ratio |
|---|---|---|---|
| fib | 1.659 | 0.982 | 1.69x |
| loops | 1.543 | 1.959 | 0.79x |
| strbuild | 0.734 | 0.456 | 1.61x |
| methods | 1.036 | 0.495 | 2.09x |
| bintrees | 0.847 | 0.748 | 1.13x |

For reference, the baseline VM (all toggles off, no extra optimizations beyond entries 4-6, which are always on) against tarn-tw: geometric mean 1.13x (0.73x to 1.49x).

Over all seven benchmarks: geometric mean 1.28x.


## Verdicts

1. **Computed goto: small win, kept.** Marginal effect (geometric mean over seven benchmarks) 1.02x; 4-6 % on `fib` and `loops` (tight ranges, not overlapping),
   nothing measurable elsewhere. It is far below my hypothesis of 5-15 % on the cheap-opcode benchmarks: this CPU (Intel Core Ultra 9 285K, strong indirect-branch
   predictor) predicts the single shared `switch` jump well, which is what I had listed as the likely outcome. The generated code does have one indirect jump per handler (61 indirect jumps in the interpreter loop against one for the `switch`, counted in the disassembly), so the toggle did what it says and the gain is simply small.
2. **NaN-boxing: the largest single gain, kept.** Marginal 1.18x; 11-28 % on `fib`, `strbuild`, `methods`, `bintrees`, `sieve` (the 15M-element list shrinks from 240 to 120 MB) and
   `closures`, matching the hypothesis (8-20 %, more on `sieve` and `bintrees`). One regression: `loops` alone is 2.7 % slower (ranges do not overlap), where unboxing and re-boxing
   doubles for every `MUL`/`MOD`/`ADD` costs more than the halved stack traffic saves; with goto on top the combination is still 6 % faster than the baseline.
3. **Inline cache: a 27 % win on the one benchmark it is about, nothing elsewhere, kept.** `methods` -26.9 % alone and -35.6 % with the other two (hypothesis 10-20 %: better than predicted because
   each iteration does 8 `GETF` and 3 `INVOKE`). `bintrees` (hypothesis 3-8 %): +3.2 % alone, -17 % with nanbox, but its min-max range is 15-50 %, so I do not claim an effect either way.
   The other benchmarks have no property access and show no change.
4. **Integer `%`: far better than predicted.** `loops` -64.6 % (hypothesis 20-30 %); `fmod` was not just 23 % of the instructions, it is also slow per instruction. `methods` and `closures`
   (one `% 1000003` per iteration) -8 % and -7 % (hypothesis a few percent).
5. **Digits by hand: as predicted.** `strbuild` -34.6 % by itself (hypothesis 15-25 %: `snprintf` was worth more in time than in instructions).
6. **Word-at-a-time hash: as predicted, then some.** `strbuild` another -34 % on top of 5 (hypothesis 10-20 %), -57 % for 4+5+6 together: 1.077 s to 0.461 s.
7. **Final configuration** (all three toggles, entries 4-6): `make` builds it. Against the same code with the three toggles off: geometric mean speedup 1.25x over the seven benchmarks (best `methods` 1.55x and `sieve` 1.36x,
   worst `loops` 1.08x); against the Step-2 baseline VM (`results/bench_baseline_full.csv`, geometric mean 1.67x): `fib` 1.15x, `loops` 2.76x, `strbuild` 2.58x, `methods` 1.65x, `bintrees` 1.50x, `sieve` 1.38x, `closures` 1.29x.

## What the profile still says (not done)

At the final configuration the VM is slower than `tarn-tw` on `loops` (0.79x) and level on `sieve` (0.97x). The opcode histogram explains it: `loops` executes 21 opcodes per inner iteration
(`results/profile/opcodes_loops.txt`: 1.9 M opcodes for 90 k iterations), of which six are the loop increment (`GETL CONST ADD SETL POP LOOP`) and four the loop test (`GETL GETL LT JMPF_POP`),
and `SETL POP` ends every assignment statement. The tree-walker spends one switch dispatch per node (about 12 per iteration). Two fused loop instructions (test-and-exit, increment-and-loop) and a
`SETL_POP` would remove about half of the dispatches. I did not build them: each needs compiler and VM changes and a new ablation series, and the three required optimizations plus
the three profile-driven ones already cover the plan.
