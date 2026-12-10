# Canonical error messages

Every implementation (`ref`, `tarn`, `tarn-tw`) prints these texts byte for byte. `%s`, `%d` stand for the
name or number in question. A test (`ref/tests/test_errors_doc.py`) checks that this file and the reference
sources contain exactly the same set of messages; the first column is the contract, the other columns say
where an error is reported and when.

## Output and exit codes

| case | stderr | exit |
|---|---|---|
| syntax error (first one only, nothing runs) | `[line N] syntax error at 'LEXEME': MESSAGE` | 65 |
| syntax error at end of input | `[line N] syntax error at end: MESSAGE` | 65 |
| lexer error | `[line N] syntax error: MESSAGE` | 65 |
| runtime error | `runtime error: MESSAGE`, then one `  [line N] in NAME()` per active frame, innermost first, last `  [line N] in <script>` | 70 |
| wrong command line | usage text | 64 |
| unreadable file | one line naming the file | 66 |

`N` of a frame is the line of the token that introduces the operation in progress in that frame: the
operator, the `(` of a call, the `[` of an index, the `.` of a field access or method call, the name token of a
variable read or assignment, the `for` keyword for loop-header errors, the `match` keyword for
`no match arm matched`, the pattern's record name for record-pattern errors. A method frame is named by its method name,
a function literal `<anonymous>()`. stdout is flushed before stderr is written. The end-of-input token is on the line
after the last newline of the file. `LEXEME` is the raw source text of the token (a string literal keeps its quotes).

## Lexer errors (no `at`; reported when the offending token is scanned)

| message | when |
|---|---|
| `unexpected character '%s'` | a printable ASCII character that starts no token (for example `@`, `$`, `?`, a lone `!`) |
| `unexpected byte 0x%02X` | any other byte (control bytes, NUL, bytes >= 0x80 outside strings); two uppercase hex digits |
| `malformed number` | a number immediately followed by a letter, digit or `_` (`12abc`, `1e`, `0x10`) |
| `unterminated string` | end of input or a raw newline before the closing quote, also a backslash at the end of the line |
| `invalid escape '\%s'` | backslash followed by a printable character that is not `n t r 0 \ " x` |
| `invalid escape byte 0x%02X` | backslash followed by a non-printable byte |
| `invalid escape '\x'` | `\x` not followed by two hex digits |

The lexer is on demand with one token of parser lookahead: a lexer error is raised when the token becomes the
parser's *current* token, so a parse error at the token before it wins.

## Syntax and compile errors

"current" = the next unconsumed token; "previous" = the token just consumed.

| message | reported at | when |
|---|---|---|
| `expected expression` | current | a token that cannot start an expression where one is required |
| `expected ';' after expression` | current | expression statement |
| `expected ';' after variable declaration` | current | `let` |
| `expected variable name` | current | `let` not followed by an identifier |
| `expected function name` | current | `fn` at the start of a declaration/statement not followed by a name (a statement cannot start with an anonymous function) |
| `expected '(' after function name` | current | |
| `expected '(' after method name` | current | |
| `expected '(' after 'fn'` | current | function literal |
| `expected parameter name` | current | |
| `expected ')' after parameters` | current | |
| `expected '{' before function body` | current | |
| `expected '}' after block` | current | block, function body, also at end of input |
| `expected record name` | current | |
| `expected '(' after record name` | current | |
| `expected field name` | current | |
| `expected ')' after fields` | current | |
| `expected 'fn' or '}' in record body` | current | |
| `expected method name` | current | |
| `expected '}' after record body` | current | |
| `expected '{' after if condition` | current | |
| `expected 'if' or '{' after 'else'` | current | |
| `expected '{' after while condition` | current | |
| `expected loop variable name` | current | |
| `expected 'in' after loop variable` | current | |
| `expected '{' after for header` | current | |
| `expected '{' after match value` | current | |
| `expected '}' after match arms` | current | |
| `expected '=>' after pattern` | current | |
| `expected '{' after '=>'` | current | |
| `expected pattern` | current | |
| `expected number after '-'` | current | pattern `-` not followed by a number |
| `expected name or '_' after '..'` | current | list pattern |
| `expected ']' after list pattern` | current | |
| `expected ')' after record pattern` | current | |
| `expected ')' after expression` | current | grouping |
| `expected ')' after arguments` | current | call or method call |
| `expected ']' after list items` | current | list literal |
| `expected ']' after index` | current | |
| `expected field name after '.'` | current | |
| `expected ';' after return value` | current | `return` with or without a value |
| `expected ';' after '%s'` | current | `break` / `continue` |
| `'..' must be the last element of a list pattern` | current (the `,` after `..name`) | |
| `nesting too deep` | current | the nesting counter exceeds 200 (see below) |
| `invalid assignment target` | previous (the `=`) | `=` after something that is not a name, field or index |
| `'_' is reserved` | previous | `_` declared or used outside a pattern |
| `variable '%s' already declared in this scope` | previous (the name) | local `let`, local `fn`, local `rec`; parameters and body share one scope |
| `duplicate parameter '%s'` | previous (the name) | |
| `duplicate field '%s'` | previous (the name) | |
| `duplicate method '%s'` | previous (the name) | |
| `method '%s' conflicts with a field` | previous (the name) | |
| `first parameter of a method must be 'self'` | previous (the parameter), or current when the method has no parameter | |
| `duplicate binding '%s' in pattern` | previous (the name) | also `..name` |
| `'return' outside of a function` | previous (`return`) | checked before the rest of the statement is parsed |
| `'%s' outside of a loop` | previous (`break` / `continue`) | a function body starts a new loop context |
| `can't have more than 255 parameters` | previous | raised after the 256th parameter name |
| `can't have more than 255 arguments` | previous | raised after the 256th argument expression is parsed |
| `can't have more than 255 patterns in one list or record pattern` | previous | raised after the 256th sub-pattern |

**Nesting counter.** `depth` is increased on entry of `parse_precedence`, `declaration`, `statement` and `pattern`
(`declaration` calls `statement`, so one nested statement costs two) and the error is raised when it exceeds 200. A
block costs 2 levels, a parenthesis, list literal, call argument or unary operator costs 1, a list/record pattern
level 1, an `else if` 1.

**Order.** A lexer error is raised when its token is scanned (one token ahead of the parser); the first error
in the token stream wins and nothing runs. The checks above are done at the point of the token stream named in
"reported at", exactly where a single-pass compiler would do them.

## Runtime errors

| message | line | when |
|---|---|---|
| `undefined variable '%s'` | the name | read or assignment of a global that was never defined (the right side of an assignment runs first) |
| `operands must be two numbers or two strings` | the `+` | after both operands are evaluated |
| `operands must be numbers` | the operator | `- * / < <= > >=` (and `%`) with a non-number |
| `operand must be a number` | the `-` | unary minus |
| `division by zero` | the `/` | divisor is 0 (also 0/0) |
| `modulo by zero` | the `%` | divisor is 0 |
| `operands of '%' must be finite` | the `%` | an operand is nan or infinite (checked after the zero test) |
| `can only call functions and records` | the `(` | callee is not a function, native or record type; checked after the arguments are evaluated |
| `expected %d arguments but got %d` | the `(` or `.` | arity of functions, natives, record constructors (field count) and methods (not counting `self`) |
| `stack overflow` | the call | more than 1000 active call frames besides the script; checked after the arity check |
| `index must be an integer` | the `[` | index not a finite integral number; checked after the container type |
| `index out of range` | the `[` | index < 0 or >= length |
| `can only index lists and strings` | the `[` | |
| `can't assign to a string index` | the `[` | |
| `only record instances have fields` | the `.` | field read/write or method call on a non-instance (arguments and the assigned value are evaluated first) |
| `record '%s' has no field '%s'` | the `.` | read or write; also a method name used as a value |
| `record '%s' has no method or field '%s'` | the `.` | method call |
| `range bounds must be numbers` | `for` | both bounds are evaluated first |
| `can only iterate over lists and ranges` | `for` | |
| `no match arm matched` | `match` | |
| `'%s' is not a record` | the pattern's name | record pattern whose name is not a record type; checked before the subject is looked at |
| `record pattern '%s' has %d sub-patterns but the record has %d fields` | the pattern's name | checked before the subject is looked at |
| `len() expects a string or list` | the call | builtin errors are reported at the call's `(` |
| `push() expects a list` | the call | |
| `pop() expects a list` | the call | |
| `pop from empty list` | the call | |
| `join() expects a list of strings and a string` | the call | |
| `sub() expects a string and integers` | the call | |
| `substring range out of bounds` | the call | not `0 <= i <= j <= len` |
| `floor() expects a number` | the call | |
| `sqrt() expects a number` | the call | |
| `sqrt of negative number` | the call | |
| `error() expects a string` | the call | |

`error(msg)` raises a runtime error whose message is exactly `msg`.
