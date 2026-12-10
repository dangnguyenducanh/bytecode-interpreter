from conftest import run


def ok(src, want):
    code, out, err = run(src)
    assert (code, err) == (0, ""), err
    assert out == want


def fails(src, code_want, err_start, out=""):
    code, o, err = run(src)
    assert code == code_want
    assert err.startswith(err_start), err
    assert o == out


def test_closure_counters_are_independent():
    ok("fn mk() { let n = 0; return fn() { n = n + 1; return n; }; }\nlet a = mk(); let b = mk();\n"
       "print(a(), a(), b());", "1 2 1\n")


def test_loop_variable_is_fresh_per_iteration():
    ok("let fs = []; for i in 0..3 { push(fs, fn() { return i; }); }\nfor f in fs { print(f()); }", "0\n1\n2\n")


def test_while_body_block_is_fresh_per_iteration():
    ok("let fs = []; let i = 0; while i < 3 { let j = i; push(fs, fn() { return j; }); i = i + 1; }\n"
       "print(fs[0](), fs[2]());", "0 2\n")


def test_local_declared_later_is_not_visible_to_earlier_closure():
    fails("{ fn g() { return y; } let y = 2; print(g()); }", 70, "runtime error: undefined variable 'y'")


def test_local_not_visible_in_own_initializer():
    ok("let x = 10; { let x = x + 1; print(x); }", "11\n")


def test_global_defined_later_is_visible_to_function():
    ok("fn f() { return g; } let g = 5; print(f());", "5\n")


def test_equality_rules():
    ok("print(1 == 1, \"a\" == \"a\", [1] == [1], nil == false, 0 == false, 1 == \"1\");",
       "true true false false false false\n")
    ok("let n = 0; let nan = n / 1; print(1e308 * 10 - 1e308 * 10 == 1e308 * 10 - 1e308 * 10);", "false\n")


def test_and_or_return_operands():
    ok("print(0 and 2, nil or 3, false and 1, 1 or 2, nil and nil);", "2 3 false 1 nil\n")


def test_evaluation_order_in_calls_and_assignments():
    ok("let log = []; fn n(x) { push(log, x); return x; }\nfn f(a, b) { return a - b; }\n"
       "print(f(n(1), n(2)), log);\n"
       "let xs = [0, 0]; xs[n(0)] = n(5);\nprint(log);",
       "-1 [1, 2]\n[1, 2, 0, 5]\n")


def test_operands_evaluated_before_type_error():
    fails("fn n() { print(\"evaluated\"); return 1; }\nprint(\"s\" + n());", 70,
          "runtime error: operands must be two numbers or two strings", out="evaluated\n")


def test_assign_undefined_global_evaluates_rhs_first():
    fails("fn n() { print(\"rhs\"); return 1; }\nzz = n();", 70, "runtime error: undefined variable 'zz'", out="rhs\n")


def test_for_range_bounds_once_and_copy_semantics():
    ok("let n = 3; for i in 0..n { n = 9; i = i + 10; print(i); }", "10\n11\n12\n")


def test_for_list_rereads_length():
    ok("let xs = [1]; for x in xs { if len(xs) < 3 { push(xs, x + 1); } } print(xs);", "[1, 2, 3]\n")


def test_break_continue_and_blocks():
    ok("for i in 0..5 { let a = i; { let b = a; if b == 1 { continue; } if b == 3 { break; } print(b); } }", "0\n2\n")


def test_match_forms():
    ok("match [1, 2, 3] { [a, ..r] if a > 5 => { print(\"no\"); } [a, ..r] => { print(a, r); } }", "1 [2, 3]\n")
    ok("match [1] { [_, .._] => { print(\"nonempty\"); } }", "nonempty\n")
    ok("let t = 5; match 7 { t => { print(t); } } print(t);", "7\n5\n")
    ok("rec P(x, y)\nmatch P(1, 2) { P(a, 2) => { print(a); } }", "1\n")
    fails("match 3 { 1 => { } }", 70, "runtime error: no match arm matched")


def test_record_pattern_errors_before_subject_check():
    fails("rec P(x, y)\nmatch 5 { P(a) => { } }", 70,
          "runtime error: record pattern 'P' has 1 sub-patterns but the record has 2 fields")
    fails("let N = 1;\nmatch 5 { N(a) => { } }", 70, "runtime error: 'N' is not a record")


def test_methods_and_fields():
    ok("rec C(n) { fn inc(self) { self.n = self.n + 1; return self; } }\nlet c = C(0); c.inc().inc(); print(c);", "C(2)\n")
    ok("rec F(f)\nprint(F(fn(x) { return x * 2; }).f(4));", "8\n")
    fails("rec R(x) { fn m(self) { return 1; } }\nprint(R(1).m);", 70, "runtime error: record 'R' has no field 'm'")


def test_record_declared_in_loop_makes_distinct_types():
    ok("let ts = []; for i in 0..2 { rec T(v) {} push(ts, T); } print(ts[0] == ts[1], ts[0] == ts[0]);", "false true\n")


def test_modulo_and_division():
    ok("print(-7 % 3, 7 % -3, 5.5 % 2);", "-1 1 1.5\n")
    fails("print(1 % 0);", 70, "runtime error: modulo by zero")
    fails("print(1 / 0);", 70, "runtime error: division by zero")
    fails("print(1 % (1e308 * 10));", 70, "runtime error: operands of '%' must be finite")


def test_index_errors_check_container_first():
    fails("print(5[\"x\"]);", 70, "runtime error: can only index lists and strings")
    fails("print([1][1.5]);", 70, "runtime error: index must be an integer")
    fails("print([1][-1]);", 70, "runtime error: index out of range")
    fails("let s = \"ab\"; s[0] = \"c\";", 70, "runtime error: can't assign to a string index")


def test_trace_lines_and_names():
    code, out, err = run("fn inner() { return nil + 1; }\nlet f = fn() { return inner(); };\nrec R() { fn m(self) { return f(); } }\nR().m();")
    assert code == 70
    assert err == ("runtime error: operands must be two numbers or two strings\n  [line 1] in inner()\n"
                   "  [line 2] in <anonymous>()\n  [line 3] in m()\n  [line 4] in <script>\n")


def test_builtin_arity_and_errors():
    fails("len();", 70, "runtime error: expected 1 arguments but got 0")
    fails("error(\"custom\");", 70, "runtime error: custom\n  [line 1] in <script>")
    ok("print(sub(\"hello\", 1, 3), floor(-0.5), sqrt(16), join([\"a\", \"b\"], \"-\"), type_of(print));", "el -1 4 a-b fn\n")


def test_stdout_flushed_before_error():
    fails("print(1);\nprint(x);", 70, "runtime error: undefined variable 'x'", out="1\n")


def test_syntax_error_runs_nothing():
    code, out, err = run("print(1);\nlet = ;")
    assert (code, out) == (65, "")
    assert err == "[line 2] syntax error at '=': expected variable name\n"


def test_string_bytes_roundtrip_latin1():
    code, out, err = run('print(len("é"), "é" == "é");')
    assert out == "1 true\n"
