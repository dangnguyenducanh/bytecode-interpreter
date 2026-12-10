# Design notes

First draft (written with the reference interpreter, before any C). Each section has the same three parts:
**why** this choice, the **alternative** I rejected, and the **trade-off** I accepted. Sections for the C
components are filled in as they are built; what is written there now is the plan the reference already
commits me to. Crafting Interpreters (Nystrom) is the source of ideas for Pratt parsing, upvalues, the
tri-colour collector and NaN-boxing; the language, the compiler structure and the bytecode are my own.

## 1. The language (`LANGUAGE.md`)
- **Why**: small enough to implement three times and test exhaustively, large enough to need every
  interesting piece of a VM: closures with per-iteration variables, records with methods, a `match` with
  patterns of its own design.
- **Alternative**: Lox (rejected: not my design), or string interpolation as the extra feature (rejected:
  `match` exercises jump patching, stack discipline and scopes much harder).
- **Trade-off**: one numeric type (double) makes NaN-boxing natural but means no integer semantics; byte
  strings only; no inheritance, modules or error recovery.

## 2. Lexer (`lexer.py`, `src/lexer.c`)
- **Why**: on demand with one token of parser lookahead, so a lexical error surfaces at the same point of the
  token stream in every implementation (the token before it can still win with a parse error).
- **Alternative**: tokenise the whole file first (simpler, but then the error order differs between a lexer
  that stops early and a parser that stops early).
- **Trade-off**: the parser must scan the next token when it consumes the current one (`advance`), which is
  visible in which error is reported first (`tests/golden/lexer/20_*`).

## 3. Parser: Pratt, with scope resolution (`parser.py`, `src/compiler.c`)
- **Why**: a rule table `token -> (prefix, infix, precedence)` and one loop, `parse_precedence`, replace a
  tower of one function per precedence level. Left associativity passes `prec + 1` to the right operand,
  assignment (right associative) passes `prec`; `can_assign` is true only when the caller's precedence is
  at most assignment, which is how `a + b = c` becomes `invalid assignment target`.
- **Alternative**: recursive descent per level (more code, same result), or a parser generator.
- **Trade-off**: the checks a single-pass compiler does (redeclaration, `break` outside a loop, `_` reserved,
  name resolution) happen *during* parsing in the reference too, so that the first error is the same in
  both; the price is that the Python parser is not a pure parser.
- **Nesting limit 200**: `depth` is incremented on entry of `parse_precedence`, `declaration`, `statement`
  and `pattern`. Recursive descent on `((((...` would otherwise overflow the C stack, which is exactly what
  the fuzzer would find first.

## 4. Name resolution (compile time)
- **Why**: locals live in stack slots, upvalues refer to a slot of an enclosing function, everything else is
  a global slot allocated at compile time (a global read of a never-defined name is a runtime error). The
  reference resolves to `(hops, index)` into a chain of environments instead; the two agree on every program
  because both look only at declarations that precede the use (a local declared *later* in a block is not
  visible to a closure written before it; `tests/golden/functions/15_*`).
- **Alternative**: hashed globals and a resolver pass over an AST.
- **Trade-off**: a function can use a global defined after it, but not a local defined after it.

## 5. Evaluation order (the contract all implementations follow)
Operands left to right, then checks: binary operands are both evaluated before the type check; a call
evaluates the callee, then the arguments, then checks callability and arity; `a.f = v` evaluates `a`, then
`v`, then checks `a`; `a[i] = v` evaluates `a`, `i`, `v`, then checks container, index type, range; a
method call evaluates receiver, arguments, then looks the method up; an assignment to an undefined global
evaluates the right side first; `for` evaluates both bounds before checking them; a record pattern checks
that `Name` is a record and that the arity matches *before* looking at the subject.

## 6. Bytecode, compiler and VM (`src/chunk.c`, `compiler.c`, `vm.c`)
- **Why**: single-pass compile straight to a stack machine; no AST in the product. One `CallFrame` per call,
  `slots` pointing into the shared value stack, so arguments are already in place.
- **Alternative**: AST plus a register VM (faster, much more compiler); the tree-walker `tarn-tw` is the
  baseline that shows what the bytecode buys.
- **Trade-off**: jump offsets are 16 bit (`too much code to jump over`), 256 locals and upvalues per function.

## 7. Closures and upvalues
- **Why**: an upvalue is a pointer to a stack slot while the variable is live and a pointer to its own
  `closed` field afterwards; the VM keeps the open ones in a list sorted by stack address and closes
  everything at or above a slot when a scope ends (`CLOSE_UPVAL`) or a function returns. Each loop
  iteration closes its variable, which gives per-iteration capture for free.
- **Alternative**: heap-allocate every captured variable at declaration time (simpler, slower).
- **Trade-off**: the compiler must know which locals are captured (`is_captured`) to emit the right pop.

## 8. Garbage collector (`src/memory.c`)
- **Why**: mark and sweep over an intrusive list of all objects, tri-colour marking with a gray stack so the
  invariant "no black object points to a white one" holds without recursion; the string intern table is weak.
  `--gc-stress` collects before every allocation: any object not reachable from a root at that moment is
  found immediately.
- **Alternative**: reference counting (cycles leak) or a copying collector (moves objects, makes C pointers
  held in locals unsafe).
- **Trade-off**: stop-the-world, no incremental work; heap growth factor 2.

## 9. Strings and tables
- **Why**: every string is interned, so equality is a pointer compare and table keys are pointers; open
  addressing with tombstones and power-of-two capacity (`& (cap - 1)`), 8-bytes-per-step multiply-rotate hash with a final avalanche (FNV-1a in the first version, replaced in PERF_LOG entry 6).
- **Alternative**: compare string contents on every lookup.
- **Trade-off**: each new string costs one hash and one table probe; the intern table must be weak.

## 10. Reference interpreter (`ref/tarn_ref`)
- **Why**: a deliberately simple oracle: AST nodes with a dispatch table, environments as linked lists of
  slot arrays, Python exceptions for control flow, a big-stack thread for the call limit.
- **Alternative**: compile the AST to Python closures (faster, harder to read as a specification).
- **Trade-off**: about 50 to 200 times slower than any C VM, so it only runs tests and `small` benchmarks.

## 11. Tests
- **Why**: golden files (program, stdout, stderr, exit code) run on every implementation; a generator of
  random terminating programs compares implementations against each other; `fmt_check` compares number
  formatting on 10^6 doubles; libFuzzer and ASan with GC stress cover the C code.
- **Alternative**: unit tests only (they do not tell two implementations apart).
- **Trade-off**: expected outputs are produced by the oracle (`make bless`), so each `.out` is reviewed by
  reasoning, and known-answer tests (fib, primes, queens, hanoi, ackermann) use numbers I know independently.

## 12. The C implementation as built (Step 2)

The sections above are the plan; this one records what the C code does and where it differs from the plan.
Every item has the same three parts.

### 12.1 Compiler: counts that are not known yet are patched
- **Why**: a single pass cannot know the length of `[a, b, ..r]` or the arity of `Name(p, q)` when the first
  test has to be emitted (the test comes first at run time). `LEN_EQ 0` and `REC_TEST 0 name` are emitted with a
  placeholder operand and patched when the closing `]` or `)` is parsed; a rest element turns the opcode into
  `LEN_GE`. The same idea patches the field count of `REC`.
- **Alternative**: parse the pattern into a small tree first (then there is an AST after all), or test the length
  at the end (wrong order of effects: sub-patterns would run before the length is known to be right).
- **Trade-off**: the emitted byte offsets are remembered in C locals; a bug in the patch offset would be silent,
  so the disassembler output of every golden program is part of the coverage run.

### 12.2 Compiler: forward jumps and scratch lists
- **Why**: `break`, `continue`, a match arm's failure jumps and its exit jumps are patched when the target is
  known. Their offsets live in five integer stacks (`lists[]` in `compiler.c`), each construct remembers the
  stack height it started at and patches everything above it, so nested loops and matches nest like parentheses.
  The lists are plain `malloc` arrays freed by `compiler_release()`, never stack arrays, because the compiler
  abandons the C stack with `longjmp` on the first error.
- **Alternative**: thread the pending jumps through the operands of the jumps themselves (the classic trick);
  rejected because a 16-bit operand cannot hold an offset into a function larger than 64 KB.
- **Trade-off**: a few more lines than the trick; no limit on the number of `break`s.

### 12.3 One error path: longjmp
- **Why**: the first syntax error ends compilation (D8). `fail_at` prints the message and `longjmp`s to
  `compile()`; there is no error flag to test after every call. All memory the compiler owns is either a GC object
  (reachable from the compiler chain, so freed by the next collection or `vm_free`) or one of the scratch lists
  above. No `malloc` is held across a call that can fail.
- **Alternative**: panic-mode recovery with `had_error` (the book's way), rejected because the contract is
  "first error only" and recovery would make the Python and C error streams differ.
- **Trade-off**: every function between the error and `compile()` must keep its state in places that survive an
  abandoned stack. The fuzzer targets exactly this (`fuzz_compile` runs the compiler under GC stress).

### 12.4 Stack depth: each function declares what it needs
- **Why**: the value stack is a fixed array and the run loop never checks for overflow. The compiler counts, per
  function, the locals plus the operands pending at once (callee and arguments, left operand of a binary operator,
  list items, receiver of a field store) plus `STACK_SLACK` for the pattern temporaries, and stores the maximum in
  `ObjFunction.max_stack`. `push_frame` refuses a call whose `slots + max_stack` does not fit
  (`stack overflow`, the same message as the call-depth limit).
- **Alternative**: check `sp` on every push (a branch on the hottest path), or grow the stack by `realloc` and
  fix every frame and open upvalue pointer afterwards.
- **Trade-off**: a C-only limit: 1 048 576 value slots (16 MB, untouched pages cost nothing). A program that
  recurses 1000 deep with 1000 slots per frame would overflow here but not in the reference; the golden suite
  has a case with 200 locals per frame at depth 1000.

### 12.5 Failed match arms unwind and close upvalues
- **Why**: `JMPF_UNWIND k off` pops the condition, and when it was falsy closes every open upvalue at or above
  `sp - k`, pops the `k` bindings and jumps. The closing matters: a guard such as `[a] if push(fs, fn() {
  return a; }) == 5` can capture a binding and then fail; without the close the closure would keep a pointer to a
  popped stack slot (the unit test `test_programs` has exactly this program).
- **Alternative**: reject captures inside guards, or give every binding a fresh heap cell.
- **Trade-off**: one extra `close_upvalues` call on the failure path; it returns immediately when no upvalue is open.

### 12.6 Strings are built in place
- **Why**: `string_new(n)` allocates an unlinked string of `n` bytes, the caller writes the content into
  `chars` and `string_intern` either links it into the intern table or frees it and returns the existing
  string. Concatenation, `join` and string literals need no temporary buffer and no second copy; the unlinked
  string cannot be swept because the collector only walks the object list.
- **Alternative**: build into a scratch buffer and `copy_string` (one extra copy, but simpler).
- **Trade-off**: the two-step protocol must not allocate between `string_new` and `string_intern`; the three
  callers are short and the stress runs would fail immediately otherwise.

### 12.7 Out-of-memory and display limits (C-only limits for the fuzzer)
- **Why**: `--heap-limit-mb` makes `reallocate` collect once and then `longjmp` to `vm.oom_jmp` (or exit 70 when
  there is none); the fuzz harnesses use it so that `s = s + s` ends an execution cleanly. The display form of one
  value is limited to 2^30 bytes (2^24 in `fuzz_vm`), error `display form too large`, because a list that
  contains itself three times has about 3^17 printed elements even with the depth cap of 16.
- **Alternative**: let the fuzzer's RSS limit kill the process (it reports that as a crash).
- **Trade-off**: two ways for a program the reference accepts to fail in C; both need absurd programs, and the
  generator never produces them.

### 12.8 Globals are slots, builtins too
- **Why**: `vm_global_slot` maps a name to an index at compile time; the 12 builtins are defined first, so
  `print` is slot 0. `GETG`, `SETG`, `DEFG` take the index; `vm.global_names[slot]` is only read to build the
  `undefined variable` message. Redefinition (`let print = 1;`) is an ordinary `DEFG`.
- **Alternative**: a hash lookup per access (what the tree-walkers do).
- **Trade-off**: reading a global that is defined later in the file works for functions (resolved at run time)
  and fails with the same error as in the reference for straight-line code.

### 12.9 Tests of the C side
- Golden suite on `build/release/tarn`, on the ASan+UBSan build, and on the ASan build with `--gc-stress`
  (collection before every allocation); `tests/c/unit.c` (tables, interning, line table, number formatting,
  lexer, random object graphs with cycles, the weak intern table, bounded heap, shape ids, heap-limit unwind, a
  few whole programs) in the same four configurations; `tools/fmt_c.c` for the number format; line coverage by
  `make cov` (`results/coverage.txt`).

## 13. The C tree-walker `tarn-tw` (`src/tw/`)
- **Why**: the Python reference is 50-200x slower than any C VM only because it is Python, so "faster than my
  tree-walker" measured against it would mostly measure the language gap. `tarn-tw` is a tree-walker in C on the
  *same runtime* (values, interned strings, tables, records, closures with open and closed upvalues, natives,
  display form, value stack), so the benchmark ratio `tarn-tw / tarn` isolates what compiling to bytecode buys.
- **How**: `tw/parse.c` is `compiler.c` with the emit calls replaced by node construction (same Pratt table, same
  nesting counter, same pending and hidden locals, same limits on locals and upvalues, hence the same first
  syntax error). Variables are resolved at parse time to local slot, upvalue index or global slot. `tw/eval.c`
  is one `eval()` and one `exec()` with a `switch` on the node type; `exec` returns normal, break, continue or
  return. A call puts its arguments on the VM's value stack and the callee's locals follow them, so a call
  allocates nothing; a method call puts the receiver first. Blocks that declare a captured local close upvalues
  on exit (also when left by break, continue or return), loops close the per-iteration variable, a failing
  `match` arm closes its bindings: the same observable behaviour as `CLOSE_UPVAL` and `JMPF_UNWIND`.
  A runtime error longjmps to `tw_run`; the call trace comes from a hook (`vm.trace_hook`) that prints the
  evaluator's own frames in the format of `vm_runtime_error_raw`.
- **GC off (D15)**: the collector never runs, so no value needs rooting and the tree-walker stays simple; memory
  is returned at exit. This favours `tarn-tw` in allocation-heavy code (`bintrees`) and costs memory: at `full`
  size the peak RSS is 0.53 GB for `bintrees`, 0.63 GB for `methods`, 0.52 GB for `strbuild` (cap: 4 GB); the VM collects, and its peak heap on `bintrees` is 25 MB (`results/gc_bintrees.txt`).
- **Alternative**: an environment-chain interpreter with hash-map scopes (jlox style). It would be 3-10x slower
  than this one and would make the ratio look better for the VM than it deserves.
- **Trade-off**: the nesting depth of a program is a language limit (200), but one Tarn call is several nested C
  calls and a call depth of 1000 is a limit too, so `main_tw.c` runs the evaluation in a thread with a 1 GiB stack
  (virtual memory, touched only as deep as the program goes). The bytecode-only limits (65536 constants,
  16-bit jumps, inline-cache slots) do not exist in `tarn-tw`; no golden program reaches them.
- **Tests**: the whole golden suite (284 of 284, also under ASan+UBSan), a differential run against `ref`, and the
  five benchmark outputs at full size.

## 14. Optimizations (`PERF_LOG.md` has the measurements)
Three of them are compile-time toggles in `src/config.h` so that the baseline stays reproducible and every one of the
2^3 combinations can be built (`make build/NAME/tarn`, NAME = base, goto, nanbox, ic, goto_nanbox, ...); a plain `make`
builds the combination that won (all three on).
- **Computed goto** (`TARN_COMPUTED_GOTO`). *Why*: one indirect jump per handler gives the branch predictor one history per opcode instead
  of one shared by all. *Alternative*: the `switch` (kept as the fallback for compilers without labels-as-values).
  *Trade-off*: every handler ends in `NEXT()`; the dispatch table is built from the `OPCODES` list, so it cannot get out of step with the enum.
- **NaN-boxing** (`TARN_NANBOX`). *Why*: a value is one `uint64_t`: half the stack and heap traffic, numbers need no tag load.
  *Alternative*: the 16-byte tagged struct (kept). *Trade-off*: pointers must fit in 48 bits (checked on every allocation), Tarn must never
  produce a NaN with payload bits 50-51 set (it cannot: no way to build one, and the hardware default NaN has bit 50 clear), and code must go
  through the `IS_`/`AS_` macros and `value_type()`, never through fields.
- **Inline caches** (`TARN_INLINE_CACHE`). *Why*: records have fixed shapes, so `GETF`, `SETF` and `INVOKE` can remember the last
  `shape_id` seen at the site and skip the hash lookups. The key is the monotonic shape id (D18), not the record's address, so a freed
  record's memory being reused cannot cause a stale hit; the cached method pointer is only used when the instance's record has that shape,
  and that record owns the method. *Alternative*: caching the record pointer (unsafe, see D18) or polymorphic caches (more code, no benchmark
  needs them). *Trade-off*: a site that alternates between shapes misses every time and pays one cache write on top of the old lookup.
- **Always on** (shared runtime, also used by `tarn-tw`): integer remainder for `%` on integers below 2^53, digits by hand for integral numbers in
  `fmt_num`, a word-at-a-time string hash. They are not toggles because they live in code the tree-walker shares, so the `tarn-tw / tarn`
  ratio is not inflated by them.
- **Not done** (candidates the profile points at): superinstructions (`GETL GETL`, `SETL POP`, compare-and-jump: `GETL` is 22-35 % of the
  executed opcodes and `POP` follows `SETL` in most statements), not interning long concatenation results, a free list for call frames.

## 15. Interview crib: 20 questions with short answers
Numbers come from `results/` (README names the commands). Section numbers point to where the long answer is.

1. **Why a bytecode VM and not a tree-walker?** A tree-walker pays one C call and one switch per AST node and chases pointers; bytecode is a flat byte array with operands in the next bytes, compiled once. I built the tree-walker in C too (`tarn-tw`, section 13) to measure it: the VM is 1.38x faster by geometric mean over five benchmarks, 2.09x on `methods`, but 0.79x (slower) on `loops`.
2. **How does Pratt parsing work?** One table `token -> (prefix fn, infix fn, precedence)`. `parse_precedence(p)` runs the prefix function of the current token, then loops while `p <= precedence(next token)` and runs that token's infix function. Left associative operators call it with `prec + 1` for the right operand, assignment with `prec` (right associative). Section 3.
3. **How does `a + b = c` get rejected?** `can_assign` is passed to the prefix functions and is true only when the entry precedence is at most assignment. A name sees `=` after it and checks `can_assign`; in `a + b = c` the `b` is parsed as the right operand of `+` with a higher precedence, so `can_assign` is false, the name does not consume `=`, and after the expression the compiler finds an `=` it cannot use and reports `invalid assignment target`.
4. **How is the C stack protected from `((((...` ?** A nesting counter incremented in `parse_precedence`, `declaration`, `statement` and `pattern` stops at 200 with `nesting too deep`. Boundaries (198 vs 199 parentheses, 100 vs 101 blocks) are golden tests; this is also the first thing `fuzz_compile` would find.
5. **How are variables resolved?** At compile time: a name is a local (stack slot of the current function), an upvalue (a local of an enclosing function) or a global (a slot index assigned at compile time, so `GETG` is an array read). Section 4, 12.8.
6. **How do closures capture variables?** `ObjUpvalue` points at the stack slot while the variable lives (open); when the scope ends or the function returns, `CLOSE_UPVAL` copies the value into the upvalue's own `closed` field and repoints it. Open upvalues sit in a list sorted by stack address so two closures capturing the same variable share one upvalue. Section 7.
7. **Why does every loop iteration get fresh variables?** The loop variable is declared inside the loop body's scope and closed at the end of each iteration, so a closure made in iteration 3 keeps iteration 3's value. `tests/golden/functions/09_loop_variable_capture` checks it; the reference gets it by creating a new environment per iteration.
8. **How is `match` compiled in one pass?** Each arm tests the subject with `LEN_EQ`/`LEN_GE`/`REC_TEST`/`INDEXC`/`FIELDC`, binds names to stack slots, evaluates the guard, and `JMPF_UNWIND k off` pops `k` bindings (closing upvalues) and jumps to the next arm on failure. The list length and the record arity are not known when the test is emitted, so the operand is patched when `]` or `)` is parsed. Section 12.1, 12.5.
9. **How does the collector work and when does it run?** Mark and sweep: mark from the value stack, call frames, open upvalues, globals and the compiler's chain, with a gray stack (tri-colour, no recursion); sweep walks the list of all objects; strings are interned in a weak table, so unmarked strings are removed from it before the sweep. It runs when `bytes_allocated > next_gc`; afterwards `next_gc = 2 x live bytes`, at least 1 MiB. Section 8.
10. **How do you know the collector is right?** `--gc-stress` collects before every allocation, so any object missing from the roots is freed at once and ASan reports the use. The whole golden suite (284 programs), the unit tests and 6499 random differential programs run that way with 0 reports. A bound test (`results/gc_bounded.txt`) checks that garbage does not grow the heap.
11. **What was the hardest GC rule?** Every `Obj` the C code holds in a local must be reachable when the next allocation can happen: strings are built with `string_new` + `string_intern` without allocating in between (section 12.6), the compiler keeps its functions on a chain the collector marks and operands stay on the value stack until the result exists (`ADD` of two strings reads them from the stack, then pops).
12. **Why intern every string?** Equality and table lookup become pointer compares; field names, method names and globals are compared by pointer. The price is a hash and a table probe for every new string, which is why `s = s + "x"` in a loop costs O(n^2) bytes hashed (the profile showed `string_intern` at 30 % of `strbuild`, which led to the word-at-a-time hash).
13. **How does NaN-boxing work and why is it safe here?** A value is a `uint64_t`: any double is stored as itself; `QNAN = 0x7ffc...` with low bits 1..4 encodes nil/false/true/undefined; an object is `SIGN | QNAN | 48-bit pointer`. The hardware default NaN has bit 50 clear so it never looks like a tag, and Tarn cannot build a NaN with a payload; `reallocate` aborts if a pointer does not fit in 48 bits. Unit tests check 0/0, inf-inf, sqrt(-1) and their negations. 1.18x marginal gain, but `loops` alone gets 2.7 % slower.
14. **Why did computed goto give only 2 %?** The CPU I measured on predicts the single shared `switch` jump well; the assembly confirms 61 indirect jumps in the loop with goto against 1 with the switch, so the toggle did its job and the gain is small (4-6 % on `fib` and `loops`). The hypothesis I wrote before measuring said 5-15 %; PERF_LOG has the verdict.
15. **Why key the inline cache on a shape id and not a pointer?** The `rec` declaration can be freed and a new one allocated at the same address; a pointer key would hit with a stale layout. A monotonic 32-bit shape id is never reused. A regression test (`tests/regress/shape_id_01`) and five golden programs cover it; a deliberate bug in the hit test fails three of them. 1.32x on `methods`.
16. **Why is the VM slower than the tree-walker on `loops`?** 21 opcodes per inner iteration (six for the increment, four for the test, `SETL POP` after each assignment) against about 12 node evaluations in the tree-walker, and the tree-walker uses the same NaN-boxed values and the same fast `%`. Superinstructions (compare-and-jump, increment-and-loop, `SETL_POP`) would remove about half the dispatches; I measured the problem but did not build the fix (PERF_LOG, last section).
17. **Why not report the 50x speedup over your Python interpreter?** Because that number is the gap between C and Python, not between bytecode and tree-walking. I wrote the C tree-walker so the comparison is on the same runtime; the honest figure is 1.38x (range 0.79x to 2.09x), and it flatters the tree-walker (no collector, NaN-boxed values).
18. **What is the evaluation-order contract and who enforces it?** Operands left to right, then type checks; `a[i] = v` evaluates `a`, `i`, `v` before checking anything; a call evaluates callee and arguments before checking arity. Three implementations follow it, and 38 498 random programs run against the Python oracle compare stdout, stderr and exit code byte for byte. Section 5.
19. **What did fuzzing find?** Nothing: 0 crashes in 5.03 CPU-hours of `fuzz_compile` (225 million executions) and 2.02 CPU-hours of `fuzz_vm` (24.5 million), the first `fuzz_vm` smoke run reported two timeouts that were a harness problem (an infinite allocating loop under `--gc-stress`). Coverage saturated after 276 s on `fuzz_compile`; the bugs I did fix (exponential display form of a self-containing list, value stack too small for 200 locals at call depth 1000) came from the differential tests.
20. **What does the language not do and what would you do next?** No Unicode (bytes), no inheritance or modules, no error recovery (first error only), no tail calls (call depth 1000), numbers are doubles only, stop-the-world collector. Next: fused loop instructions (fix the `loops` regression), a generational or incremental collector, tail calls.
