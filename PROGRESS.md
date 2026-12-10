# PROGRESS

## Status
- [x] SPEC.md written (spec step). Build steps 1-4 defined in SPEC.md "Build steps".
- [ ] Step 1: language, Python reference, golden tests (M1-M3)
- [ ] Step 2: C VM, GC, sanitizers, fuzz harnesses (M4-M6 harness)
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
