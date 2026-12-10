#!/usr/bin/env python3
"""Grammar-based generator of random, terminating Tarn programs.

  tools/gen_prog.py --seed 7                 print program number 7 to stdout
  tools/gen_prog.py --report --n 5000        coverage table over programs 0..4999
  tools/gen_prog.py --report --n 5000 --write tools/GEN_COVERAGE.md

The programs are used for differential testing (tools/difftest.py): every
implementation must print the same stdout, stderr and exit code.

How termination is guaranteed (so no run needs a timeout in the normal case):
  * `for` ranges use small literal bounds; `for x in list` bodies never push;
  * `while` loops are `while c < K` with a protected counter that is the first
    statement of the body (so `continue` is safe);
  * user functions take a fuel parameter and recurse only with `n - 1`;
    calls into earlier functions use literal fuel <= 2 and only at loop depth <= 1;
  * only straight-line top-level code pushes to lists (function bodies never
    change a list's length), so aliasing cannot grow a list that is being walked.
Typing is tracked loosely (num, str, bool, list of 3 numbers, record instance,
function) so most programs run to the end; about 6% end with a deliberate
runtime error and about 6% are mutated by one character so the lexer and
parser error paths are compared too.
"""

import argparse
import os
import random
import sys

# Every grammar production / pattern form the report checks (name, description).
COVERAGE = [
    ("let_init", "letDecl with initializer"), ("let_noinit", "letDecl without initializer"),
    ("fn_decl_global", "fnDecl at top level"), ("fn_decl_local", "fnDecl in a block or function"),
    ("rec_decl_fields", "recDecl with fields only"), ("rec_decl_methods", "recDecl with methods"),
    ("rec_decl_empty", "recDecl without fields"), ("rec_decl_local", "recDecl in a block"),
    ("expr_stmt", "expression statement"), ("if", "ifStmt"), ("if_else", "if ... else"),
    ("if_else_if", "if ... else if"), ("while", "whileStmt"), ("for_range", "for i in a..b"),
    ("for_list", "for x in list"), ("match", "matchStmt"), ("return_value", "return expr;"),
    ("return_bare", "return;"), ("break", "break;"), ("continue", "continue;"), ("block", "block statement"),
    ("assign_var", "assignment to a variable"), ("assign_field", "assignment to a field"),
    ("assign_index", "assignment to an index"), ("chain_assign", "a = b = c"),
    ("or", "or"), ("and", "and"), ("eq", "=="), ("ne", "!="), ("lt", "<"), ("le", "<="), ("gt", ">"), ("ge", ">="),
    ("add", "+ on numbers"), ("concat", "+ on strings"), ("sub", "-"), ("mul", "*"), ("div", "/"), ("mod", "%"),
    ("neg", "unary -"), ("not", "not"), ("call", "call"), ("field_get", "field access"),
    ("index_get", "index on list"), ("string_index", "index on string"), ("invoke", "method call"),
    ("num", "number literal"), ("num_float", "non-integer number literal"), ("string", "string literal"),
    ("string_escape", "string with an escape"), ("true", "true"), ("false", "false"), ("nil", "nil"),
    ("ident", "identifier"), ("group", "parenthesised expression"), ("list_lit", "list literal"),
    ("anon_fn", "anonymous function"), ("closure_counter", "closure with captured variable"),
    ("closure_in_loop", "closure created in a loop"),
    ("pat_wild", "pattern _"), ("pat_bind", "pattern name"), ("pat_num", "pattern number"),
    ("pat_neg", "pattern -number"), ("pat_str", "pattern string"), ("pat_true", "pattern true"),
    ("pat_false", "pattern false"), ("pat_nil", "pattern nil"), ("pat_list_empty", "pattern []"),
    ("pat_list", "pattern [p, ...]"), ("pat_list_rest", "pattern [p, ..rest]"),
    ("pat_list_rest_wild", "pattern [p, .._]"), ("pat_rec", "pattern Name(p, ...)"),
    ("pat_guard", "arm guard"), ("pat_nested", "nested list pattern"),
    ("builtin_print", "print"), ("builtin_str", "str"), ("builtin_len", "len"), ("builtin_push", "push"),
    ("builtin_pop", "pop"), ("builtin_join", "join"), ("builtin_sub", "sub"), ("builtin_floor", "floor"),
    ("builtin_sqrt", "sqrt"), ("builtin_type_of", "type_of"), ("builtin_error", "error"),
    ("runtime_error_tail", "program ending in a runtime error"), ("mutated", "program with one mutated character"),
]
COVERAGE_NAMES = [c[0] for c in COVERAGE]

PRINTABLE = "abcdefghijklmnopqrstuvwxyz"


class Gen:
    def __init__(self, seed):
        self.r = random.Random(seed)
        self.cov = dict.fromkeys(COVERAGE_NAMES, 0)
        self.lines = []
        self.ind = 0
        self.n = 0  # name counter
        self.scopes = [{}]  # name -> (type, protected)
        self.recs = []  # (name, nfields, [method names])
        self.loop_depth = 0
        self.in_fn = 0
        self.no_push = 0
        self.in_loop = 0  # inside a loop of the current function, for break/continue
        self.budget = 0

    # ----------------------------------------------------------------- helpers
    def c(self, name, k=1):
        self.cov[name] += k

    def coin(self, p):
        return self.r.random() < p

    def pick(self, xs):
        return self.r.choice(xs)

    def fresh(self, prefix="v"):
        self.n += 1
        return "%s%d" % (prefix, self.n)

    def emit(self, s):
        self.lines.append("  " * self.ind + s)

    def declare(self, name, typ, protected=False):
        self.scopes[-1][name] = (typ, protected)

    def visible(self, typ, writable=False):
        out = []
        for sc in self.scopes:
            for name, (t, prot) in sc.items():
                if t == typ and not (writable and prot):
                    out.append(name)
        return out

    def push_scope(self):
        self.scopes.append({})

    def pop_scope(self):
        self.scopes.pop()

    # ----------------------------------------------------------------- literals
    def num_lit(self):
        if self.coin(0.12):
            self.c("num_float")
            return self.pick(["0.5", "1.25", "2.5", "0.1", "3.75", "10.5"])
        self.c("num")
        return str(self.r.randint(0, 20))

    def str_lit(self):
        self.c("string")
        n = self.r.randint(2, 5)
        s = "".join(self.r.choice(PRINTABLE) for _ in range(n))
        if self.coin(0.15):
            self.c("string_escape")
            s += self.pick(["\\n", "\\t", "\\\"", "\\\\", "\\x41"])
        return '"%s"' % s

    # ----------------------------------------------------------------- expressions
    def expr_num(self, d=0):
        r = self.r
        vs = self.visible("num")
        if d >= 3 or self.coin(0.3):
            if vs and self.coin(0.6):
                self.c("ident")
                return self.pick(vs)
            return self.num_lit()
        k = r.random()
        if k < 0.30:
            op = self.pick(["add", "sub", "mul"])
            self.c(op)
            sym = {"add": "+", "sub": "-", "mul": "*"}[op]
            return "%s %s %s" % (self.expr_num(d + 1), sym, self.paren_num(d + 1))
        if k < 0.38:
            self.c("div")
            return "%s / %s" % (self.paren_num(d + 1), self.pick(["2", "4", "0.5", "8", "3"]))
        if k < 0.46:
            self.c("mod")
            return "%s %% %s" % (self.paren_num(d + 1), self.pick(["2", "3", "5", "7"]))
        if k < 0.52:
            self.c("neg")
            return "-%s" % self.paren_num(d + 1)
        if k < 0.58:
            self.c("group")
            return "(%s)" % self.expr_num(d + 1)
        if k < 0.66:
            lists = self.visible("list")
            if lists:
                self.c("index_get")
                return "%s[%d]" % (self.pick(lists), r.randint(0, 2))
            self.c("builtin_len")
            return "len(%s)" % self.expr_str(d + 1)
        if k < 0.72:
            self.c("builtin_len")
            return "len(%s)" % self.pick(self.visible("list") or ['"ab"'])
        if k < 0.77:
            self.c("builtin_floor")
            return "floor(%s)" % self.expr_num(d + 1)
        if k < 0.80:
            self.c("builtin_sqrt")
            e = self.paren_num(d + 1)
            return "sqrt(%s * %s)" % (e, e)
        fns = self.visible("userfn")
        if k < 0.88 and fns and self.loop_depth <= 1 and self.budget > 0:
            self.budget -= 1
            name = self.pick(fns)
            self.c("call")
            return "%s(%d, %s)" % (name, r.randint(0, 2), self.expr_num(d + 1))
        if k < 0.94:
            recs = self.rec_instances()
            if recs:
                name, rec = self.pick(recs)
                if rec[2] and self.coin(0.6) and self.budget > 0:
                    self.budget -= 1
                    self.c("invoke")
                    return "%s.%s(%s)" % (name, self.pick(rec[2]), self.expr_num(d + 1))
                if rec[1]:
                    self.c("field_get")
                    return "%s.f%d" % (name, r.randrange(rec[1]))
        if k < 0.97:
            fs = self.visible("fn")
            if fs:
                self.c("call")
                return "%s(%s)" % (self.pick(fs), self.expr_num(d + 1))
        # conditional value
        self.c("and")
        self.c("or")
        return "(%s and %s or %s)" % (self.paren_bool(d + 1), self.num_lit(), self.num_lit())

    def paren_num(self, d):
        e = self.expr_num(d)
        if " " in e and not (e.startswith("(") and e.endswith(")") and e.count("(") == 1):
            self.c("group")
            return "(%s)" % e
        return e

    def rec_instances(self):
        out = []
        for sc in self.scopes:
            for name, (t, prot) in sc.items():
                if t.startswith("rec:"):
                    for rec in self.recs:
                        if rec[0] == t[4:]:
                            out.append((name, rec))
        return out

    def expr_str(self, d=0):
        r = self.r
        vs = self.visible("str")
        if d >= 3 or self.coin(0.35):
            if vs and self.coin(0.6):
                self.c("ident")
                return self.pick(vs)
            return self.str_lit()
        k = r.random()
        if k < 0.35:
            self.c("concat")
            return "%s + %s" % (self.expr_str(d + 1), self.expr_str(d + 1))
        if k < 0.55:
            self.c("builtin_str")
            return "str(%s)" % self.pick([self.expr_num(d + 1), self.expr_bool(d + 1), "nil", self.pick(self.visible("list") or ["[1]"])])
        if k < 0.65:
            self.c("builtin_sub")
            self.c("string")
            return "sub(%s, 0, 1)" % self.pick(vs or [self.str_lit()])
        if k < 0.75:
            self.c("string_index")
            return "%s[0]" % self.pick(vs or [self.str_lit()])
        if k < 0.85:
            self.c("builtin_type_of")
            return "type_of(%s)" % self.pick([self.expr_num(d + 1), self.str_lit(), self.expr_bool(d + 1), "nil", "print"])
        self.c("builtin_join")
        self.c("list_lit")
        return "join([%s, %s], %s)" % (self.str_lit(), self.expr_str(d + 1), self.str_lit())

    def expr_bool(self, d=0):
        r = self.r
        vs = self.visible("bool")
        if d >= 3 or self.coin(0.2):
            if vs and self.coin(0.5):
                self.c("ident")
                return self.pick(vs)
            if self.coin(0.15):
                self.c("nil")
                return "(nil == nil)"
            v = self.coin(0.5)
            self.c("true" if v else "false")
            return "true" if v else "false"
        k = r.random()
        if k < 0.45:
            op = self.pick(["lt", "le", "gt", "ge", "eq", "ne"])
            self.c(op)
            sym = {"lt": "<", "le": "<=", "gt": ">", "ge": ">=", "eq": "==", "ne": "!="}[op]
            return "%s %s %s" % (self.paren_num(d + 1), sym, self.paren_num(d + 1))
        if k < 0.55:
            self.c("not")
            return "not %s" % self.paren_bool(d + 1)
        if k < 0.70:
            self.c("and")
            return "%s and %s" % (self.paren_bool(d + 1), self.paren_bool(d + 1))
        if k < 0.82:
            self.c("or")
            return "%s or %s" % (self.paren_bool(d + 1), self.paren_bool(d + 1))
        if k < 0.90:
            self.c("eq")
            return "%s == %s" % (self.expr_str(d + 1), self.expr_str(d + 1))
        self.c("ne")
        return "%s != %s" % (self.pick(self.visible("list") or ["[]"]), self.pick(self.visible("list") or ["[]"]))

    def paren_bool(self, d):
        e = self.expr_bool(d)
        if " " in e:
            self.c("group")
            return "(%s)" % e
        return e

    def expr_list(self, d=0):
        self.c("list_lit")
        return "[%s, %s, %s]" % (self.expr_num(d + 1), self.expr_num(d + 1), self.expr_num(d + 1))

    # ----------------------------------------------------------------- statements
    def stmt_print(self):
        self.c("builtin_print")
        parts = []
        for _ in range(self.r.randint(1, 3)):
            t = self.pick(["num", "num", "str", "bool", "list"])
            if t == "num":
                parts.append(self.expr_num(1))
            elif t == "str":
                parts.append(self.expr_str(1))
            elif t == "bool":
                parts.append(self.expr_bool(1))
            else:
                vs = self.visible("list")
                if vs:
                    parts.append(self.pick(vs))
                else:
                    parts.append(self.expr_list(1))
        self.emit("print(%s);" % ", ".join(parts))

    def stmt_let(self):
        t = self.pick(["num", "num", "num", "str", "bool", "list"])
        name = self.fresh()
        if self.coin(0.06):
            self.c("let_noinit")
            self.emit("let %s;" % name)
            self.emit("%s = %s;" % (name, self.expr_num(1)))
            self.c("assign_var")
            self.declare(name, "num")
            return
        self.c("let_init")
        e = {"num": self.expr_num, "str": self.expr_str, "bool": self.expr_bool, "list": self.expr_list}[t](0)
        self.emit("let %s = %s;" % (name, e))
        self.declare(name, t)

    def stmt_assign(self):
        r = self.r
        k = r.random()
        if k < 0.5:
            vs = self.visible("num", writable=True)
            if vs:
                self.c("assign_var")
                v = self.pick(vs)
                if self.coin(0.12) and len(vs) >= 2:
                    self.c("chain_assign")
                    a, b = vs[0], vs[-1]
                    if a != b:
                        self.emit("%s = %s = %s;" % (a, b, self.expr_num(1)))
                        return
                self.emit("%s = %s;" % (v, self.expr_num(1)))
                return
        if k < 0.65:
            vs = self.visible("str", writable=True)
            if vs:
                self.c("assign_var")
                self.emit("%s = %s;" % (self.pick(vs), self.expr_str(1)))
                return
        if k < 0.8:
            vs = self.visible("list")
            if vs:
                self.c("assign_index")
                self.emit("%s[%d] = %s;" % (self.pick(vs), r.randint(0, 2), self.expr_num(1)))
                return
        recs = self.rec_instances()
        if recs and k < 0.95:
            name, rec = self.pick(recs)
            if rec[1]:
                self.c("assign_field")
                self.emit("%s.f%d = %s;" % (name, r.randrange(rec[1]), self.expr_num(1)))
                return
        if self.no_push == 0 and self.in_fn == 0:
            vs = self.visible("list")
            if vs:
                self.c("builtin_push")
                v = self.pick(vs)
                self.emit("push(%s, %s);" % (v, self.expr_num(1)))
                if self.coin(0.4):
                    self.emit("print(pop(%s), len(%s));" % (v, v))  # keeps the list at its old length
                return
        self.stmt_print()

    def stmt_if(self, d):
        self.c("if")
        self.emit("if %s {" % self.expr_bool(1))
        self.block_body(d)
        kind = self.r.random()
        if kind < 0.3:
            self.c("if_else")
            self.emit("} else {")
            self.block_body(d)
        elif kind < 0.5:
            self.c("if_else_if")
            self.emit("} else if %s {" % self.expr_bool(1))
            self.block_body(d)
            if self.coin(0.5):
                self.c("if_else")
                self.emit("} else {")
                self.block_body(d)
        self.emit("}")

    def block_body(self, d, loop=False):
        self.ind += 1
        self.push_scope()
        n = self.r.randint(1, 3)
        for _ in range(n):
            self.statement(d + 1)
        self.pop_scope()
        self.ind -= 1

    def stmt_while(self, d):
        self.c("while")
        cnt = self.fresh("c")
        k = self.r.randint(1, 4)
        self.emit("let %s = 0;" % cnt)
        self.declare(cnt, "num", protected=True)
        self.emit("while %s < %d {" % (cnt, k))
        self.ind += 1
        self.emit("%s = %s + 1;" % (cnt, cnt))
        self.ind -= 1
        self.loop_depth += 1
        self.in_loop += 1
        self.block_body(d)
        self.in_loop -= 1
        self.loop_depth -= 1
        self.emit("}")

    def stmt_for(self, d):
        r = self.r
        var = self.fresh("i")
        lists = self.visible("list")
        if lists and self.coin(0.4):
            self.c("for_list")
            self.emit("for %s in %s {" % (var, self.pick(lists)))
            self.no_push += 1
        else:
            self.c("for_range")
            a = r.randint(0, 2)
            b = a + r.randint(0, 4)
            if self.coin(0.15):
                self.emit("for %s in %s..%d {" % (var, self.pick(self.visible("num") or ["0"]), b + 3))
            else:
                self.emit("for %s in %d..%d {" % (var, a, b))
        self.loop_depth += 1
        self.in_loop += 1
        self.push_scope()
        self.declare(var, "num", protected=False)
        self.block_body(d)
        self.pop_scope()
        self.in_loop -= 1
        self.loop_depth -= 1
        self.emit("}")

    def stmt_jump(self):
        if self.in_loop > 0:
            if self.coin(0.5):
                self.c("break")
                self.emit("if %s { break; }" % self.expr_bool(2))
            else:
                self.c("continue")
                self.emit("if %s { continue; }" % self.expr_bool(2))
        else:
            self.stmt_print()

    def stmt_closure(self):
        r = self.r
        k = r.random()
        if k < 0.4:
            self.c("closure_counter")
            self.c("anon_fn")
            make, c1, c2, st = self.fresh("mk"), self.fresh("cl"), self.fresh("cl"), self.fresh("st")
            self.emit("fn %s(%s) { let n = %s; return fn() { n = n + %s; return n; }; }" % (make, st, self.num_lit(), self.num_lit()))
            self.emit("let %s = %s(%s);" % (c1, make, self.expr_num(2)))
            self.emit("let %s = %s(%s);" % (c2, make, self.expr_num(2)))
            self.emit("print(%s(), %s(), %s(), %s());" % (c1, c1, c2, c1))
            self.c("builtin_print")
            self.c("call", 7)
            self.c("fn_decl_local" if self.ind else "fn_decl_global")
            self.c("let_init", 2)
        elif k < 0.7 and self.scopes[-1] is not None:
            self.c("closure_in_loop")
            self.c("anon_fn")
            fs = self.fresh("fs")
            i = self.fresh("i")
            self.emit("let %s = [];" % fs)
            self.c("let_init")
            self.emit("for %s in 0..%d { push(%s, fn() { return %s * %s + %s; }); }" % (i, r.randint(2, 4), fs, i, self.num_lit(), self.expr_num(2)))
            self.c("for_range")
            self.c("builtin_push")
            self.emit("for f in %s { print(f()); }" % fs)
            self.c("for_list")
            self.c("builtin_print")
            self.c("call")
        else:
            self.c("anon_fn")
            self.c("call")
            f = self.fresh("g")
            self.emit("let %s = fn(a, b) { return a * b + %s; };" % (f, self.num_lit()))
            self.c("let_init")
            self.declare(f, "fn2")
            self.emit("print(%s(%s, %s), fn(x) { return x + 1; }(%s));" % (f, self.expr_num(2), self.expr_num(2), self.expr_num(2)))
            self.c("builtin_print")
            self.c("call", 2)

    def stmt_fn(self, d):
        # user function f(n, x) -> num with fuel n
        name = self.fresh("f")
        local = self.ind > 0
        self.c("fn_decl_local" if local else "fn_decl_global")
        self.emit("fn %s(n, x) {" % name)
        self.ind += 1
        self.push_scope()
        self.declare("n", "num", protected=True)
        self.declare("x", "num")
        saved = (self.loop_depth, self.in_fn, self.in_loop, self.budget)
        self.loop_depth = 0
        self.in_loop = 0
        self.in_fn += 1
        self.budget = 2
        self.emit("if n <= 0 { return %s; }" % self.expr_num(2))
        if self.coin(0.5):
            self.emit("if n > 50 { error(\"fuel %s too large: \" + str(n)); }" % name)
        self.c("if")
        self.c("return_value")
        for _ in range(self.r.randint(1, 3)):
            self.statement(d + 2)
        if self.coin(0.6):
            self.emit("x = %s(n - 1, %s);" % (name, self.expr_num(2)))
            self.c("call")
            self.c("assign_var")
        self.emit("return %s;" % self.expr_num(2))
        self.c("return_value")
        self.loop_depth, self.in_fn, self.in_loop, self.budget = saved
        self.pop_scope()
        self.ind -= 1
        self.emit("}")
        self.declare(name, "userfn")
        if self.coin(0.25):  # a procedure: returns nil with a bare return, used as a statement only
            pn = self.fresh("p")
            self.emit("fn %s(a) { if a { return; } print(\"%s ran\"); }" % (pn, pn))
            self.emit("%s(%s);" % (pn, self.expr_bool(2)))

    def stmt_rec(self):
        r = self.r
        name = "R" + self.fresh("")
        nfields = 0 if self.coin(0.1) else r.randint(1, 3)
        fields = ", ".join("f%d" % i for i in range(nfields))
        local = self.ind > 0
        methods = []
        if nfields == 0:
            self.c("rec_decl_empty")
        if local:
            self.c("rec_decl_local")
        if nfields and self.coin(0.6):
            self.c("rec_decl_methods")
            self.emit("rec %s(%s) {" % (name, fields))
            self.ind += 1
            for _ in range(r.randint(1, 2)):
                m = self.fresh("m")
                methods.append(m)
                self.emit("fn %s(self, a) {" % m)
                self.ind += 1
                if self.coin(0.4):
                    self.c("assign_field")
                    self.emit("self.f0 = self.f0 + a;")
                self.emit("return self.f%d + a * %s;" % (r.randrange(nfields), self.num_lit()))
                self.c("return_value")
                self.c("field_get", 2)
                self.ind -= 1
                self.emit("}")
            self.ind -= 1
            self.emit("}")
        else:
            if nfields:
                self.c("rec_decl_fields")
            self.emit("rec %s(%s)" % (name, fields))
        self.recs.append((name, nfields, methods))
        inst = self.fresh("o")
        args = ", ".join(self.expr_num(2) for _ in range(nfields))
        self.emit("let %s = %s(%s);" % (inst, name, args))
        self.c("let_init")
        self.c("call")
        self.declare(inst, "rec:" + name)
        if nfields == 0:
            self.emit("print(%s, %s);" % (inst, name))
            self.c("builtin_print")

    # ----------------------------------------------------------------- match
    def pat_num_arms(self, subject_expr):
        r = self.r
        self.emit("match %s {" % subject_expr)
        self.c("match")
        self.ind += 1
        used = set()
        for _ in range(r.randint(1, 3)):
            k = r.random()
            if k < 0.35:
                v = r.randint(0, 6)
                if v in used:
                    continue
                used.add(v)
                self.c("pat_num")
                self.emit("%d => { print(\"num\", %d); }" % (v, v))
            elif k < 0.5:
                self.c("pat_neg")
                self.emit("-%d => { print(\"neg\"); }" % r.randint(1, 3))
            elif k < 0.7:
                nm = self.fresh("p")
                self.c("pat_bind")
                self.c("pat_guard")
                self.emit("%s if %s > %d => { print(\"big\", %s); }" % (nm, nm, r.randint(1, 8), nm))
            elif k < 0.85:
                self.c("pat_str")
                self.emit("\"zz\" => { print(\"never a number\"); }")
            else:
                self.c("pat_true")
                self.emit("true => { print(\"bool\"); }")
        if self.coin(0.98):
            if self.coin(0.5):
                self.c("pat_wild")
                self.emit("_ => { print(\"other\"); }")
            else:
                nm = self.fresh("p")
                self.c("pat_bind")
                self.emit("%s => { print(\"bound\", %s); }" % (nm, nm))
        self.ind -= 1
        self.emit("}")

    def stmt_match(self, d):
        r = self.r
        k = r.random()
        if k < 0.3:
            self.pat_num_arms(self.expr_num(1))
        elif k < 0.6:
            self.match_list()
        elif k < 0.72:
            self.match_str()
        elif k < 0.82:
            self.match_rec()
        elif k < 0.9:
            self.match_misc()
        else:
            self.match_nested()

    def match_list(self):
        r = self.r
        lists = self.visible("list")
        subj = self.pick(lists) if lists and self.coin(0.6) else self.expr_list(1)
        if self.coin(0.15):
            subj = "[]"
        self.c("match")
        self.emit("match %s {" % subj)
        self.ind += 1
        arms = [
            ("pat_list_empty", "[] => { print(\"empty\"); }"),
            ("pat_list", "[a, b, c] => { print(a + b + c); }"),
            ("pat_list", "[1, _, _] => { print(\"starts with one\"); }"),
            ("pat_list_rest", "[h, ..t] => { print(h, t, len(t)); }"),
            ("pat_list_rest_wild", "[_, .._] => { print(\"nonempty\"); }"),
            ("pat_list", "[x, y] => { print(\"pair\", x, y); }"),
            ("pat_guard", "[a, b, c] if a < b => { print(\"ascending start\", a, b); }"),
            ("pat_neg", "[-1, ..rest] => { print(\"minus one\", rest); }"),
        ]
        r.shuffle(arms)
        for name, text in arms[: r.randint(1, 4)]:
            self.c(name)
            if "pat_bind" not in name and ("a," in text or "h," in text or "x," in text):
                self.c("pat_bind")
            if "_" in text:
                self.c("pat_wild")
            if "if" in text:
                self.c("pat_guard")
            self.emit(text)
        if self.coin(0.98):
            self.c("pat_wild")
            self.emit("_ => { print(\"fallback\"); }")
        self.ind -= 1
        self.emit("}")

    def match_str(self):
        r = self.r
        self.c("match")
        subj = self.expr_str(1)
        self.emit("match %s {" % subj)
        self.ind += 1
        for w in r.sample(["abc", "xy", "hello", "zz"], r.randint(1, 3)):
            self.c("pat_str")
            self.emit("\"%s\" => { print(\"word %s\"); }" % (w, w))
        s = self.fresh("p")
        self.c("pat_bind")
        self.emit("%s => { print(\"str\", len(%s)); }" % (s, s))
        self.c("builtin_len")
        self.ind -= 1
        self.emit("}")

    def match_rec(self):
        r = self.r
        recs = [x for x in self.rec_instances() if x[1][1] > 0]
        if not recs:
            return self.pat_num_arms(self.expr_num(1))
        name, rec = self.pick(recs)
        rname, nf = rec[0], rec[1]
        self.c("match")
        self.emit("match %s {" % name)
        self.ind += 1
        self.c("pat_rec")
        subs = []
        binds = []
        for i in range(nf):
            k = r.random()
            if k < 0.4:
                nm = self.fresh("q")
                binds.append(nm)
                subs.append(nm)
                self.c("pat_bind")
            elif k < 0.6:
                subs.append("_")
                self.c("pat_wild")
            else:
                subs.append(str(r.randint(0, 5)))
                self.c("pat_num")
        body = "print(\"rec\", %s);" % (", ".join(binds) if binds else "1")
        self.emit("%s(%s) => { %s }" % (rname, ", ".join(subs), body))
        other = [x for x in self.recs if x[0] != rname and x[1] > 0]
        if other and self.coin(0.4):
            o = self.pick(other)
            self.c("pat_rec")
            self.emit("%s(%s) => { print(\"other rec\"); }" % (o[0], ", ".join("_" for _ in range(o[1]))))
            self.c("pat_wild", o[1])
        if self.coin(0.98):
            self.c("pat_wild")
            self.emit("_ => { print(\"not matched\"); }")
        self.ind -= 1
        self.emit("}")

    def match_misc(self):
        self.c("match")
        subj = self.pick(["nil", "true", "false", "(1 < 2)", "print", "\"s\"", "[nil]"])
        self.emit("match %s {" % subj)
        self.ind += 1
        self.c("pat_nil")
        self.emit("nil => { print(\"nil\"); }")
        self.c("pat_true")
        self.emit("true => { print(\"true\"); }")
        self.c("pat_false")
        self.emit("false => { print(\"false\"); }")
        self.c("pat_list")
        self.c("pat_nil")
        self.emit("[nil] => { print(\"list of nil\"); }")
        self.c("pat_wild")
        self.emit("_ => { print(\"something else\"); }")
        self.ind -= 1
        self.emit("}")

    def match_nested(self):
        self.c("match")
        self.c("list_lit", 3)
        self.emit("match [[%s, %s], [%s]] {" % (self.expr_num(2), self.expr_num(2), self.expr_num(2)))
        self.ind += 1
        self.c("pat_nested")
        self.c("pat_list", 2)
        self.c("pat_bind", 3)
        self.emit("[[a, b], [c]] => { print(a + b + c); }")
        self.c("pat_nested")
        self.c("pat_list_rest")
        self.c("pat_bind", 2)
        self.emit("[[h, ..t], ..more] => { print(h, t, more); }")
        self.c("pat_wild")
        self.emit("_ => { print(\"nested fallback\"); }")
        self.ind -= 1
        self.emit("}")

    # ----------------------------------------------------------------- driver
    def statement(self, d):
        r = self.r
        if d > 3 or self.lines.__len__() > 220:
            return self.stmt_print() if self.coin(0.5) else self.stmt_let()
        k = r.random()
        if k < 0.20:
            self.stmt_let()
        elif k < 0.30:
            self.stmt_print()
        elif k < 0.42:
            self.stmt_assign()
        elif k < 0.52:
            self.stmt_if(d)
        elif k < 0.58:
            if self.loop_depth < 2:
                self.stmt_while(d)
            else:
                self.stmt_print()
        elif k < 0.66:
            if self.loop_depth < 2:
                self.stmt_for_wrapped(d)
            else:
                self.stmt_print()
        elif k < 0.76:
            self.stmt_match(d)
        elif k < 0.80:
            self.stmt_jump()
        elif k < 0.85:
            self.stmt_closure()
        elif k < 0.89 and d <= 1:
            self.stmt_fn(d)
        elif k < 0.93 and d <= 1:
            self.stmt_rec()
        elif k < 0.96:
            self.c("block")
            self.emit("{")
            self.block_body(d)
            self.emit("}")
        else:
            self.c("expr_stmt")
            self.emit("%s;" % self.expr_num(2))

    def stmt_for_wrapped(self, d):
        before = self.no_push
        # stmt_for increments no_push for list loops; restore afterwards
        self.stmt_for(d)
        self.no_push = before

    def program(self, index):
        r = self.r
        self.budget = 6
        # a few top-level declarations first so later statements have material
        for _ in range(r.randint(2, 5)):
            self.stmt_let()
        for _ in range(r.randint(0, 2)):
            self.stmt_fn(0)
        if self.coin(0.5):
            self.stmt_rec()
        if not self.visible("list"):
            name = self.fresh()
            self.emit("let %s = %s;" % (name, self.expr_list(1)))
            self.declare(name, "list")
        for _ in range(r.randint(5, 14)):
            self.budget = 4
            self.statement(0)
        # final state dump so differences in variables become visible
        for t in ("num", "str", "list", "bool"):
            vs = [n for n, (tt, _) in self.scopes[0].items() if tt == t]
            if vs:
                self.c("builtin_print")
                self.emit("print(%s);" % ", ".join(vs[:6]))
        errors = self.error_tail()
        text = "\n".join(self.lines) + "\n" + errors
        return text

    def error_tail(self):
        if not self.coin(0.06):
            return ""
        self.c("runtime_error_tail")
        tails = [
            "print(undefined_zz);", "print(1 + \"s\");", "print([1, 2][5]);", "print(len(5));",
            "print(1 / 0);", "error(\"boom\");", "print(nil.x);", "print(-\"a\");",
            "match 99 { 1 => { } }", "let q = 5; q();", "print(sub(\"ab\", 1, 5));", "print(pop([]));",
            "print(1 < \"a\");", "fn tl(a) { return a; } tl();", "print([1][0.5]);", "print(\"s\"[3]);",
        ]
        t = self.pick(tails)
        if "error(" in t:
            self.c("builtin_error")
        if "pop(" in t:
            self.c("builtin_pop")
        return t + "\n"


CHARS = "(){}[];,=+-*/<>!\"#.&$@ \n%_0az"


def mutate(text, r):
    """Delete, insert or replace one character."""
    if not text:
        return text
    i = r.randrange(len(text))
    k = r.random()
    if k < 0.35:
        return text[:i] + text[i + 1:]
    if k < 0.7:
        return text[:i] + r.choice(CHARS) + text[i:]
    return text[:i] + r.choice(CHARS) + text[i + 1:]


def generate(seed):
    """(program text, coverage counts) for program number `seed`."""
    g = Gen(seed)
    text = g.program(seed)
    r = random.Random(seed * 7919 + 1)
    if r.random() < 0.06:
        g.c("mutated")
        text = mutate(text, r)
    return text, g.cov


# Forms the parser output can show unambiguously are counted on the parsed AST of
# every generated program (so the table measures what the program contains, not
# what the generator meant to emit); the rest are generator counters.
GEN_ONLY = {
    "let_noinit", "concat", "add", "group", "string_escape", "closure_counter", "closure_in_loop",
    "runtime_error_tail", "mutated", "pat_nested", "string_index", "sub", "num_float",
}


def _children(node):
    for slot in getattr(type(node), "__slots__", ()):
        v = getattr(node, slot, None)
        stack = [v]
        while stack:
            x = stack.pop()
            if isinstance(x, (list, tuple)):
                stack.extend(x)
            elif hasattr(type(x), "__slots__") and type(x).__module__.endswith("nodes"):
                yield x
            elif hasattr(x, "scope") and hasattr(x, "params"):  # Function node
                yield x


def ast_counts(text):
    """Counts of grammar forms in the parsed program, or None if it does not parse."""
    sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "ref"))
    from tarn_ref.parser import parse
    from tarn_ref.lexer import SyntaxErr
    from tarn_ref import nodes as N
    try:
        prog = parse(text)
    except SyntaxErr:
        return None
    cnt = dict.fromkeys(COVERAGE_NAMES, 0)
    builtins = {"print": "builtin_print", "str": "builtin_str", "len": "builtin_len", "push": "builtin_push",
                "pop": "builtin_pop", "join": "builtin_join", "sub": "builtin_sub", "floor": "builtin_floor",
                "sqrt": "builtin_sqrt", "type_of": "builtin_type_of", "error": "builtin_error"}
    binops = {"==": "eq", "!=": "ne", "<": "lt", "<=": "le", ">": "gt", ">=": "ge", "-": "sub", "*": "mul",
              "/": "div", "%": "mod"}
    stack = list(prog)
    top = set(map(id, prog))
    while stack:
        n = stack.pop()
        t = type(n).__name__
        if t == "DefLocal" or t == "DefGlobal":
            if type(n.expr).__name__ == "FnExpr":
                cnt["fn_decl_global" if t == "DefGlobal" else "fn_decl_local"] += 1
            else:
                cnt["let_init"] += 1
        elif t == "RecDecl":
            cnt["rec_decl_methods" if n.methods else ("rec_decl_fields" if n.fields else "rec_decl_empty")] += 1
            if n.methods and n.fields or (n.fields and not n.methods):
                pass
            if n.is_local:
                cnt["rec_decl_local"] += 1
            if not n.fields:
                pass
        elif t == "ExprStmt":
            cnt["expr_stmt"] += 1
        elif t == "If":
            cnt["if"] += 1
            if n.other is not None:
                cnt["if_else_if" if type(n.other).__name__ == "If" else "if_else"] += 1
        elif t == "While":
            cnt["while"] += 1
        elif t == "ForRange":
            cnt["for_range"] += 1
        elif t == "ForList":
            cnt["for_list"] += 1
        elif t == "Match":
            cnt["match"] += 1
        elif t == "Return":
            cnt["return_bare" if n.expr is None else "return_value"] += 1
        elif t == "Break":
            cnt["break"] += 1
        elif t == "Continue":
            cnt["continue"] += 1
        elif t == "Block":
            cnt["block"] += 1
        elif t in ("SetLocal", "SetGlobal"):
            cnt["assign_var"] += 1
            if type(n.value).__name__ in ("SetLocal", "SetGlobal"):
                cnt["chain_assign"] += 1
        elif t == "SetField":
            cnt["assign_field"] += 1
        elif t == "SetIndex":
            cnt["assign_index"] += 1
        elif t == "Logical":
            cnt["and" if n.op == "and" else "or"] += 1
        elif t == "Binary":
            if n.op in binops:
                cnt[binops[n.op]] += 1
        elif t == "Unary":
            cnt["neg" if n.op == "-" else "not"] += 1
        elif t == "Call":
            cnt["call"] += 1
            cal = n.callee
            if type(cal).__name__ == "Global" and cal.name in builtins:
                cnt[builtins[cal.name]] += 1
        elif t == "Invoke":
            cnt["invoke"] += 1
        elif t == "GetField":
            cnt["field_get"] += 1
        elif t == "Index":
            cnt["index_get"] += 1
        elif t == "Lit":
            v = n.value
            if v is True:
                cnt["true"] += 1
            elif v is False:
                cnt["false"] += 1
            elif v is None:
                cnt["nil"] += 1
            elif isinstance(v, str):
                cnt["string"] += 1
            elif isinstance(v, float):
                cnt["num"] += 1
        elif t in ("Local", "Global"):
            cnt["ident"] += 1
        elif t == "ListLit":
            cnt["list_lit"] += 1
        elif t == "FnExpr":
            if n.fn.name is None:
                cnt["anon_fn"] += 1
        elif t == "PWild":
            cnt["pat_wild"] += 1
        elif t == "PBind":
            cnt["pat_bind"] += 1
        elif t == "PLit":
            v = n.value
            if v is True:
                cnt["pat_true"] += 1
            elif v is False:
                cnt["pat_false"] += 1
            elif v is None:
                cnt["pat_nil"] += 1
            elif isinstance(v, str):
                cnt["pat_str"] += 1
            elif v < 0:
                cnt["pat_neg"] += 1
            else:
                cnt["pat_num"] += 1
        elif t == "PList":
            if not n.items and n.rest is None:
                cnt["pat_list_empty"] += 1
            elif n.rest is None:
                cnt["pat_list"] += 1
            elif n.rest == -1:
                cnt["pat_list_rest_wild"] += 1
            else:
                cnt["pat_list_rest"] += 1
        elif t == "PRec":
            cnt["pat_rec"] += 1
        elif t == "Arm":
            if n.guard is not None:
                cnt["pat_guard"] += 1
        elif t == "Function":
            pass
        for ch in _children(n):
            stack.append(ch)
    return cnt


def report(n):
    total = dict.fromkeys(COVERAGE_NAMES, 0)
    programs_with = dict.fromkeys(COVERAGE_NAMES, 0)
    for s in range(n):
        text, cov = generate(s)
        ac = ast_counts(text)
        for k in COVERAGE_NAMES:
            v = cov[k] if (k in GEN_ONLY or ac is None) else ac[k]
            if k == "mutated" or k == "runtime_error_tail":
                v = cov[k]
            total[k] += v
            if v:
                programs_with[k] += 1
    lines = ["| production / pattern form | description | count | programs containing it | counted on |", "|---|---|---:|---:|---|"]
    missing = []
    for name, desc in COVERAGE:
        lines.append("| `%s` | %s | %d | %d | %s |" % (name, desc, total[name], programs_with[name], "generator" if name in GEN_ONLY else "parsed AST"))
        if total[name] < 100:
            missing.append(name)
    return lines, missing


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--seed", type=int, help="print program number SEED")
    ap.add_argument("--report", action="store_true", help="print the coverage table")
    ap.add_argument("--n", type=int, default=5000, help="programs for --report (default 5000)")
    ap.add_argument("--write", help="also write the table to this file (markdown)")
    args = ap.parse_args()
    if args.seed is not None:
        sys.stdout.write(generate(args.seed)[0])
        return 0
    if args.report:
        lines, missing = report(args.n)
        out = "\n".join(lines)
        print(out)
        print("\nprograms: %d; forms emitted fewer than 100 times: %s" % (args.n, ", ".join(missing) or "none"))
        if args.write:
            with open(args.write, "w") as f:
                f.write("# Generator coverage\n\nProduced by `python tools/gen_prog.py --report --n %d --write tools/GEN_COVERAGE.md`.\n"
                        "`emitted` counts how often the generator produced the form over programs 0..%d.\n\n" % (args.n, args.n - 1))
                f.write(out + "\n\nForms emitted fewer than 100 times: %s\n" % (", ".join(missing) or "none"))
        return 1 if missing else 0
    ap.error("give --seed or --report")


if __name__ == "__main__":
    sys.exit(main())
