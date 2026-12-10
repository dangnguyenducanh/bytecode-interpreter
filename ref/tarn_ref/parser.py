"""Pratt parser with scope resolution for Tarn (reference implementation).

Purpose: parse source to an AST and, in the same pass, do everything the C
single-pass compiler does at compile time: resolve names (local / global),
check scoping rules (redeclaration, break outside a loop, `_` reserved, ...),
and enforce the nesting limit. Doing the checks at the same points in the token
stream as the C compiler is what makes the *first* syntax error identical in
both implementations (SPEC D8, D9).

Structure mirrors the C compiler on purpose (SPEC 4.2, 5):
  * a rule table maps token type -> (prefix, infix, precedence);
  * `parse_precedence(p)` consumes a prefix and then loops while
    p <= precedence(current token);
  * one lookahead token (`cur`), the last consumed token is `prev`;
  * `depth` counts entries of parse_precedence / declaration / statement /
    pattern and fails with `nesting too deep` above NEST_LIMIT.

Error positions: "expected X" errors are reported at the current (unconsumed)
token; errors about a construct that was just parsed are reported at the last
consumed token.
"""

from .lexer import Lexer, SyntaxErr, IDENT, NUMBER, STRING, EOF
from . import nodes as N

NEST_LIMIT = 200
MAX_ARGS = 255

# precedence levels, low to high
NONE, ASSIGN, OR, AND, EQUALITY, COMPARISON, TERM, FACTOR, UNARY, CALL, PRIMARY = range(11)


class FuncState:
    """Per-function compile state: the scopes opened so far and the loop depth."""

    def __init__(self, parent, kind):
        self.parent = parent
        self.kind = kind  # 'script', 'function' or 'method'
        self.scopes = []  # innermost last; empty for the script's top level
        self.loops = 0


class Parser:
    def __init__(self, src):
        self.lexer = Lexer(src)
        self.fs = FuncState(None, "script")
        self.depth = 0
        self.prev = None
        self.cur = None
        self.advance()

    # ------------------------------------------------------------------ tokens
    def advance(self):
        self.prev = self.cur
        self.cur = self.lexer.next_token()

    def check(self, t):
        return self.cur.type == t

    def match(self, t):
        if self.cur.type == t:
            self.advance()
            return True
        return False

    def err_cur(self, msg):
        t = self.cur
        raise SyntaxErr(t.line, "end" if t.type == EOF else t.lexeme, msg)

    def err_prev(self, msg):
        t = self.prev
        raise SyntaxErr(t.line, "end" if t.type == EOF else t.lexeme, msg)

    def consume(self, t, msg):
        if self.cur.type != t:
            self.err_cur(msg)
        self.advance()

    def consume_ident(self, msg):
        if self.cur.type != IDENT:
            self.err_cur(msg)
        self.advance()
        if self.prev.lexeme == "_":
            self.err_prev("'_' is reserved")
        return self.prev.lexeme

    def enter(self):
        self.depth += 1
        if self.depth > NEST_LIMIT:
            self.err_cur("nesting too deep")

    def leave(self):
        self.depth -= 1

    # ------------------------------------------------------------------ scopes
    def begin_scope(self):
        s = N.Scope()
        self.fs.scopes.append(s)
        return s

    def end_scope(self):
        s = self.fs.scopes.pop()
        s.nslots = len(s.names)

    def declare(self, name, pending=False, msg=None):
        """Add `name` to the innermost scope; returns its slot index."""
        s = self.fs.scopes[-1]
        if name in s.names:
            self.err_prev(msg % name if msg else "variable '%s' already declared in this scope" % name)
        s.names.append(name)
        s.pending.append(pending)
        return len(s.names) - 1

    def unpend_all(self):
        s = self.fs.scopes[-1]
        s.pending = [False] * len(s.names)

    def resolve(self, name, line):
        """Local(hops, index) if a visible local or enclosing local has this name,
        else Global. Variables declared later in an enclosing scope are not
        visible yet, exactly as in a single-pass compiler."""
        hops = 0
        fs = self.fs
        while fs is not None:
            for scope in reversed(fs.scopes):
                names = scope.names
                for i in range(len(names) - 1, -1, -1):
                    if names[i] == name and not scope.pending[i]:
                        return N.Local(hops, i, line)
                hops += 1
            fs = fs.parent
        return N.Global(name, line)

    # ------------------------------------------------------------------ program
    def parse_program(self):
        stmts = []
        while not self.check(EOF):
            stmts.append(self.declaration())
        return stmts

    # ------------------------------------------------------------------ declarations
    def declaration(self):
        self.enter()
        if self.match("let"):
            node = self.let_decl()
        elif self.match("fn"):
            node = self.fn_decl()
        elif self.match("rec"):
            node = self.rec_decl()
        else:
            node = self.statement()
        self.leave()
        return node

    def is_global_scope(self):
        return not self.fs.scopes

    def let_decl(self):
        name = self.consume_ident("expected variable name")
        glob = self.is_global_scope()
        idx = None if glob else self.declare(name, pending=True)
        init = N.Lit(None)
        if self.match("="):
            init = self.expression()
        self.consume(";", "expected ';' after variable declaration")
        if glob:
            return N.DefGlobal(name, init)
        self.fs.scopes[-1].pending[idx] = False
        return N.DefLocal(idx, init)

    def fn_decl(self):
        name = self.consume_ident("expected function name")
        glob = self.is_global_scope()
        idx = None if glob else self.declare(name)
        fn = self.function(name, "function", "expected '(' after function name")
        if glob:
            return N.DefGlobal(name, N.FnExpr(fn))
        return N.DefLocal(idx, N.FnExpr(fn))

    def function(self, name, kind, paren_msg):
        fs = FuncState(self.fs, kind)
        self.fs = fs
        scope = self.begin_scope()
        self.consume("(", paren_msg)
        params = []
        if kind == "method":
            if not self.check(IDENT):
                self.err_cur("first parameter of a method must be 'self'")
            self.advance()
            if self.prev.lexeme != "self":
                self.err_prev("first parameter of a method must be 'self'")
            self.declare("self")
            params.append("self")
            if not self.match(","):
                self.consume(")", "expected ')' after parameters")
                return self.function_body(name, params, scope)
        elif self.check(")"):
            self.advance()
            return self.function_body(name, params, scope)
        while True:
            pname = self.consume_ident("expected parameter name")
            self.declare(pname, msg="duplicate parameter '%s'")
            params.append(pname)
            if len(params) > MAX_ARGS:
                self.err_prev("can't have more than 255 parameters")
            if not self.match(","):
                break
        self.consume(")", "expected ')' after parameters")
        return self.function_body(name, params, scope)

    def function_body(self, name, params, scope):
        self.consume("{", "expected '{' before function body")
        body = []
        while not self.check("}") and not self.check(EOF):
            body.append(self.declaration())
        self.consume("}", "expected '}' after block")
        self.end_scope()
        self.fs = self.fs.parent
        return N.Function(name, params, scope, body)

    def rec_decl(self):
        name = self.consume_ident("expected record name")
        glob = self.is_global_scope()
        idx = None if glob else self.declare(name)
        self.consume("(", "expected '(' after record name")
        fields = []
        if not self.check(")"):
            while True:
                f = self.consume_ident("expected field name")
                if f in fields:
                    self.err_prev("duplicate field '%s'" % f)
                fields.append(f)
                if not self.match(","):
                    break
        self.consume(")", "expected ')' after fields")
        methods = []
        if self.match("{"):
            while not self.check("}") and not self.check(EOF):
                self.consume("fn", "expected 'fn' or '}' in record body")
                mname = self.consume_ident("expected method name")
                if mname in fields:
                    self.err_prev("method '%s' conflicts with a field" % mname)
                if any(m[0] == mname for m in methods):
                    self.err_prev("duplicate method '%s'" % mname)
                fn = self.function(mname, "method", "expected '(' after method name")
                methods.append((mname, fn))
            self.consume("}", "expected '}' after record body")
        return N.RecDecl(name, fields, methods, not glob, idx)

    # ------------------------------------------------------------------ statements
    def statement(self):
        self.enter()
        if self.match("if"):
            node = self.if_stmt()
        elif self.match("while"):
            node = self.while_stmt()
        elif self.match("for"):
            node = self.for_stmt()
        elif self.match("match"):
            node = self.match_stmt()
        elif self.match("return"):
            node = self.return_stmt()
        elif self.match("break"):
            node = self.loop_jump(N.Break, "break")
        elif self.match("continue"):
            node = self.loop_jump(N.Continue, "continue")
        elif self.match("{"):
            node = self.block_rest()
        else:
            e = self.expression()
            self.consume(";", "expected ';' after expression")
            node = N.ExprStmt(e)
        self.leave()
        return node

    def block_rest(self):
        """A block whose '{' was just consumed."""
        scope = self.begin_scope()
        stmts = []
        while not self.check("}") and not self.check(EOF):
            stmts.append(self.declaration())
        self.consume("}", "expected '}' after block")
        self.end_scope()
        return N.Block(scope, stmts)

    def block_after(self, msg):
        self.consume("{", msg)
        return self.block_rest()

    def if_stmt(self):
        cond = self.expression()
        then = self.block_after("expected '{' after if condition")
        other = None
        if self.match("else"):
            if self.check("if"):
                other = self.statement()
            else:
                other = self.block_after("expected 'if' or '{' after 'else'")
        return N.If(cond, then, other)

    def while_stmt(self):
        cond = self.expression()
        self.fs.loops += 1
        body = self.block_after("expected '{' after while condition")
        self.fs.loops -= 1
        return N.While(cond, body)

    def for_stmt(self):
        line = self.prev.line
        var = self.consume_ident("expected loop variable name")
        self.consume("in", "expected 'in' after loop variable")
        first = self.expression()
        second = None
        if self.match(".."):
            second = self.expression()
        self.consume("{", "expected '{' after for header")
        scope = self.begin_scope()
        self.declare(var)
        self.fs.loops += 1
        body = self.block_rest()
        self.fs.loops -= 1
        self.end_scope()
        if second is None:
            return N.ForList(scope, first, body, line)
        return N.ForRange(scope, first, second, body, line)

    def return_stmt(self):
        if self.fs.kind == "script":
            self.err_prev("'return' outside of a function")
        expr = None
        if not self.check(";"):
            expr = self.expression()
        self.consume(";", "expected ';' after return value")
        return N.Return(expr)

    def loop_jump(self, cls, word):
        if self.fs.loops == 0:
            self.err_prev("'%s' outside of a loop" % word)
        self.consume(";", "expected ';' after '%s'" % word)
        return cls()

    # ------------------------------------------------------------------ match
    def match_stmt(self):
        line = self.prev.line
        subject = self.expression()
        self.consume("{", "expected '{' after match value")
        arms = []
        while not self.check("}") and not self.check(EOF):
            arms.append(self.arm())
        self.consume("}", "expected '}' after match arms")
        return N.Match(subject, arms, line)

    def arm(self):
        scope = self.begin_scope()
        pat = self.pattern()
        self.unpend_all()
        guard = None
        if self.match("if"):
            guard = self.expression()
        self.consume("=>", "expected '=>' after pattern")
        body = self.block_after("expected '{' after '=>'")
        self.end_scope()
        return N.Arm(scope, pat, guard, body)

    def bind(self, name):
        return self.declare(name, pending=True, msg="duplicate binding '%s' in pattern")

    def pattern(self):
        self.enter()
        t = self.cur
        if t.type == IDENT:
            self.advance()
            name = t.lexeme
            if name == "_":
                node = N.PWild()
            elif self.check("("):
                node = self.record_pattern(t)
            else:
                node = N.PBind(self.bind(name))
        elif t.type == NUMBER or t.type == STRING:
            self.advance()
            node = N.PLit(t.value)
        elif t.type in ("true", "false", "nil"):
            self.advance()
            node = N.PLit({"true": True, "false": False, "nil": None}[t.type])
        elif t.type == "-":
            self.advance()
            if not self.check(NUMBER):
                self.err_cur("expected number after '-'")
            self.advance()
            node = N.PLit(-self.prev.value)
        elif t.type == "[":
            self.advance()
            node = self.list_pattern()
        else:
            self.err_cur("expected pattern")
        self.leave()
        return node

    def record_pattern(self, name_tok):
        target = self.resolve(name_tok.lexeme, name_tok.line)
        self.advance()  # '('
        subs = []
        if not self.check(")"):
            while True:
                subs.append(self.pattern())
                if len(subs) > MAX_ARGS:
                    self.err_prev("can't have more than 255 patterns in one list or record pattern")
                if not self.match(","):
                    break
        self.consume(")", "expected ')' after record pattern")
        return N.PRec(name_tok.lexeme, target, subs, name_tok.line)

    def list_pattern(self):
        items = []
        rest = None
        if not self.check("]"):
            while True:
                if self.match(".."):
                    if not self.check(IDENT):
                        self.err_cur("expected name or '_' after '..'")
                    self.advance()
                    rest = -1 if self.prev.lexeme == "_" else self.bind(self.prev.lexeme)
                    if self.check(","):
                        self.err_cur("'..' must be the last element of a list pattern")
                    break
                items.append(self.pattern())
                if len(items) > MAX_ARGS:
                    self.err_prev("can't have more than 255 patterns in one list or record pattern")
                if not self.match(","):
                    break
        self.consume("]", "expected ']' after list pattern")
        return N.PList(items, rest)

    # ------------------------------------------------------------------ expressions
    def expression(self):
        return self.parse_precedence(ASSIGN)

    def parse_precedence(self, prec):
        self.enter()
        rule = RULES.get(self.cur.type)
        if rule is None or rule[0] is None:
            self.err_cur("expected expression")
        can_assign = prec <= ASSIGN
        self.advance()
        left = rule[0](self, can_assign)
        while True:
            rule = RULES.get(self.cur.type)
            if rule is None or rule[1] is None or prec > rule[2]:
                break
            self.advance()
            left = rule[1](self, left, can_assign)
        if can_assign and self.check("="):
            self.advance()
            self.err_prev("invalid assignment target")
        self.leave()
        return left

    # prefix handlers -----------------------------------------------------
    def p_number(self, can_assign):
        return N.Lit(self.prev.value)

    p_string = p_number

    def p_literal(self, can_assign):
        return N.Lit({"true": True, "false": False, "nil": None}[self.prev.type])

    def p_group(self, can_assign):
        e = self.expression()
        self.consume(")", "expected ')' after expression")
        return e

    def p_list(self, can_assign):
        items = []
        if not self.check("]"):
            while True:
                items.append(self.expression())
                if not self.match(","):
                    break
        self.consume("]", "expected ']' after list items")
        return N.ListLit(items)

    def p_unary(self, can_assign):
        op, line = self.prev.type, self.prev.line
        return N.Unary(op, self.parse_precedence(UNARY), line)

    def p_fn(self, can_assign):
        return N.FnExpr(self.function(None, "function", "expected '(' after 'fn'"))

    def p_variable(self, can_assign):
        t = self.prev
        if t.lexeme == "_":
            self.err_prev("'_' is reserved")
        target = self.resolve(t.lexeme, t.line)
        if can_assign and self.match("="):
            value = self.expression()
            if target.__class__ is N.Local:
                return N.SetLocal(target.hops, target.index, value, t.line)
            return N.SetGlobal(target.name, value, t.line)
        return target

    # infix handlers ------------------------------------------------------
    def i_binary(self, left, can_assign):
        op, line = self.prev.type, self.prev.line
        right = self.parse_precedence(RULES[op][2] + 1)
        return N.Binary(op, left, right, line)

    def i_logical(self, left, can_assign):
        op = self.prev.type
        right = self.parse_precedence(RULES[op][2] + 1)
        return N.Logical(op, left, right)

    def args(self):
        args = []
        if not self.check(")"):
            while True:
                args.append(self.expression())
                if len(args) > MAX_ARGS:
                    self.err_prev("can't have more than 255 arguments")
                if not self.match(","):
                    break
        self.consume(")", "expected ')' after arguments")
        return args

    def i_call(self, left, can_assign):
        line = self.prev.line
        return N.Call(left, self.args(), line)

    def i_dot(self, left, can_assign):
        line = self.prev.line
        name = self.consume_ident("expected field name after '.'")
        if can_assign and self.match("="):
            return N.SetField(left, name, self.expression(), line)
        if self.match("("):
            return N.Invoke(left, name, self.args(), line)
        return N.GetField(left, name, line)

    def i_index(self, left, can_assign):
        line = self.prev.line
        idx = self.expression()
        self.consume("]", "expected ']' after index")
        if can_assign and self.match("="):
            return N.SetIndex(left, idx, self.expression(), line)
        return N.Index(left, idx, line)


def _rules():
    P = Parser
    r = {
        "(": (P.p_group, P.i_call, CALL),
        "[": (P.p_list, P.i_index, CALL),
        ".": (None, P.i_dot, CALL),
        "-": (P.p_unary, P.i_binary, TERM),
        "+": (None, P.i_binary, TERM),
        "/": (None, P.i_binary, FACTOR),
        "*": (None, P.i_binary, FACTOR),
        "%": (None, P.i_binary, FACTOR),
        "not": (P.p_unary, None, NONE),
        "==": (None, P.i_binary, EQUALITY),
        "!=": (None, P.i_binary, EQUALITY),
        "<": (None, P.i_binary, COMPARISON),
        "<=": (None, P.i_binary, COMPARISON),
        ">": (None, P.i_binary, COMPARISON),
        ">=": (None, P.i_binary, COMPARISON),
        "and": (None, P.i_logical, AND),
        "or": (None, P.i_logical, OR),
        "fn": (P.p_fn, None, NONE),
        "true": (P.p_literal, None, NONE),
        "false": (P.p_literal, None, NONE),
        "nil": (P.p_literal, None, NONE),
        IDENT: (P.p_variable, None, NONE),
        NUMBER: (P.p_number, None, NONE),
        STRING: (P.p_string, None, NONE),
    }
    return r


RULES = _rules()


def parse(src):
    """Parse a whole program; raises SyntaxErr on the first error."""
    return Parser(src).parse_program()
