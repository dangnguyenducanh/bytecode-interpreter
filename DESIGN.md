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
  addressing with tombstones and power-of-two capacity (`& (cap - 1)`), FNV-1a hash.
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
