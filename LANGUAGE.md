# Tarn in one page

Tarn is a small dynamic language. A program is a list of declarations run top to bottom; files end
in `.tarn`.

**Lexical.** Source is bytes. `#` starts a comment. Identifiers are `[A-Za-z_][A-Za-z0-9_]*`; `_`
alone is only a wildcard inside patterns. Keywords: `let fn rec if else while for in match return
break continue and or not true false nil`. Numbers: `12`, `3.5`, `1e-3` (a `.` joins a number only
if a digit follows, so `0..10` is `0 .. 10`). Strings: `"..."` on one line with escapes `\n \t \r
\0 \\ \" \xHH`.

**Values.** `nil`, `true`/`false`, numbers (one type, IEEE double; `3.0` prints as `3`), strings
(immutable bytes), lists, functions, record types and record instances. Only `nil` and `false` are
falsy (`0`, `""` and `[]` are truthy). `==` compares numbers, strings, bools and nil by value and
everything else by identity; different types are never equal. `<` `<=` `>` `>=` take numbers only.
`+` adds numbers or joins strings; `- * / %` need numbers (`%` is `fmod`; `/` and `%` by 0 are
errors). `and` / `or` short-circuit and return one of their operands; `not` returns a bool.

**Variables.** `let x = 1;` (no initializer: `nil`). At top level `let` makes a global
(redefinition is allowed, reading one that was never defined is a runtime error); inside a block
it makes a local that is visible only after its declaration and not in its own initializer.
Assignment `x = e` is an expression (right associative); targets are names, `obj.field` and
`list[i]`.

**Control flow.** `if c { } else if c { } else { }`, `while c { }`, `for i in a..b { }` (counts
`a, a+1, ... < b`, bounds evaluated once), `for x in list { }`, `break`, `continue`, `return e;`.
Conditions have no parentheses and bodies are always braces. Every loop iteration gets fresh
variables.

**Functions.** `fn add(a, b) { return a + b; }` or an expression `fn(a) { return a; }`. Functions
are values and closures capture variables by reference. The argument count must match exactly. At
most 255 parameters and 1000 nested calls. A statement cannot start with an anonymous function.

**Records.** `rec Point(x, y) { fn norm2(self) { return self.x * self.x + self.y * self.y; } }`
declares a type; `Point(1, 2)` builds an instance, `p.x` / `p.x = 3` read and write a fixed field,
`p.norm2()` calls a method (the first parameter must be `self`). Methods cannot be read as values,
a field holding a function is called as `p.f(a)` without `self`. No inheritance. `rec P(x, y)`
alone (no braces) declares a record without methods.

**Lists and strings.** `[1, "a", [2]]`, `xs[i]`, `xs[i] = v`; the index must be an integer inside
`[0, len)`. `s[i]` is a one-byte string; strings cannot be assigned to.

**match (the language's own feature).** `match e { pattern [if guard] => { ... } ... }` tries the
arms in order; the first match whose guard is truthy runs; no arm matching is a runtime error.
Patterns: `_` anything; `name` anything, bound (never a comparison); a literal `3 -1 "a" true
false nil`; `[p1, p2]` a list of exactly that length; `[p1, ..rest]` at least that long, `rest` a
new list (`.._` ignores it); `Name(p1, p2)` an instance of record `Name` with matching fields.

**Builtins.** `print(...)` (args separated by a space) `str len push pop join sub floor sqrt
type_of clock error`. Strings print raw at top level and quoted inside lists and instances.

**Errors.** A syntax error stops everything before any code runs (exit 65, first error only). A
runtime error prints `runtime error: ...` and a stack trace to stderr, exit 70. Exact texts:
`docs/ERRORS.md`.

    rec Node(val, next) {
      fn sum(self) { if self.next == nil { return self.val; } return self.val + self.next.sum(); }
    }
    fn sum(xs) { match xs { [] => { return 0; } [h, ..t] => { return h + sum(t); } } }
    print(sum([1, 2, 3, 4]), Node(1, Node(2, nil)).sum());   # 10 3
