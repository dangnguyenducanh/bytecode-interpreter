# SPEC: Tarn, a small scripting language with a bytecode VM in C

This file is the contract for the build. Everything an engineer needs is here: the language definition, the architecture, every algorithm with its source, the repo layout, milestones with acceptance checks, the measurement plan, and the build steps. If code and SPEC disagree, fix whichever is wrong and record it in PROGRESS.md "Decisions".

Conventions: **MUST** = acceptance-checked; "Tarn" is the language, `tarn` the C bytecode VM, `tarn-tw` the C tree-walker baseline (M8), `ref/tarn_ref` the Python reference interpreter.

---

## 1. Goal and interview story

I design a small dynamic language (Tarn) and implement it three ways:

1. a **Python tree-walking reference interpreter**: the test oracle, written first, kept simple;
2. a **C bytecode interpreter** (lexer, Pratt parser, single-pass compiler, stack VM, call frames, closures with upvalues, mark-and-sweep GC): the product;
3. a **C tree-walking interpreter** (`tarn-tw`) sharing the C runtime, so that "bytecode vs tree-walking" is measured without the C-vs-Python language gap.

What I must be able to explain in an interview, line by line: how a Pratt parser turns precedence into a recursion, why a single-pass compiler needs no AST, how a stack VM lays out frames, how open upvalues become closed ones, how tri-colour mark-and-sweep keeps the invariant "no black object points to a white one", why string interning makes equality and table lookup a pointer compare, what NaN-boxing and computed goto buy, and how I know all of it is correct (golden tests on two implementations, differential random programs, GC stress under ASan, libFuzzer).

Own design: the language is not Lox. Syntax, semantics (records, `match`, per-iteration loop variables, assignment/globals model), bytecode and compiler structure are mine. Crafting Interpreters (Nystrom, craftinginterpreters.com) is the source of *ideas* (Pratt parsing, upvalues, tri-colour GC, NaN boxing); no Lox code is copied.

Target CV bullet (placeholders stay unfilled until measured, see section 9):

> Built a bytecode interpreter for my own scripting language in C (lexer, Pratt parser, single-pass compiler, stack VM, closures, mark-and-sweep GC): [X]× faster than my tree-walking version on [benchmarks], [N] tests, and [H] hours of parser fuzzing with no crashes.

---

## 2. Decisions the milestones left open (each also in PROGRESS.md)

| # | Decision | Reason |
|---|----------|--------|
| D1 | Language name **Tarn**, extension `.tarn`, binaries `tarn`, `tarn-tw` | Short, distinctive, no clash with Lox. |
| D2 | Own feature: **`match` with patterns** (literal, wildcard, binding, list with `..rest`, record, guards). No string interpolation. | Exercises the compiler (jump patching, stack discipline, scopes) more than interpolation; clean to test on two implementations. |
| D3 | Record types (`rec`) with **fixed fields and methods**, no inheritance, no bound-method objects; method call is one fused op `INVOKE`. | Gives the "method calls" benchmark and a real inline-cache target (fixed shapes) with a small surface. |
| D4 | One numeric type: IEEE-754 double. | Makes NaN-boxing natural; both implementations share semantics. Integers print without `.0`. |
| D5 | Assignment is an **expression** (right assoc, value = assigned value), no compound assignment (`+=`). | Standard Pratt `can_assign` technique; fewer ops. |
| D6 | Syntax: `let`, `fn`, `rec`, braces, `;` terminators, `#` comments, `and`/`or`/`not`, no parentheses around conditions. | Visibly not Lox. |
| D7 | Strings are **byte strings** (no Unicode semantics); Python ref reads source as latin-1 and writes latin-1. | Same length/indexing behaviour in both implementations. |
| D8 | **First syntax error only** (no panic-mode recovery); exit 65. Runtime error exit 70; usage 64; unreadable file 66. | Makes error output identical between implementations and fuzzing simple. |
| D9 | The lexer is **on demand** with exactly one token of parser lookahead in all three front ends. | A lexical error must surface at the same point in the token stream everywhere. |
| D10 | Nesting limit 200 (counter on entry of `parse_precedence`, each statement/declaration, each pattern), error `nesting too deep`, in both implementations. | Stops C stack overflow on `((((...`; the fuzzer would find it otherwise. |
| D11 | Call depth limit 1000 (`stack overflow` runtime error), same in all implementations. | Deterministic; Python ref runs in a thread with a big stack and `setrecursionlimit`. |
| D12 | Globals are resolved **at compile time to array slots** (name to u16 index; slot starts UNDEFINED; read of UNDEFINED is the runtime error `undefined variable 'x'`). | Faster than hashed globals, same observable behaviour as a dict lookup in the tree-walkers. |
| D13 | Baseline VM: 16-byte tagged `Value`, `switch` dispatch, hash lookups for fields/methods. Optimizations are **compile-time toggles** (`TARN_COMPUTED_GOTO`, `TARN_NANBOX`, `TARN_INLINE_CACHE`), each landed as its own commit with before/after in PERF_LOG.md; a 2^3 ablation is reported. | Honest before/after and a baseline that stays reproducible. |
| D14 | Baselines: `python3` = the conda environment's CPython 3.11.18; Lua = its `lua` 5.5.0 (conda-forge build, PUC-Rio, not LuaJIT). Versions and the build flags that can be read are printed into `results/env.txt`. | Only what is installed locally can be compared. |
| D15 | `tarn-tw` (C tree-walker, shared runtime, GC disabled, per-call frames freed on return when no closure can capture them) is built so that [X] compares like with like. If it cannot be finished, [X] is reworded (section 9). | The Python tree-walker is 50-200× slower than any C VM purely because of Python; quoting that as "faster than my tree-walker" would mislead. |
| D16 | Profiling: callgrind (valgrind from conda-forge into project-local `.tools/`; if it does not run on this CPU, fall back to gprof `-pg` plus a built-in opcode and opcode-pair histogram, `TARN_STATS` build). | `perf` is blocked on this host. |
| D17 | Build system: plain `Makefile` with out-of-tree variants `build/<variant>/`; no CMake. | One file, readable in an interview. |
| D18 | Inline-cache key is a **monotonic `shape_id`** stored in the record object, not the record pointer. | A freed record's address can be reused by a new one (record declared in a loop); a pointer key would give a stale hit. A regression test is required. |
| D19 | A program's own line numbers in errors: the line of the token that introduces the operation (operator, `(`, `[`, `.`, name token for a variable). | Cheap in a single-pass compiler: capture the token's line before parsing the right operand. |
| D20 | Fuzzing CPU budget 8 h in total (section 8). | My own time budget for this project. |

Language limits that exist only in C (not language semantics, tested in `tests/c/`): 256 locals per function, 256 upvalues, 65 536 constants per function, 65 536 globals, jump offsets u16 (`too much code to jump over`), heap limit option.

---

## 3. The language (normative)

`LANGUAGE.md` (one page) is written from this section in M1 and may not contradict it.

### 3.1 Lexical

- Source is bytes. Identifiers `[A-Za-z_][A-Za-z0-9_]*`. Keywords: `let fn rec if else while for in match return break continue and or not true false nil`. The identifier `_` is the wildcard inside patterns; anywhere else it may not be declared or used (compile error `'_' is reserved`).
- Numbers: `digits [ '.' digits ] [ ('e'|'E') ['+'|'-'] digits ]`. A `.` belongs to the number only if a digit follows it (so `0..10` lexes as `0`, `..`, `10`). A number immediately followed by an identifier character is `malformed number`.
- Strings: `"` ... `"`, no raw newline inside (`unterminated string`). Escapes `\n \t \r \0 \\ \" \xHH`; other escapes: `invalid escape '\c'`.
- Comments: `#` to end of line. Whitespace: space, tab, CR, LF (line counter on LF).
- Punctuation: `( ) { } [ ] , ; . .. = == != < <= > >= + - * / % =>`.
- Lexer errors: `unexpected character 'c'` (printable ASCII) or `unexpected byte 0xHH`.

### 3.2 Grammar (EBNF, `{}` = repeat, `[]` = optional)

```
program     = { declaration } EOF
declaration = letDecl | fnDecl | recDecl | statement
letDecl     = "let" IDENT [ "=" expression ] ";"            # no initializer: nil
fnDecl      = "fn" IDENT "(" [ params ] ")" block
recDecl     = "rec" IDENT "(" [ IDENT { "," IDENT } ] ")" [ "{" { fnDecl } "}" ]
params      = IDENT { "," IDENT }
statement   = exprStmt | ifStmt | whileStmt | forStmt | matchStmt
            | returnStmt | breakStmt | continueStmt | block
exprStmt    = expression ";"
ifStmt      = "if" expression block [ "else" ( ifStmt | block ) ]
whileStmt   = "while" expression block
forStmt     = "for" IDENT "in" expression [ ".." expression ] block
matchStmt   = "match" expression "{" { arm } "}"
arm         = pattern [ "if" expression ] "=>" block
returnStmt  = "return" [ expression ] ";"
breakStmt   = "break" ";"     continueStmt = "continue" ";"
block       = "{" { declaration } "}"

expression  = assignment
assignment  = ( IDENT | call "." IDENT | call "[" expression "]" ) "=" assignment | or
or          = and { "or" and }          and = equality { "and" equality }
equality    = comparison { ("==" | "!=") comparison }
comparison  = term { ("<" | "<=" | ">" | ">=") term }
term        = factor { ("+" | "-") factor }     factor = unary { ("*" | "/" | "%") unary }
unary       = ("-" | "not") unary | call
call        = primary { "(" [ args ] ")" | "." IDENT | "[" expression "]" }
primary     = NUMBER | STRING | "true" | "false" | "nil" | IDENT
            | "(" expression ")" | "[" [ expression { "," expression } ] "]"
            | "fn" "(" [ params ] ")" block                  # anonymous function
pattern     = "_" | IDENT | literal | "[" [ elems ] "]" | IDENT "(" [ pattern { "," pattern } ] ")"
literal     = NUMBER | "-" NUMBER | STRING | "true" | "false" | "nil"
elems       = pattern { "," pattern } [ "," ".." ( IDENT | "_" ) ]  |  ".." ( IDENT | "_" )
```

Notes: a `{` after an expression always starts a block (the expression grammar has no brace constructs), so `if x < 3 { ... }` is unambiguous. `..` appears only in `for` headers and list patterns. Precedence low to high: assignment, `or`, `and`, equality, comparison, term, factor, unary, call. Assignment is right-associative; every other binary operator is left-associative. An assignment target that is not a name, field or index is `invalid assignment target`.

### 3.3 Semantics

**Values**: `nil`, `bool`, `num` (double), `str` (immutable bytes), `list` (mutable, heterogeneous), function/closure, native function, record type, record instance. **Truthiness**: only `nil` and `false` are falsy (`0` and `""` are truthy). `and`/`or` short-circuit and return an operand (Lua/Python style); `not x` returns a bool.

**Equality** `==`/`!=`: numbers by IEEE (`nan != nan`), strings by content, `nil`/`bool` by value, everything else (lists, functions, records, instances) by identity; different types are unequal. **Ordering** `< <= > >=`: numbers only. **`+`**: num+num or str+str (concatenation). `-` `*` `/` `%`: numbers. `/` and `%` by zero are runtime errors; `%` is `fmod` (sign of the dividend) and requires finite operands. Overflow follows IEEE (`inf`).

**Variables and scope**: lexical block scope. `let` at top level defines a global (redefinition allowed); `let` in a block defines a local (redeclaration in the same block is a compile error). Reading or assigning an undefined global is a runtime error. A local is not visible in its own initializer. Function and record declarations bind their name before the body is compiled (recursion works, also for local functions). Closures capture variables by reference; each call and each loop iteration creates fresh variables.

**Functions**: `fn name(a, b) { ... }` statement, `fn(a, b) { ... }` expression. Missing `return` yields `nil`. Calling with the wrong count: `expected N arguments but got M`. Calling a non-function: `can only call functions and records`. Max 255 parameters/arguments, call depth 1000.

**Records**: `rec Point(x, y) { fn norm2(self) { return self.x*self.x + self.y*self.y; } }` declares the type `Point`. `Point(1, 2)` constructs an instance (argument count must equal the field count). Fields are fixed by the declaration, read with `p.x`, written with `p.x = v`. Methods take `self` as the explicit first parameter (compile error `first parameter of a method must be 'self'` otherwise); `p.norm2()` calls `norm2(p)`; methods may not be read as values (`p.norm2` without a call is `record 'Point' has no field 'norm2'`). `p.f(a)` where `f` is a *field* calls the field's value as an ordinary function (no `self`). Method names may not equal field names or each other (`method 'x' conflicts with a field`, `duplicate method 'm'`, `duplicate field 'x'`). Methods are closures and may capture enclosing locals. No inheritance, no static members, no `init`.

**Lists**: `[a, b]`, `xs[i]`, `xs[i] = v`. Index must be an integral finite number in `[0, len)`: `index must be an integer`, `index out of range`. Strings can be indexed read-only (`s[i]` is a 1-byte string); assigning is `can't assign to a string index`. Indexing anything else: `can only index lists and strings`.

**`for`**: `for i in a..b { }` iterates `a, a+1, ... < b`; bounds evaluated once, must be numbers (`range bounds must be numbers`); the body gets a fresh `i` each iteration, and assigning to `i` in the body does not change the iteration. `for x in expr { }` iterates a list by index (length re-read each iteration so pushing during iteration is visible; non-list: `can only iterate over lists and ranges`). `break`/`continue` act on the innermost loop.

**`match`**: the scrutinee is evaluated once; arms are tried in order; the first arm whose pattern matches and whose guard (evaluated with the pattern's bindings in scope) is truthy runs its block, then the statement ends (no fallthrough). No arm: runtime error `no match arm matched`. Pattern forms:

| pattern | matches |
|---|---|
| `_` | anything, binds nothing |
| `name` | anything, binds `name` (an identifier alone is always a binding, never a comparison; use a guard to compare with a variable) |
| literal (`3`, `-1`, `"a"`, `true`, `nil`) | values `==` to it |
| `[p1, ..., pn]` | a list of length exactly n whose elements match |
| `[p1, ..., pn, ..rest]` | a list of length >= n; `rest` is bound to a new list of the remaining elements (`.._` binds nothing) |
| `Name(p1, ..., pn)` | an instance whose record type *is* the value of `Name` (looked up as an ordinary variable); sub-patterns match the fields in declaration order |

Errors: `duplicate binding 'x' in pattern` (compile), `'..' must be the last element of a list pattern` (compile), at runtime `'Name' is not a record` and `record pattern 'Name' has N sub-patterns but the record has M fields`. Bindings are invisible while the rest of the same pattern is being compiled (so `Name` in `[a, Name(b)]` cannot resolve to the binding `a`), visible in the guard and the block.

**Builtins** (globals; arity checked before the call, `expected N arguments but got M`):

| name | arity | behaviour |
|---|---|---|
| `print(...)` | 0..255 | arguments in display form separated by one space, then newline; returns nil |
| `str(v)` | 1 | display form as a string |
| `len(v)` | 1 | bytes of a string or items of a list; else `len() expects a string or list` |
| `push(xs, v)` | 2 | append; returns nil; `push() expects a list` |
| `pop(xs)` | 1 | remove and return last; `pop from empty list` |
| `join(xs, sep)` | 2 | concatenate a list of strings with `sep`; `join() expects a list of strings and a string` |
| `sub(s, i, j)` | 3 | bytes `[i, j)`; `substring range out of bounds`; `sub() expects a string and integers` |
| `floor(x)` | 1 | floor; non-finite input is returned unchanged; `floor() expects a number` |
| `sqrt(x)` | 1 | square root; negative: `sqrt of negative number` |
| `type_of(v)` | 1 | `"nil" "bool" "num" "str" "list" "fn" "rec"`, or the record name for an instance |
| `clock()` | 0 | CPU seconds as a number (not used in golden tests) |
| `error(msg)` | 1 | raises the runtime error `msg` (`error() expects a string` otherwise) |

**Display form** (print/str): `nil`, `true`, `false`; numbers: `nan`, `inf`, `-inf`; if the value is integral and `|x| < 1e15` print it as an integer (`-0` prints `0`); otherwise the shortest `%.{p}g`, p = 1..17, that round-trips (`strtod(s) == x`); strings raw at top level, quoted inside lists/instances (escape only `"` `\\` newline tab as `\" \\ \n \t`); lists `[1, 2, "a"]`; instances `Point(1, 2)`; record type `<rec Point>`; functions `<fn name>` or `<fn>`; natives `<native print>`; list/instance nesting deeper than 16 prints `...`.

**Errors and exit codes**. Syntax errors (first only): `[line N] syntax error at 'lexeme': message` (or `at end:`; lexer errors `[line N] syntax error: message`), exit 65. "expected X" errors are reported at the current unconsumed token; errors about a construct already parsed (duplicate, invalid target, break outside loop, ...) at the last consumed token. Runtime errors: stderr `runtime error: message` then one `  [line N] in name()` line per active frame, innermost first, ending with `  [line N] in <script>` (anonymous: `in <anonymous>()`; `N` of a frame = line of the call/operation in progress, rule D19). stdout is flushed before exit. Canonical message texts live in `docs/ERRORS.md` (written in M1 from the lists in this section, then frozen; all three implementations print byte-identical text).

### 3.4 Example (also `tests/golden/tour/`)

```
rec Node(val, next) {
  fn sum(self) { if self.next == nil { return self.val; } return self.val + self.next.sum(); }
}
fn make_counter() { let n = 0; return fn() { n = n + 1; return n; }; }
let c = make_counter(); c(); c();
print(c());                                   # 3
fn sum(xs) {
  match xs { [] => { return 0; }  [h, ..t] => { return h + sum(t); } }
}
print(sum([1, 2, 3, 4]), Node(1, Node(2, nil)).sum());   # 10 3
```

---

## 4. Architecture and components

```mermaid
flowchart LR
  src[.tarn source] --> lex[Lexer on demand]
  lex --> comp[Pratt parser + single-pass compiler]
  comp --> chunk[Function objects: bytecode, constants, line table]
  chunk --> vm[Stack VM: frames, upvalues, dispatch]
  vm <--> gc[Mark-sweep GC + string intern table]
  vm --> builtins[Natives]
  src -.-> ref[Python tree-walker: oracle]
  src -.-> tw[C tree-walker tarn-tw: baseline]
  ref -. same stdout/stderr/exit code .- vm
```

### 4.1 C runtime (`src/`)

| File | Responsibility |
|---|---|
| `config.h` | Feature toggles `TARN_NANBOX`, `TARN_COMPUTED_GOTO`, `TARN_INLINE_CACHE`, `TARN_STATS`, `TARN_STEP_LIMIT` (fuzz); limits. |
| `value.[ch]` | `Value`: tagged 16-byte struct (baseline) or `uint64_t` NaN-boxed; `is_*`/`as_*`/`make_*` macros; equality; number formatting (display form). |
| `object.[ch]` | Heap objects: `ObjString` (hash, len, flexible chars, NUL), `ObjFunction`, `ObjClosure`, `ObjUpvalue`, `ObjRecord` (name, `shape_id`, nfields, field-name array, `field_index` and `methods` tables), `ObjInstance` (record, flexible `Value fields[]`), `ObjList` (count, cap, items), `ObjNative`. Header `{type, marked, next}`. |
| `table.[ch]` | Open-addressing hash table keyed by interned `ObjString*`, linear probing, power-of-two capacity with `& (cap-1)`, load factor 0.75, tombstones; `table_find_string` for interning; `table_remove_white` for the weak intern table. Hash: FNV-1a 32-bit (public algorithm). |
| `memory.[ch]` | `reallocate(ptr, old, new)` is the only allocator: counts `bytes_allocated`, triggers GC (every allocation in stress mode, else when `bytes_allocated > next_gc`), enforces the optional heap limit. Collector: section 5.4. |
| `chunk.[ch]` | Bytecode array, constant array, run-length line table (`line`, `count` pairs), opcode enum. |
| `lexer.[ch]` | On-demand scanner over a NUL-terminated buffer, returns `Token{type, start, length, line}`; no allocation. |
| `compiler.[ch]` | Pratt parser fused with a single-pass bytecode emitter; per-function `Compiler` struct (locals, scope depth, upvalues, loop context, match context); nesting counter. |
| `vm.[ch]` | `VM` struct, value stack (fixed array `FRAMES_MAX*256`), `CallFrame[1000]`, run loop, error reporting with trace, option flags (`gc_stress`, `gc_log`, `heap_limit`, `max_steps`). |
| `builtins.c` | The natives of section 3.3. |
| `debug.c` | Disassembler (`--dis`), instruction trace (`--trace`). |
| `main.c` | CLI: `tarn [--dis] [--trace] [--gc-stress] [--gc-log] [--stats] [--heap-limit-mb N] FILE` (`FILE` = `-` is stdin). |
| `tw/` (M8) | `ast.[ch]`, `parse_ast.c` (Pratt parser building an AST, same rule table shape), `eval.c`, `main_tw.c`; reuses `value`, `object`, `table`, `builtins`. |

Every source file starts with a header comment (purpose, invariants, <= 10 lines): I must be able to explain every file in an interview.

### 4.2 Bytecode and VM (own design, ideas from Crafting Interpreters ch. 14-26)

Encoding: 1-byte opcode, operands u8 or u16 little-endian. `Function` = `{arity, upvalue_count, chunk, name}`.

| Group | Opcodes (operands) |
|---|---|
| literals | `CONST u16`, `NIL`, `TRUE`, `FALSE` |
| stack | `POP`, `POPN u8` |
| variables | `GETL u8`, `SETL u8` (peek: value stays), `GETG u16`, `SETG u16`, `DEFG u16`, `GETU u8`, `SETU u8`, `CLOSE_UPVAL` (close top slot, pop) |
| arithmetic | `ADD SUB MUL DIV MOD NEG NOT EQ NE LT LE GT GE` |
| jumps | `JMP u16`, `LOOP u16` (backward), `JMPF u16`, `JMPT u16` (peek, for `and`/`or`), `JMPF_POP u16` (pop; jump if falsy), `JMPF_UNWIND u16 u8` (pop; if falsy pop n more then jump) |
| calls | `CALL u8`, `INVOKE u16 u8 u16` (name const, argc, inline-cache index; the cache operand exists in every build), `RET`, `CLOSURE u16 {isLocal u8, index u8}*` |
| records | `REC u16 u8 {u16}*` (name const, n fields, field-name consts), `METHOD u16`, `GETF u16 u16`, `SETF u16 u16` (name const, cache index) |
| lists | `LIST u16` (n items), `INDEX`, `INDEX_SET`, `LEN` |
| loops | `RANGE_CHECK` (top two are numbers), `LIST_CHECK` (top is a list) |
| match | `LEN_EQ u8`, `LEN_GE u8`, `INDEXC u8`, `FIELDC u8`, `SLICE u8`, `REC_TEST u8`, `MATCH_FAIL` |

The table fixes semantics, not exact numbering; additions (e.g. superinstructions in M7) are documented in DESIGN.md.

**Frame layout.** `CallFrame{closure, ip, slots, ret_sp}`. `slots` points at the first parameter (slot 0 = first parameter, which is `self` for methods); the callee value is *not* in the frame. For `CALL argc` the stack holds `[callee, a1..an]`, `slots = &a1`, `ret_sp = &callee`. For `INVOKE` the stack holds `[recv, a1..an]`, `slots = &recv`, `ret_sp = &recv`, so the receiver is the `self` parameter with no shifting. `RET` closes upvalues `>= slots`, writes the result to `*ret_sp`, sets `sp = ret_sp + 1`. `FRAMES_MAX = 1000` call frames besides the script frame; overflow is the error `stack overflow`.

**Compile-time structure.** One `Compiler` per function with `locals[256]{name, depth, is_captured, pending}`, `upvalues[256]{index, is_local}`, `scope_depth`. Variable resolution order: local, then upvalue (recursive through enclosing compilers; a captured enclosing local gets `is_captured`; reuse an existing `(index,is_local)` entry), then global slot (D12). Scope exit emits `CLOSE_UPVAL` for captured locals and `POP`/`POPN` otherwise. Loop context records the scope depth at loop entry; `break`/`continue` emit the pops/closes for every local deeper than that depth, then a jump patched later. Jumps are emitted with a placeholder and patched (`patch_jump`); `LOOP` computes the backward offset.

Statement compilation:
- `if`: cond; `JMPF_POP else`; then; `JMP end`; else; patch.
- `while`: `top:` cond; `JMPF_POP exit`; body; `LOOP top`; `exit:`.
- `for i in a..b`: scope with hidden locals `cur` and `end`; `RANGE_CHECK`; `top:` `GETL cur; GETL end; LT; JMPF_POP exit`; inner scope with `i` = copy of `cur`; body; end inner scope (closes `i` if captured, which gives per-iteration capture); `continue` target: `GETL cur; CONST 1; ADD; SETL cur; POP; LOOP top`.
- `for x in list`: hidden `lst`, `idx`; `LIST_CHECK`; test `idx < LEN(lst)`; `x = lst[idx]` in an inner scope; same increment.
- `match` (D2): the scrutinee becomes a hidden local `S` (slot `s`). Per arm, `arm_base` = number of live locals. A pattern at *path* P (a compile-time stack of steps `INDEXC i`, `FIELDC i`; maximum depth 200) is tested by pushing the value `GETL s` followed by the path steps, then:
  - literal: `CONST lit; EQ; JMPF_UNWIND next_arm, k` (k = bindings currently on the stack for this arm);
  - list: `LEN_EQ n` or `LEN_GE n` then `JMPF_UNWIND`; sub-patterns recurse with the extended path; `..rest`: push path value, `SLICE n`, becomes a local;
  - record: push path value, push the value of `Name` (normal variable resolution), `REC_TEST n` (pops both; pushes bool; errors for non-record or arity mismatch), `JMPF_UNWIND`; sub-patterns recurse with `FIELDC i`;
  - binding `name`: push the path value; it simply stays on the stack as a new local (marked `pending` so later names in the same pattern cannot resolve to it); `_`: nothing.
  After the pattern: clear `pending`; guard: expr, `JMPF_UNWIND next_arm, k`; block; end arm scope (pops/closes the k bindings); `JMP match_end`; `next_arm:`. After the last arm emit `MATCH_FAIL`; `match_end:`; end scope pops `S`. Every failure site has no live temporaries, only bindings, which is why `JMPF_UNWIND` with a count is sufficient.

**Calls.** `CALL`: closure (arity check, frame push), native (arity range check, call, pop args and callee, push result), record type (argc must equal nfields; allocates instance with fields from the arguments), anything else `can only call functions and records`. `INVOKE`: receiver must be an instance (`only record instances have fields`); look the name up in `methods` (found: push frame with receiver as slot 0, arity check includes `self`: message reports the count without `self`); else in `field_index` (found: replace the receiver slot with the field value and `CALL` it as an ordinary function, receiver dropped); else `record 'P' has no method or field 'm'`.

**Closures and upvalues** (Lua 5.0 design, as taught in Crafting Interpreters ch. 25): `ObjUpvalue{location, closed, next}`; the VM keeps a singly linked list of open upvalues sorted by stack address (highest first); `capture_upvalue(slot)` reuses an existing entry for the same slot, else inserts a new one in order; `close_upvalues(last)` copies each open upvalue at or above `last` into `closed`, redirects `location` to it and unlinks it. `CLOSURE` captures with `frame->slots + index` (is_local) or the enclosing closure's upvalue.

**Errors**: `vm_error(fmt, ...)` formats the message and builds the trace from `frames[]` using the line table (`line_at(chunk, ip - code - 1)`), resets the stack, and `run()` returns `RUNTIME_ERROR`.

---

## 5. Method (every algorithm and its source)

1. **Pratt parsing**: Vaughan Pratt, "Top Down Operator Precedence" (POPL 1973); presentation after Bob Nystrom, "Pratt Parsers: Expression Parsing Made Easy" (2011) and Crafting Interpreters ch. 17: a rule table maps token to `{prefix, infix, precedence}`; `parse_precedence(p)` consumes a prefix, then loops while `p <= precedence(next)`; left associativity passes `prec+1` to the right operand, right associativity (assignment) passes `prec`. `can_assign` is true only when the entry precedence is `<= ASSIGN`.
2. **Single-pass compilation**: the Pratt handlers emit bytecode directly while parsing (no AST), as in Crafting Interpreters ch. 17-24; line numbers captured per D19.
3. **Upvalues**: section 4.2 (Lua 5.0 implementation paper, Ierusalimschy et al., 2005; Crafting Interpreters ch. 25).
4. **Mark-and-sweep GC** (McCarthy 1960; tri-colour abstraction, Dijkstra et al. 1978; Crafting Interpreters ch. 26). Objects are white (unmarked), gray (marked, on the gray stack) or black. Roots: value stack, frame closures, open-upvalue list, global slot array, the global-name table, the compiler chain (`vm.compiler`, every in-progress function and the constants being built), the `extra roots` stack used by natives and the compiler while an object is only held in a C local, inline-cache keys are plain ids so they hold no references. Algorithm: `collect()` = mark roots, trace gray stack (a separate `malloc`-backed array so growing it never re-enters the GC), `table_remove_white(intern_table)` (the intern table is a **weak** table), sweep the intrusive object list freeing unmarked objects and clearing marks, then `next_gc = max(bytes_allocated * 2, 1 MB)`. Stress mode (`--gc-stress`) calls `collect()` before every allocation that may grow the heap; `--gc-log` prints allocate/free/mark/collect lines to stderr. Rule enforced in review and by stress testing: *an object must be reachable from a root before the next allocation*.
5. **String interning**: every string is created through `intern(chars, len, hash)`; equality is a pointer compare, tables hash by `hash` field. (FNV-1a, Fowler/Noll/Vo.)
6. **Hash table**: open addressing with tombstones, `& (cap-1)`; capacity grows when `(count + tombstones + 1) > 0.75 * cap`.
7. **Number display**: section 3.3; cross-checked C vs Python on 10^6 random doubles in M3 (identical output required).
8. **Optimizations (M7)** (each with source and a hypothesis recorded before measuring):
   - *NaN-boxing*: IEEE-754 quiet NaN has 51 free payload bits; doubles stored raw, `QNAN = 0x7ffc000000000000`, objects `SIGN_BIT | QNAN | ptr` (x86-64 user pointers < 2^48; this host reports 48-bit virtual addresses; startup assert), `nil/false/true` as `QNAN | 1/2/3`; `==` special-cases NaN. Source: Crafting Interpreters ch. 30, SpiderMonkey/JavaScriptCore value formats. Hypothesis: smaller values, less stack traffic.
   - *Computed-goto dispatch*: GCC/clang "labels as values" (`&&label`, `goto *table[op]`): one indirect branch per opcode instead of one shared `switch` branch (better prediction). Source: GCC docs "Labels as Values"; Ertl & Gregg, "The Structure and Performance of Efficient Interpreters" (2003). Fallback to `switch` when the extension is unavailable.
   - *Inline caching* for `GETF`/`SETF`/`INVOKE`: a per-site cache `{shape_id, slot_or_method}`; on a hit skip the table lookup. Monomorphic caches only (D18 for the key). Source: Deutsch & Schiffman (1984); Hölzle, Chambers, Ungar, "Optimizing Dynamically-Typed Object-Oriented Languages with Polymorphic Inline Caches" (1991).
   - Candidates if the profile points there (not promised): `JMPF_POP` fused compare-jump superinstructions, an integer fast path for `%`, not interning long concatenation results.
9. **Differential random testing**: grammar-based generator of terminating programs (bounded loops, bounded recursion depth, no unbounded allocation), outputs compared between `ref`, `tarn`, `tarn-tw`; mismatches are bugs in one of them.
10. **libFuzzer** (LLVM docs): coverage-guided in-process fuzzing with `-fsanitize=fuzzer,address,undefined`, dictionary of keywords, seed corpus = golden programs.

---

## 6. Data and targets

No external datasets. Inputs are programs written for this project.

| Corpus | Where | Size / source |
|---|---|---|
| Golden programs | `tests/golden/<area>/*.tarn` + `.out` (+ `.err`) | >= 200 files, categories in 7.2. Expected files are produced by `make bless` from the Python reference and **reviewed by reasoning**; algorithm tests use independently known answers (fib(30)=832040, 168 primes below 1000, 92 solutions of 8 queens, ...). |
| Random programs | generated by `tools/gen_prog.py --seed S` | not stored; seeds logged; >= 20 000 programs compared. |
| Fuzz seeds | `fuzz/seeds/` copied from golden (<= 1 MB) | public-domain own files; `fuzz/tarn.dict` keywords/operators. |
| Benchmarks | `bench/tarn/*.tarn`, `bench/lua/*.lua`, `bench/py/*.py` | I write all three versions with the same algorithm, same output (checksum). |

Licences: all own work (MIT). Tools: clang/LLVM (Apache-2.0 with LLVM exception), CPython (PSF), Lua (MIT). Reachability checked from this host now: conda-forge, PyPI, lua.org, craftinginterpreters.com, llvm.org, gcc.gnu.org all respond; `lua` 5.5.0 and clang 23.1.7 with libFuzzer/ASan/UBSan/llvm-cov are in the conda environment; a test compile with `-fsanitize=fuzzer,address,undefined` finds a planted bug in < 1 s; valgrind 3.28 is on conda-forge (installed project-locally in M7 if needed); no `perf` (D16).

---

## 7. Repo layout, tests, milestones

### 7.1 Layout

```
SPEC.md PROGRESS.md DESIGN.md LANGUAGE.md PERF_LOG.md README.md LICENSE Makefile
.gitignore requirements.txt environment.yml
docs/ERRORS.md                 canonical error messages
src/                           C runtime (4.1)   src/tw/  tree-walker (M8)
ref/tarn_ref/                  Python reference (lexer.py parser.py interp.py values.py main.py __main__.py)
ref/tests/                     pytest for the reference alone
tests/golden/<area>/           *.tarn *.out [*.err]
tests/c/                       C unit tests (plain asserts)  tests/regress/ (fuzz and bug regressions as golden files)
tools/                         run_golden.py gen_prog.py difftest.py fmt_check.py bench.py plot.py cov.sh
fuzz/                          fuzz_compile.c fuzz_vm.c tarn.dict seeds/ run_fuzz.sh
bench/                         tarn/ lua/ py/ sizes.json
results/                       env.txt *.csv *.json *.png  (committed, small)
logs/ build/ corpora/ private/ .tools/   (gitignored)
```

Golden file rules: `X.tarn` with `X.out` (expected stdout, exact), optional `X.err` (expected stderr, exact). Expected exit code: 0 if no `.err`, 65 if `.err` starts with `[line`, 70 if it starts with `runtime error`. `tools/run_golden.py IMPL...` runs any implementation (`ref`, `tarn`, `tarn-asan-stress`, `tarn-tw`) in parallel on at most 2 workers and prints pass/fail counts; each test has a 10 s timeout (60 s under ASan stress).

### 7.2 Golden test areas (target counts, total >= 200)

lexer 15, expressions 25, statements/control flow 20, functions and closures 25 (including loop-variable capture and counters sharing an upvalue), records 20, `match` 25, lists/strings/builtins 20, syntax errors 20, runtime errors 25, GC-pressure programs 10 (build and drop many structures, cyclic lists, closures in loops), known-answer algorithms 10, nesting/limits 5. Each file is 3-40 lines and says in a `#` comment what it checks.

### 7.3 Milestones with acceptance checks

| M | Deliverable | Acceptance (all MUST) |
|---|---|---|
| M1 | `LANGUAGE.md` (one page), `docs/ERRORS.md`, `DESIGN.md` first draft | LANGUAGE.md fits one printed page (<= 80 lines of <= 100 columns) and agrees with section 3; ERRORS.md lists every message once; DESIGN.md has headings for each component with "why / alternative / trade-off". |
| M2 | Python reference interpreter | Lexer, Pratt parser to AST, tree-walking evaluator, same CLI/exit codes; standard library only; runs the whole golden suite; `pytest ref/tests` passes; `fmt_check` agrees with C `snprintf` on 10^6 random doubles (checked in M3 once C exists, but the Python side of the tool exists in M1-M3). |
| M3 | Golden suite (>= 200), runner, differential generator, `make bless` | `python tools/run_golden.py ref` 100 % pass; 5 hand-checked known-answer tests; `tools/difftest.py --n 1000 ref ref` smoke (self-diff) runs; generator produces programs covering every statement/expression/pattern form (coverage table in `tools/GEN_COVERAGE.md` printed by `--report`). |
| M4 | C front end + VM: lexer, compiler, VM, closures, records, lists, `match`, builtins | Release `tarn` passes 100 % of the golden suite (stdout, stderr, exit code identical to `.out/.err`); `--dis` works; 1000 differential programs identical to `ref`; line-coverage of `src/` by the golden suite >= 85 % (llvm-cov, report committed in `results/coverage.txt`). |
| M5 | GC | Mark-sweep with weak intern table, `--gc-stress`, `--gc-log`; the **whole golden suite passes under ASan+UBSan in stress mode** (`make test-asan-stress`, 0 sanitizer reports); GC unit tests (random object graphs, cycles, weak string table) pass in stress mode; a program that allocates 10x `next_gc` in garbage ends with bounded `bytes_allocated` (checked with `--stats`); shape-id regression test (D18). |
| M6 | Fuzzing: `fuzz_compile`, `fuzz_vm` harnesses, seeds, dictionary, `run_fuzz.sh`; campaign | Harnesses build and a 5-minute smoke on each is clean (counts toward the 8 h); campaign per section 8; report numbers from the logs; any crash is fixed, gets a regression test in `tests/regress/`, and is listed in the README. |
| M7 | Benchmarks, baselines, profile, 3 optimizations, PERF_LOG.md | Seven benchmarks (section 9.1) give identical output in Tarn, Lua, CPython; protocol of 9.2; profile output saved in `results/profile/`; each of NaN-boxing, computed goto, inline cache lands in its own commit with a PERF_LOG entry (hypothesis, profile evidence, change, before/after table, verdict, including regressions or no-ops); all golden tests still pass in every variant; ablation table complete. |
| M8 | `tarn-tw` | Passes >= 95 % of the golden suite *by name list* in PROGRESS.md (remaining failures explained) and 100 % of the benchmarks' outputs. If not met by the end of Step 3, drop it, reword [X] (section 9.3). |
| M9 | README, final results | Every number from a file in `results/` with the command that produced it; sections: results table first, architecture diagram, key plot, method, what did not work, reproduce, limits; Mermaid architecture; key plot embedded; "What didn't work" with numbers; reproduce steps with generic commands. |

---

## 8. Fuzzing plan (budget <= 8 CPU-hours on cores 3-4)

- Targets: `fuzz_compile` (source bytes -> `vm_init`, `compile`, `vm_free`; the VM runs with a tiny `next_gc` and GC logging off so collections happen *during* compilation; heap limit 256 MB) and `fuzz_vm` (compile, then run with `max_steps = 200000`, heap limit 64 MB, stdout to `/dev/null`). Both built `clang -O1 -g -fsanitize=fuzzer,address,undefined,float-cast-overflow -fno-sanitize-recover=all`.
- Flags: `-max_len=2048 -rss_limit_mb=2048 -timeout=5 -dict=fuzz/tarn.dict -print_final_stats=1 -artifact_prefix=private/crashes/`, `-fork=2` under `taskset -c 3,4` (the top process merges corpora; each child is one core), logs in `logs/`.
- Budget: smoke 5 min x 2 cores x 2 targets (0.33 CPU-h, run in Step 2), parser campaign `fuzz_compile` 2 cores x 2.5 h = 5 CPU-h, VM campaign `fuzz_vm` 2 cores x 1 h = 2 CPU-h; total 7.33, reserve 0.67 for a re-run after a fix. Every minute run counts; the README reports the exact total.
- [H] is the CPU-hours (wall x 2 cores) of the last uninterrupted `fuzz_compile` campaign on the **final** code; earlier campaigns that found crashes are listed separately with what they found. Report: wall time, CPU-hours, total executions (`stat::number_of_executed_units`), `cov`/`ft` at the end, minimized corpus size (`-merge=1`), crashes found/fixed.
- Crash policy: a crash is my bug. Reproducer stays in `private/` until fixed; the fix adds `tests/regress/fuzz_NNN.tarn` (a small reduced program, plus `.out/.err`); public files state counts and bug classes only.
- No timing runs while fuzzing (cores shared): order is benchmarks first (Step 3), campaign last (Step 4).

---

## 9. Measurement plan

### 9.1 Benchmarks (all with same algorithm in Tarn, Lua, Python; output must match exactly)

| Name | Algorithm | Notes |
|---|---|---|
| `fib` | recursive `fib(N)` | N=35 target |
| `loops` | nested `for i in 0..N`, `for j in 0..N`: `s = s + (i*j) % 7`; print s | ~9M iterations; Tarn numbers are doubles, Lua/CPython use ints: stated in README |
| `strbuild` | (a) `s = s + "x"` N times then `len(s)`; (b) push N small strings to a list then `join` | no result elision |
| `methods` | `rec Vec(x,y)` with `add`, `dot`, `scale`; 5M method calls in a loop accumulating a checksum | Lua: metatables; Python: class with `__slots__` |
| `bintrees` | build/check complete binary trees, depths 4, 8, 12, 16 with iteration counts as in the Benchmarks Game "binary-trees" idea | allocation + GC heavy; `rec Node(l, r)` / Lua tables / Python class |
| `sieve` | sieve of Eratosthenes on a list of N booleans, count primes | list index get/set |
| `closures` | `make_counter` closures called 10M times, plus a closure-composition chain | upvalues, dispatch through function values |

`bench/sizes.json` fixes `full` and `small` sizes, chosen once so the faster of Lua/CPython takes >= 0.5 s at `full`, and the Python reference interpreter takes <= 30 s at `small`.

### 9.2 Protocol

`tools/bench.py`: pinned with `taskset -c 3`; one warm-up run discarded; >= 7 timed runs per (benchmark, implementation), **interleaved** (round robin across implementations, so drift hits all equally); wall time and user+sys CPU time from `os.wait4`; median plus min-max reported; `uptime` load averages recorded before and after each series and written next to every number; results `results/bench_full.csv`, `results/bench_small.csv`, machine and versions `results/env.txt` (CPU model, kernel, clang, CPython 3.11.18, Lua 5.5.0, flags `-O2 -DNDEBUG`). The host runs at load 25-40, so absolute seconds are noisy; ratios of medians from interleaved runs are the claim.

### 9.3 Placeholders in the CV bullet

| Placeholder | Measurement | Wording rule |
|---|---|---|
| **[X]** | geometric mean over the five required benchmarks (`fib loops strbuild methods bintrees`) of `median(tarn-tw) / median(tarn final)` at `full` size, min-max across the five also reported | If `tarn-tw` exists and is correct: "[X]× faster than my tree-walking version". If not: "[X]× faster than my Python tree-walking reference interpreter (small inputs; includes the C-vs-Python gap)" or, better, drop the claim and use "within [a]× of Lua 5.5 and [b]× of CPython 3.11 on the same scripts" with the measured ratios. If the VM is slower than CPython or Lua on some benchmark, say which. |
| **[benchmarks]** | the five names above (plus `sieve`, `closures` in the README table) | List exactly those used for [X]. |
| **[N]** | tests: number of golden programs passing on both `ref` and `tarn` (and under ASan+stress) plus number of C unit tests; random differential programs reported separately as "[M] random programs" | Say what is counted ("[n1] golden programs, [n2] unit tests, [M] random differential programs"). |
| **[H]** | CPU-hours of the last uninterrupted `fuzz_compile` campaign on the final code (section 8) | "no crashes" only if true. If crashes were found and fixed: "found and fixed [K] crashes, then [H] CPU-hours clean". |

### 9.4 Experiments matrix, results table, plot

Implementations: `ref` (small only), `tarn-tw`, `tarn` baseline, `tarn` +goto, +nanbox, +ic (each alone), `tarn` all three (final), CPython 3.11, Lua 5.5. Benchmarks: the seven. Sizes: `full` (everything except `ref`), `small` (all including `ref`, used for a second speedup column). Extra experiments: GC cost (`--stats`: collections, bytes freed, GC ms) for `bintrees`; stress-mode slowdown on the golden suite; opcode histogram for `fib`, `methods`, `bintrees`.

Results table (README and `results/summary.md`): `benchmark | size | implementation | median s | min-max s | CPU s | load avg | speedup vs tarn-tw | vs CPython | vs Lua`. Ablation table: rows = 8 variants (2^3 toggles), columns = benchmarks, cells = median s and % vs baseline. **Key plot** `results/speedup.png`: grouped horizontal bars, one group per benchmark, bars = `tarn-tw`, `tarn` baseline, `tarn` final, CPython 3.11, Lua 5.5, y = speedup over `tarn-tw` (log scale), with a vertical line at 1; second plot `results/ablation.png`: per-optimization effect.

---

## 10. Resource plan

- CPU: cores 3 and 4 only. Builds `make -j2`; test runners use 2 workers under `taskset -c 3,4`; timing runs use core 3 only and nothing else heavy of mine runs meanwhile; fuzz uses both cores and nothing else runs.
- RAM <= 12 GB (fuzz `-rss_limit_mb=2048`; `tarn-tw` full-size runs checked to stay under 4 GB RSS with `/usr/bin/time -v`); disk <= 15 GB (builds < 300 MB, corpora < 300 MB, valgrind prefix < 500 MB).
- Long jobs (> 2 min): `setsid nohup ... > logs/NAME.log 2>&1 &`, poll; PROGRESS.md names any job intentionally left running across steps (the campaign in Step 4 finishes inside the step).
- No GPU, no network except package downloads from conda-forge/PyPI.
- Docker: not used.

---

## 11. Risks

| Risk | Mitigation |
|---|---|
| Two implementations disagree on corner cases (number printing, `%`, `floor(inf)`, error text) | frozen `docs/ERRORS.md`, `fmt_check` on 10^6 doubles, differential generator, explicit rules in 3.3. |
| Python reference too slow for 20 000 random programs | programs are small (<= 60 lines, bounded loops); 2 workers; the count is a floor, not a promise of speed. |
| GC rooting bugs (the usual source of heisenbugs) | stress mode in the golden suite from the day the GC lands; every `reallocate` path audited against "reachable before next allocation"; compiler chain rooted. |
| ASan stress is quadratic in heap size | golden programs are small; GC-pressure programs are sized for 60 s limit; benchmarks use `small` sizes under stress only for output checks. |
| Host load 25-40 makes timings noisy | pin core 3, interleave, >= 7 runs, median, report min-max and load; claim ratios only. |
| Lua 5.5 conda build flags unknown | recorded in `results/env.txt` as far as readable; stated as a limit. |
| VM not faster than Lua or CPython | report honestly; the claim then is vs `tarn-tw`; "What didn't work" documents it. |
| NaN-boxing and shape-id bugs | NaN round-trip unit tests; pointer-width assert; stress+ASan suite runs on all optimization variants. |
| Fuzzer finds a deep-recursion crash | D10 nesting limit; D11 call limit; fuzz_vm bounds steps and heap. |
| `tarn-tw` takes too long | M8 is dropped at the end of Step 3 and [X] reworded (9.3). |
| valgrind unsupported on this CPU | gprof + opcode histogram (D16). |
| Binary size/commit hygiene | no file > 5 MB committed; corpora, crashes and builds are gitignored. |

---

## Build steps

Each step ends with all its acceptance checks green, a commit per milestone (Conventional Commits, no trailers), and PROGRESS.md updated (what is done, numbers, deviations in "Decisions"). Run everything under `taskset -c 3,4`; the Makefile has `make test` (everything currently implemented), `make check` (test plus differential smoke).

### Step 1: Language, reference interpreter, tests (M1, M2, M3)

Goal: freeze the language and have an oracle plus a test corpus before any C exists.
- Write `LANGUAGE.md`, `docs/ERRORS.md`, `DESIGN.md` skeleton.
- Implement `ref/tarn_ref` (Pratt parser with the same rule-table structure and depth counter as the C compiler will have, on-demand lexer, evaluator in a big-stack thread, display-form and `%.{p}g` formatting, latin-1 I/O).
- Write >= 200 golden programs in the areas of 7.2, bless outputs from `ref`, review each `.out` by reasoning, including the known-answer set; `tools/run_golden.py`, `tools/gen_prog.py` with `--report`, `tools/difftest.py`, `tools/fmt_check.py` (Python side), `Makefile` targets for the above, pytest for the reference.
- Acceptance: `python tools/run_golden.py ref` = 100 % of >= 200 tests; `pytest ref/tests` green; generator `--report` shows every grammar production and pattern form produced at least 100 times in 5000 programs; `ref` runs `fib(22)` in a recorded time (sanity); depth-limit tests (nesting 200 vs 201, call depth 1000 vs 1001) pass; README is not required yet.

### Step 2: C VM, closures, records, match, GC, sanitizers, fuzz harnesses (M4, M5, M6 harness)

Goal: a correct C implementation, proven against the oracle, memory-safe under GC stress.
- Implement the files of 4.1 (baseline representation: tagged values, `switch` dispatch, hash lookups, shape ids, cache operands present but unused), Makefile variants `release`, `debug`, `asan`, `asan-stress` runs, `cov`, `fuzz`.
- GC as in 5.4 with stress and log; C unit tests in `tests/c/` (table, intern, chunk lines, number formatting, GC graphs).
- Differential run: 1000 programs `ref` vs `tarn`, then 20 000 programs over the step (log seeds and counts in `results/difftest.txt`); the Python vs C `fmt_check` on 10^6 doubles.
- Fuzz harnesses and the 5-minute smoke per target; coverage report.
- Acceptance: golden suite 100 % on `tarn` release, and 100 % on `tarn` ASan+UBSan with `--gc-stress` (0 reports); >= 20 000 differential programs with 0 mismatches (or each mismatch fixed in the right implementation, with a golden test added); line coverage >= 85 %; unit tests pass; smoke fuzz clean or crashes fixed with regression tests; `src/` files have header comments.

### Step 3: Performance (M7, M8)

Goal: measured speed-ups, honest baselines.
- Write the seven benchmarks in Tarn, Lua, Python with checksums; `bench/sizes.json`; `tools/bench.py`; `results/env.txt`.
- Baseline measurements for all implementations; profile (callgrind or gprof + `TARN_STATS` histogram), write the hypothesis for each optimization from the profile before implementing.
- Land NaN-boxing, computed goto, inline caching as separate commits with PERF_LOG.md entries; keep toggles; ablation over 8 variants; run golden + ASan stress on every variant that changed value representation or dispatch.
- Build `tarn-tw` (M8) by the middle of the step; if it is not passing by the end of the step, drop it and reword [X] per 9.3.
- Plots `results/speedup.png`, `results/ablation.png`, `results/summary.md`.
- Acceptance: all seven benchmarks print identical checksums in Tarn, Lua, CPython; protocol of 9.2 followed (>= 7 interleaved runs, median, min-max, load recorded); three PERF_LOG entries with before/after numbers; final VM >= baseline VM on the geometric mean (if not, say so and keep the faster configuration as default); `results/*.csv` regenerate with one documented command; [X] computed per 9.3 (or reworded); no regressions in golden/ASan suites.

### Step 4: Fuzz campaign, README, final numbers (M6 campaign, M9)

Goal: the hours claim and the finished repo.
- Run `fuzz_compile` 2 cores x 2.5 h, then `fuzz_vm` 2 cores x 1 h per section 8 on the final binary (background jobs, polled); fix and regress-test any crash, re-run the affected target within the reserve; minimize corpus; coverage of `src/` with the fuzz corpus added.
- Write README: results table first, Mermaid architecture, key plot, language tour, method, what I measured and how, "What didn't work" (with numbers: negative optimizations, crashes found, anything dropped), reproduce steps (generic commands, no host paths), limits (single-core timing on a shared host, double-only numbers vs Lua/CPython ints, no Unicode, no error recovery, no tail calls, no modules), the final CV bullet wording from 9.3 with the filled numbers, DESIGN.md interview crib (20 questions with short answers).
- Clean up: no running jobs, `.gitignore` honoured, nothing > 5 MB committed, PROGRESS.md final.
- Acceptance: fuzz report numbers (wall, CPU-hours, executions, corpus, `cov`/`ft`, crashes) in `results/fuzz.md` and README, total CPU-hours <= 8; every README number traceable to a file in `results/` plus its command; `make check` green from a clean clone; final commit.
