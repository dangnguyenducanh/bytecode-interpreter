# Generator coverage

Produced by `python tools/gen_prog.py --report --n 5000 --write tools/GEN_COVERAGE.md`.
`emitted` counts how often the generator produced the form over programs 0..4999.

| production / pattern form | description | count | programs containing it | counted on |
|---|---|---:|---:|---|
| `let_init` | letDecl with initializer | 84791 | 5000 | parsed AST |
| `let_noinit` | letDecl without initializer | 3540 | 2491 | generator |
| `fn_decl_global` | fnDecl at top level | 10382 | 4241 | parsed AST |
| `fn_decl_local` | fnDecl in a block or function | 4944 | 2798 | parsed AST |
| `rec_decl_fields` | recDecl with fields only | 2062 | 1745 | parsed AST |
| `rec_decl_methods` | recDecl with methods | 3143 | 2468 | parsed AST |
| `rec_decl_empty` | recDecl without fields | 570 | 553 | parsed AST |
| `rec_decl_local` | recDecl in a block | 1339 | 1122 | parsed AST |
| `expr_stmt` | expression statement | 151037 | 4933 | parsed AST |
| `if` | ifStmt | 33254 | 4790 | parsed AST |
| `if_else` | if ... else | 5864 | 2948 | parsed AST |
| `if_else_if` | if ... else if | 2912 | 1953 | parsed AST |
| `while` | whileStmt | 8089 | 3745 | parsed AST |
| `for_range` | for i in a..b | 8928 | 3884 | parsed AST |
| `for_list` | for x in list | 6106 | 3299 | parsed AST |
| `match` | matchStmt | 14435 | 4593 | parsed AST |
| `return_value` | return expr; | 33193 | 4835 | parsed AST |
| `return_bare` | return; | 1968 | 1645 | parsed AST |
| `break` | break; | 929 | 812 | parsed AST |
| `continue` | continue; | 801 | 706 | parsed AST |
| `block` | block statement | 114137 | 4922 | parsed AST |
| `assign_var` | assignment to a variable | 29844 | 4923 | parsed AST |
| `assign_field` | assignment to a field | 3187 | 2041 | parsed AST |
| `assign_index` | assignment to an index | 3808 | 2491 | parsed AST |
| `chain_assign` | a = b = c | 868 | 792 | parsed AST |
| `or` | or | 35057 | 4953 | parsed AST |
| `and` | and | 37080 | 4958 | parsed AST |
| `eq` | == | 15385 | 4440 | parsed AST |
| `ne` | != | 11322 | 4054 | parsed AST |
| `lt` | < | 14077 | 4409 | parsed AST |
| `le` | <= | 12882 | 4473 | parsed AST |
| `gt` | > | 10845 | 4218 | parsed AST |
| `ge` | >= | 4903 | 2868 | parsed AST |
| `add` | + on numbers | 22032 | 4803 | generator |
| `concat` | + on strings | 11522 | 3691 | generator |
| `sub` | - | 21869 | 4790 | generator |
| `mul` | * | 36305 | 4953 | parsed AST |
| `div` | / | 17266 | 4647 | parsed AST |
| `mod` | % | 17279 | 4675 | parsed AST |
| `neg` | unary - | 12914 | 4399 | parsed AST |
| `not` | not | 6481 | 3242 | parsed AST |
| `call` | call | 211941 | 4998 | parsed AST |
| `field_get` | field access | 11452 | 3136 | parsed AST |
| `index_get` | index on list | 16320 | 4522 | parsed AST |
| `string_index` | index on string | 3358 | 2288 | generator |
| `invoke` | method call | 2366 | 1168 | parsed AST |
| `num` | number literal | 309502 | 5000 | parsed AST |
| `num_float` | non-integer number literal | 21763 | 4814 | generator |
| `string` | string literal | 87095 | 4985 | parsed AST |
| `string_escape` | string with an escape | 6170 | 3179 | generator |
| `true` | true | 16152 | 4535 | parsed AST |
| `false` | false | 16048 | 4495 | parsed AST |
| `nil` | nil | 16930 | 4257 | parsed AST |
| `ident` | identifier | 575120 | 5000 | parsed AST |
| `group` | parenthesised expression | 81865 | 4999 | generator |
| `list_lit` | list literal | 29479 | 5000 | parsed AST |
| `anon_fn` | anonymous function | 9239 | 3632 | parsed AST |
| `closure_counter` | closure with captured variable | 2919 | 2122 | generator |
| `closure_in_loop` | closure created in a loop | 2115 | 1706 | generator |
| `pat_wild` | pattern _ | 14298 | 4197 | parsed AST |
| `pat_bind` | pattern name | 24402 | 4243 | parsed AST |
| `pat_num` | pattern number | 5456 | 2928 | parsed AST |
| `pat_neg` | pattern -number | 2826 | 2043 | parsed AST |
| `pat_str` | pattern string | 5008 | 2291 | parsed AST |
| `pat_true` | pattern true | 2629 | 1932 | parsed AST |
| `pat_false` | pattern false | 1119 | 1001 | parsed AST |
| `pat_nil` | pattern nil | 2238 | 1001 | parsed AST |
| `pat_list_empty` | pattern [] | 1347 | 1163 | parsed AST |
| `pat_list` | pattern [p, ...] | 10604 | 3350 | parsed AST |
| `pat_list_rest` | pattern [p, ..rest] | 5463 | 2566 | parsed AST |
| `pat_list_rest_wild` | pattern [p, .._] | 1346 | 1191 | parsed AST |
| `pat_rec` | pattern Name(p, ...) | 783 | 628 | parsed AST |
| `pat_guard` | arm guard | 3438 | 2272 | parsed AST |
| `pat_nested` | nested list pattern | 2854 | 1233 | generator |
| `builtin_print` | print | 103335 | 5000 | parsed AST |
| `builtin_str` | str | 10563 | 4181 | parsed AST |
| `builtin_len` | len | 20487 | 4824 | parsed AST |
| `builtin_push` | push | 3619 | 2464 | parsed AST |
| `builtin_pop` | pop | 587 | 543 | parsed AST |
| `builtin_join` | join | 4843 | 2770 | parsed AST |
| `builtin_sub` | sub | 3225 | 2276 | parsed AST |
| `builtin_floor` | floor | 10815 | 4200 | parsed AST |
| `builtin_sqrt` | sqrt | 6454 | 3440 | parsed AST |
| `builtin_type_of` | type_of | 3317 | 2255 | parsed AST |
| `builtin_error` | error | 4016 | 2810 | parsed AST |
| `runtime_error_tail` | program ending in a runtime error | 331 | 331 | generator |
| `mutated` | program with one mutated character | 318 | 318 | generator |

Forms emitted fewer than 100 times: none
