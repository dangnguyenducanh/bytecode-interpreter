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

**Result and verdict.** Filled in from the ablation series, see "Ablation" below.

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

**Result and verdict.** Filled in from the ablation series, see "Ablation" below.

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

**Result and verdict.** See the table "Extra optimizations" below.

### 5. Digits by hand for integral numbers in `fmt_num`

**Hypothesis (before measuring).** `str(i % 100)` in `strbuild` part (b) prints a small integer through `snprintf("%.0f")`; callgrind puts `__printf_fp_l`, `vfprintf` and `hack_digit` at 26.5 % of the
instructions of the whole benchmark (part (b) runs 7 million times at `full` size). Printing the digits of an `int64_t` by hand cannot be slower than the generic floating-point printer. I expect
`strbuild` to drop by 15-25 %; nothing else prints numbers in a loop.

**Change.** `fmt_num` (`src/value.c`): the integral case below 1e15 converts to `int64_t` and writes the decimal digits directly (the output is defined as "the integer", so it is identical to `%.0f` there).
`tests/c/unit.c` compares it with `snprintf("%.0f")` on 200 000 integers (small, large, negative); `make fmt-c` still gives the md5 of the Python side on 10^6 doubles.

**Result and verdict.** See the table "Extra optimizations" below.

### 6. Word-at-a-time string hash (replaces FNV-1a)

**Hypothesis (before measuring).** `string_intern` is 29.9 % of the instructions of `strbuild` (callgrind), and in wall time more, because FNV-1a is a chain of one `xor` and one 32-bit `imul` per byte
(about 4 cycles per byte, no instruction-level parallelism). `s = s + "x"` interns a new string as long as the old one on every step, so part (a) hashes O(n^2) bytes (450 MB at `full` size, n = 30000).
Mixing 8 bytes per step (multiply, rotate, multiply; length mixed in first; murmur-style final avalanche so the low bits that index the tables depend on every byte) should cut that cost by about 4x and
`strbuild` by 10-20 %. It does not change anything observable (the hash is internal), but it deviates from SPEC 4.1/5.5, which name FNV-1a: recorded as decision D36 in PROGRESS.md.

**Change.** `hash_bytes` in `src/object.c`; `tests/c/unit.c` has a spread test (numbered keys, long keys that differ in one byte: longest bucket at load factor 1/2 must stay at 12 or less).

**Result and verdict.** See the table "Extra optimizations" below.
