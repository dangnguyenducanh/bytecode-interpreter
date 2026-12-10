"""Runtime values of Tarn and their display form (reference implementation).

Representation (the C VM has its own, this is only the oracle's):
  nil -> None, bool -> bool, num -> float (never int, so bool/int never mix),
  str -> str of code points 0..255 (one char = one byte), list -> python list,
  function -> Closure, builtin -> Native, record type -> RecType, instance -> Instance.

`eq` and `display` are the single definitions of equality and of the display
form of SPEC section 3.3; everything else calls them.
"""

import math


class RuntimeErr(Exception):
    """A Tarn runtime error. `line` is the line of the operation in progress in
    the innermost frame that has not been recorded yet; `trace` collects the
    finished frames innermost first as they unwind."""

    def __init__(self, message, line=None):
        super().__init__(message)
        self.message = message
        self.line = line
        self.trace = []


class Env:
    """One runtime scope. Static resolution gives (hops, index) pairs, see parser."""

    __slots__ = ("slots", "parent")

    def __init__(self, slots, parent):
        self.slots = slots
        self.parent = parent


class Closure:
    __slots__ = ("fn", "env")

    def __init__(self, fn, env):
        self.fn = fn
        self.env = env


class Native:
    __slots__ = ("name", "lo", "hi", "func")

    def __init__(self, name, lo, hi, func):
        self.name = name
        self.lo = lo
        self.hi = hi
        self.func = func


class RecType:
    __slots__ = ("name", "fields", "field_index", "methods")

    def __init__(self, name, fields):
        self.name = name
        self.fields = fields
        self.field_index = {f: i for i, f in enumerate(fields)}
        self.methods = {}


class Instance:
    __slots__ = ("rec", "fields")

    def __init__(self, rec, fields):
        self.rec = rec
        self.fields = fields


def eq(a, b):
    """Tarn `==`: same type and equal for nil/bool/num/str, identity otherwise."""
    ta = type(a)
    if ta is not type(b):
        return False
    if a is None or ta is float or ta is str or ta is bool:
        return a == b
    return a is b


def truthy(v):
    return v is not None and v is not False


def fmt_num(x):
    """Display form of a number: integral and |x| < 1e15 prints as an integer
    (-0 prints 0); otherwise the shortest %.{p}g, p = 1..17, that round-trips."""
    if x != x:
        return "nan"
    if x == math.inf:
        return "inf"
    if x == -math.inf:
        return "-inf"
    if x == math.floor(x) and abs(x) < 1e15:
        return str(int(x))
    for p in range(1, 18):
        s = "%.*g" % (p, x)
        if float(s) == x:
            return s
    return "%.17g" % x


_QUOTE = {'"': '\\"', "\\": "\\\\", "\n": "\\n", "\t": "\\t"}
MAX_DEPTH = 16


def _quote(s):
    return '"' + "".join(_QUOTE.get(c, c) for c in s) + '"'


def display(v, depth=-1):
    """Display form. Top-level strings are raw; strings inside lists and instances
    are quoted. Containers nested deeper than MAX_DEPTH print '...'."""
    t = type(v)
    if v is None:
        return "nil"
    if t is bool:
        return "true" if v else "false"
    if t is float:
        return fmt_num(v)
    if t is str:
        return v if depth < 0 else _quote(v)
    if t is list:
        if depth + 1 > MAX_DEPTH:
            return "..."
        return "[" + ", ".join(display(x, depth + 1) for x in v) + "]"
    if t is Instance:
        if depth + 1 > MAX_DEPTH:
            return "..."
        return v.rec.name + "(" + ", ".join(display(x, depth + 1) for x in v.fields) + ")"
    if t is Closure:
        return "<fn %s>" % v.fn.name if v.fn.name else "<fn>"
    if t is Native:
        return "<native %s>" % v.name
    if t is RecType:
        return "<rec %s>" % v.name
    raise AssertionError("not a Tarn value: %r" % (v,))


def type_name(v):
    t = type(v)
    if v is None:
        return "nil"
    if t is bool:
        return "bool"
    if t is float:
        return "num"
    if t is str:
        return "str"
    if t is list:
        return "list"
    if t is Closure or t is Native:
        return "fn"
    if t is RecType:
        return "rec"
    if t is Instance:
        return v.rec.name
    raise AssertionError("not a Tarn value: %r" % (v,))
