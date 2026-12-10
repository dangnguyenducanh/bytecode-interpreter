"""Tree-walking evaluator for Tarn (reference implementation, the test oracle).

Purpose: define the observable behaviour of every construct in the simplest way
I can, so the C implementations can be compared against it.

Design notes:
  * `Interp.ev` maps a node class to a method; statements and expressions share
    the table. Control flow (break / continue / return) uses python exceptions.
  * Variables were resolved by the parser to (hops, index) into a chain of `Env`
    objects, one Env per static Scope, or to a global name. Closures keep the
    Env they were created in, so capture is by reference and every loop
    iteration / call gets fresh variables.
  * Errors: a RuntimeErr is raised with the line of the failing operation; each
    call frame it unwinds through appends one trace line (innermost first).
  * Evaluation order is fixed (left to right, operands before checks) and is
    the contract the C VM must follow: see DESIGN.md "evaluation order".
"""

import math
import sys
import time

from . import nodes as N
from .values import (
    RuntimeErr, Env, Closure, Native, RecType, Instance,
    eq, truthy, display, type_name,
)

MAX_CALL_DEPTH = 1000


class BreakEx(Exception):
    pass


class ContinueEx(Exception):
    pass


class ReturnEx(Exception):
    def __init__(self, value):
        self.value = value


def _is_int(x):
    return type(x) is float and x.is_integer()


def _check_index(i, n, line):
    if type(i) is not float or not i.is_integer():
        raise RuntimeErr("index must be an integer", line)
    k = int(i)
    if k < 0 or k >= n:
        raise RuntimeErr("index out of range", line)
    return k


class Interp:
    def __init__(self, out):
        self.out = out  # binary stream, written as latin-1
        self.globals = {}
        self.depth = 0
        self._install_natives()
        ev = {}
        for cls in vars(N).values():
            h = getattr(self, "ev_" + getattr(cls, "__name__", ""), None)
            if h is not None:
                ev[cls] = h
        self.ev = ev

    # ------------------------------------------------------------------ running
    def run(self, stmts):
        """Run a program; returns None or the RuntimeErr with its trace completed."""
        ev = self.ev
        try:
            for s in stmts:
                ev[s.__class__](s, None)
        except RuntimeErr as e:
            e.trace.append("  [line %d] in <script>" % e.line)
            return e
        return None

    # ------------------------------------------------------------------ expressions
    def ev_Lit(self, n, env):
        return n.value

    def ev_ListLit(self, n, env):
        ev = self.ev
        return [ev[i.__class__](i, env) for i in n.items]

    def ev_Local(self, n, env):
        for _ in range(n.hops):
            env = env.parent
        return env.slots[n.index]

    def ev_Global(self, n, env):
        try:
            return self.globals[n.name]
        except KeyError:
            raise RuntimeErr("undefined variable '%s'" % n.name, n.line) from None

    def ev_SetLocal(self, n, env):
        v = self.ev[n.value.__class__](n.value, env)
        for _ in range(n.hops):
            env = env.parent
        env.slots[n.index] = v
        return v

    def ev_SetGlobal(self, n, env):
        v = self.ev[n.value.__class__](n.value, env)
        if n.name not in self.globals:
            raise RuntimeErr("undefined variable '%s'" % n.name, n.line)
        self.globals[n.name] = v
        return v

    def ev_Unary(self, n, env):
        v = self.ev[n.operand.__class__](n.operand, env)
        if n.op == "not":
            return v is None or v is False
        if type(v) is not float:
            raise RuntimeErr("operand must be a number", n.line)
        return -v

    def ev_Logical(self, n, env):
        ev = self.ev
        v = ev[n.left.__class__](n.left, env)
        if n.op == "and":
            if v is None or v is False:
                return v
        elif v is not None and v is not False:
            return v
        return ev[n.right.__class__](n.right, env)

    def ev_Binary(self, n, env):
        ev = self.ev
        a = ev[n.left.__class__](n.left, env)
        b = ev[n.right.__class__](n.right, env)
        op = n.op
        if op == "==":
            return eq(a, b)
        if op == "!=":
            return not eq(a, b)
        if type(a) is float and type(b) is float:
            if op == "+":
                return a + b
            if op == "-":
                return a - b
            if op == "*":
                return a * b
            if op == "<":
                return a < b
            if op == "<=":
                return a <= b
            if op == ">":
                return a > b
            if op == ">=":
                return a >= b
            if op == "/":
                if b == 0:
                    raise RuntimeErr("division by zero", n.line)
                return a / b
            # '%': fmod, sign of the dividend, finite operands only
            if b == 0:
                raise RuntimeErr("modulo by zero", n.line)
            if not (math.isfinite(a) and math.isfinite(b)):
                raise RuntimeErr("operands of '%' must be finite", n.line)
            return math.fmod(a, b)
        if op == "+":
            if type(a) is str and type(b) is str:
                return a + b
            raise RuntimeErr("operands must be two numbers or two strings", n.line)
        raise RuntimeErr("operands must be numbers", n.line)

    def ev_Index(self, n, env):
        ev = self.ev
        o = ev[n.obj.__class__](n.obj, env)
        i = ev[n.index.__class__](n.index, env)
        t = type(o)
        if t is list:
            return o[_check_index(i, len(o), n.line)]
        if t is str:
            k = _check_index(i, len(o), n.line)
            return o[k]
        raise RuntimeErr("can only index lists and strings", n.line)

    def ev_SetIndex(self, n, env):
        ev = self.ev
        o = ev[n.obj.__class__](n.obj, env)
        i = ev[n.index.__class__](n.index, env)
        v = ev[n.value.__class__](n.value, env)
        t = type(o)
        if t is list:
            o[_check_index(i, len(o), n.line)] = v
            return v
        if t is str:
            raise RuntimeErr("can't assign to a string index", n.line)
        raise RuntimeErr("can only index lists and strings", n.line)

    def ev_GetField(self, n, env):
        o = self.ev[n.obj.__class__](n.obj, env)
        if type(o) is not Instance:
            raise RuntimeErr("only record instances have fields", n.line)
        k = o.rec.field_index.get(n.name)
        if k is None:
            raise RuntimeErr("record '%s' has no field '%s'" % (o.rec.name, n.name), n.line)
        return o.fields[k]

    def ev_SetField(self, n, env):
        ev = self.ev
        o = ev[n.obj.__class__](n.obj, env)
        v = ev[n.value.__class__](n.value, env)
        if type(o) is not Instance:
            raise RuntimeErr("only record instances have fields", n.line)
        k = o.rec.field_index.get(n.name)
        if k is None:
            raise RuntimeErr("record '%s' has no field '%s'" % (o.rec.name, n.name), n.line)
        o.fields[k] = v
        return v

    def ev_FnExpr(self, n, env):
        return Closure(n.fn, env)

    def ev_Call(self, n, env):
        ev = self.ev
        f = ev[n.callee.__class__](n.callee, env)
        args = [ev[a.__class__](a, env) for a in n.args]
        return self.call_value(f, args, n.line)

    def ev_Invoke(self, n, env):
        ev = self.ev
        o = ev[n.obj.__class__](n.obj, env)
        args = [ev[a.__class__](a, env) for a in n.args]
        if type(o) is not Instance:
            raise RuntimeErr("only record instances have fields", n.line)
        rec = o.rec
        m = rec.methods.get(n.name)
        if m is not None:
            # the arity message does not count `self`
            if len(args) + 1 != len(m.fn.params):
                raise RuntimeErr(
                    "expected %d arguments but got %d" % (len(m.fn.params) - 1, len(args)), n.line
                )
            return self.call_closure(m, [o] + args, n.line)
        k = rec.field_index.get(n.name)
        if k is None:
            raise RuntimeErr("record '%s' has no method or field '%s'" % (rec.name, n.name), n.line)
        return self.call_value(o.fields[k], args, n.line)

    # ------------------------------------------------------------------ calls
    def call_value(self, f, args, line):
        t = type(f)
        if t is Closure:
            return self.call_closure(f, args, line)
        if t is Native:
            if not (f.lo <= len(args) <= f.hi):
                # only fixed-arity natives can fail: print takes 0..255 and 255 is the call limit
                raise RuntimeErr("expected %d arguments but got %d" % (f.lo, len(args)), line)
            try:
                return f.func(self, args)
            except RuntimeErr as e:
                if e.line is None:
                    e.line = line
                raise
        if t is RecType:
            if len(args) != len(f.fields):
                raise RuntimeErr("expected %d arguments but got %d" % (len(f.fields), len(args)), line)
            return Instance(f, args)
        raise RuntimeErr("can only call functions and records", line)

    def call_closure(self, c, args, line):
        fn = c.fn
        if len(args) != len(fn.params):
            raise RuntimeErr("expected %d arguments but got %d" % (len(fn.params), len(args)), line)
        if self.depth >= MAX_CALL_DEPTH:
            raise RuntimeErr("stack overflow", line)
        extra = fn.scope.nslots - len(args)
        if extra:
            args.extend([None] * extra)
        env = Env(args, c.env)
        ev = self.ev
        self.depth += 1
        try:
            for s in fn.body:
                if s.__class__ is N.Return:
                    e = s.expr
                    return None if e is None else ev[e.__class__](e, env)
                ev[s.__class__](s, env)
            return None
        except ReturnEx as r:
            return r.value
        except RuntimeErr as e:
            e.trace.append("  [line %d] in %s" % (e.line, (fn.name + "()") if fn.name else "<anonymous>()"))
            e.line = line
            raise
        finally:
            self.depth -= 1

    # ------------------------------------------------------------------ statements
    def ev_ExprStmt(self, n, env):
        self.ev[n.expr.__class__](n.expr, env)

    def ev_DefLocal(self, n, env):
        e = n.expr
        env.slots[n.index] = self.ev[e.__class__](e, env)

    def ev_DefGlobal(self, n, env):
        e = n.expr
        self.globals[n.name] = self.ev[e.__class__](e, env)

    def ev_RecDecl(self, n, env):
        rt = RecType(n.name, n.fields)
        if n.is_local:
            env.slots[n.index] = rt
        else:
            self.globals[n.name] = rt
        for name, fn in n.methods:
            rt.methods[name] = Closure(fn, env)

    def ev_Block(self, n, env):
        ev = self.ev
        e = Env([None] * n.scope.nslots, env)
        for s in n.stmts:
            ev[s.__class__](s, e)

    def ev_If(self, n, env):
        ev = self.ev
        c = ev[n.cond.__class__](n.cond, env)
        if c is not None and c is not False:
            ev[n.then.__class__](n.then, env)
        elif n.other is not None:
            ev[n.other.__class__](n.other, env)

    def ev_While(self, n, env):
        ev = self.ev
        cond, body = n.cond, n.body
        try:
            while True:
                c = ev[cond.__class__](cond, env)
                if c is None or c is False:
                    break
                try:
                    ev[body.__class__](body, env)
                except ContinueEx:
                    pass
        except BreakEx:
            pass

    def ev_ForRange(self, n, env):
        ev = self.ev
        a = ev[n.start.__class__](n.start, env)
        b = ev[n.end.__class__](n.end, env)
        if type(a) is not float or type(b) is not float:
            raise RuntimeErr("range bounds must be numbers", n.line)
        body = n.body
        cur = a
        try:
            while cur < b:
                try:
                    ev[body.__class__](body, Env([cur], env))
                except ContinueEx:
                    pass
                cur = cur + 1.0
        except BreakEx:
            pass

    def ev_ForList(self, n, env):
        ev = self.ev
        seq = ev[n.seq.__class__](n.seq, env)
        if type(seq) is not list:
            raise RuntimeErr("can only iterate over lists and ranges", n.line)
        body = n.body
        i = 0
        try:
            while i < len(seq):  # the length is re-read every iteration
                try:
                    ev[body.__class__](body, Env([seq[i]], env))
                except ContinueEx:
                    pass
                i += 1
        except BreakEx:
            pass

    def ev_Return(self, n, env):
        e = n.expr
        raise ReturnEx(None if e is None else self.ev[e.__class__](e, env))

    def ev_Break(self, n, env):
        raise BreakEx()

    def ev_Continue(self, n, env):
        raise ContinueEx()

    # ------------------------------------------------------------------ match
    def ev_Match(self, n, env):
        ev = self.ev
        s = ev[n.subject.__class__](n.subject, env)
        for arm in n.arms:
            aenv = Env([None] * arm.scope.nslots, env)
            if not self.match_pat(arm.pattern, s, aenv):
                continue
            g = arm.guard
            if g is not None:
                gv = ev[g.__class__](g, aenv)
                if gv is None or gv is False:
                    continue
            ev[arm.body.__class__](arm.body, aenv)
            return
        raise RuntimeErr("no match arm matched", n.line)

    def match_pat(self, p, v, aenv):
        c = p.__class__
        if c is N.PBind:
            aenv.slots[p.index] = v
            return True
        if c is N.PWild:
            return True
        if c is N.PLit:
            return eq(p.value, v)
        if c is N.PList:
            if type(v) is not list:
                return False
            k = len(p.items)
            if p.rest is None:
                if len(v) != k:
                    return False
            elif len(v) < k:
                return False
            for sub, x in zip(p.items, v):
                if not self.match_pat(sub, x, aenv):
                    return False
            if p.rest is not None and p.rest >= 0:
                aenv.slots[p.rest] = v[k:]
            return True
        # record pattern: the checks on `Name` come before looking at the value
        t = p.target
        rt = self.ev[t.__class__](t, aenv)
        if type(rt) is not RecType:
            raise RuntimeErr("'%s' is not a record" % p.name, p.line)
        if len(rt.fields) != len(p.subs):
            raise RuntimeErr(
                "record pattern '%s' has %d sub-patterns but the record has %d fields"
                % (p.name, len(p.subs), len(rt.fields)),
                p.line,
            )
        if type(v) is not Instance or v.rec is not rt:
            return False
        for sub, x in zip(p.subs, v.fields):
            if not self.match_pat(sub, x, aenv):
                return False
        return True

    # ------------------------------------------------------------------ builtins
    def write(self, s):
        self.out.write(s.encode("latin-1"))

    def _install_natives(self):
        def n_print(it, a):
            it.write(" ".join(display(x) for x in a) + "\n")

        def n_str(it, a):
            return display(a[0])

        def n_len(it, a):
            v = a[0]
            if type(v) is str or type(v) is list:
                return float(len(v))
            raise RuntimeErr("len() expects a string or list")

        def n_push(it, a):
            if type(a[0]) is not list:
                raise RuntimeErr("push() expects a list")
            a[0].append(a[1])

        def n_pop(it, a):
            if type(a[0]) is not list:
                raise RuntimeErr("pop() expects a list")
            if not a[0]:
                raise RuntimeErr("pop from empty list")
            return a[0].pop()

        def n_join(it, a):
            xs, sep = a
            if type(xs) is not list or type(sep) is not str or any(type(x) is not str for x in xs):
                raise RuntimeErr("join() expects a list of strings and a string")
            return sep.join(xs)

        def n_sub(it, a):
            s, i, j = a
            if type(s) is not str or not _is_int(i) or not _is_int(j):
                raise RuntimeErr("sub() expects a string and integers")
            i, j = int(i), int(j)
            if not (0 <= i <= j <= len(s)):
                raise RuntimeErr("substring range out of bounds")
            return s[i:j]

        def n_floor(it, a):
            x = a[0]
            if type(x) is not float:
                raise RuntimeErr("floor() expects a number")
            if not math.isfinite(x):
                return x
            return float(math.floor(x))

        def n_sqrt(it, a):
            x = a[0]
            if type(x) is not float:
                raise RuntimeErr("sqrt() expects a number")
            if x < 0:
                raise RuntimeErr("sqrt of negative number")
            return math.sqrt(x)

        def n_type_of(it, a):
            return type_name(a[0])

        def n_clock(it, a):
            return time.process_time()

        def n_error(it, a):
            if type(a[0]) is not str:
                raise RuntimeErr("error() expects a string")
            raise RuntimeErr(a[0])

        table = [
            ("print", 0, 255, n_print), ("str", 1, 1, n_str), ("len", 1, 1, n_len),
            ("push", 2, 2, n_push), ("pop", 1, 1, n_pop), ("join", 2, 2, n_join),
            ("sub", 3, 3, n_sub), ("floor", 1, 1, n_floor), ("sqrt", 1, 1, n_sqrt),
            ("type_of", 1, 1, n_type_of), ("clock", 0, 0, n_clock), ("error", 1, 1, n_error),
        ]
        for name, lo, hi, f in table:
            self.globals[name] = Native(name, lo, hi, f)
