"""docs/ERRORS.md and the reference sources must list exactly the same messages."""
import ast
import os
import re

from conftest import ROOT

SRC = os.path.join(ROOT, "ref", "tarn_ref")
CALLEES = {"err_cur", "err_prev", "consume", "consume_ident", "block_after", "_error", "RuntimeErr"}


def strings_in(node):
    """All string constants inside a call argument (covers `"fmt" % x` and conditional expressions)."""
    for n in ast.walk(node):
        if isinstance(n, ast.Constant) and isinstance(n.value, str):
            yield n.value


def source_messages():
    msgs = set()
    for fn in ("lexer.py", "parser.py", "interp.py"):
        tree = ast.parse(open(os.path.join(SRC, fn)).read())
        for n in ast.walk(tree):
            if isinstance(n, ast.Call):
                name = n.func.attr if isinstance(n.func, ast.Attribute) else getattr(n.func, "id", "")
                if name in CALLEES:
                    args = n.args[1:] if name == "consume" else n.args[:1]
                    for a in args:
                        msgs.update(strings_in(a))
                elif name in ("declare", "function"):
                    for kw in n.keywords:
                        if kw.arg == "msg":
                            msgs.update(strings_in(kw.value))
                    if name == "function":
                        msgs.update(strings_in(n.args[2]))
    msgs.discard("")
    return msgs


def doc_messages():
    msgs = set()
    for line in open(os.path.join(ROOT, "docs", "ERRORS.md")):
        m = re.match(r"^\| `(.+?)` \|", line)
        if m:
            msgs.add(m.group(1))
    return msgs


def test_every_source_message_is_documented():
    missing = source_messages() - doc_messages()
    assert not missing, sorted(missing)


def test_every_documented_message_exists_in_source():
    extra = doc_messages() - source_messages()
    assert not extra, sorted(extra)
