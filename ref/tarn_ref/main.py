"""Command line of the reference interpreter.

Usage: python -m tarn_ref FILE        (FILE = '-' reads stdin)

Exit codes match the C implementations: 0 ok, 64 usage, 65 syntax error,
66 unreadable file, 70 runtime error. The source is read and the output
written as latin-1 so one character is one byte (SPEC D7). The program runs in
a thread with a big stack because nested Tarn calls nest python frames
(call depth limit 1000, SPEC D11).
"""

import sys
import threading

from .lexer import SyntaxErr
from .parser import parse
from .interp import Interp

USAGE = "usage: tarn_ref FILE\n"


def run_source(src, out, err):
    """Compile and run `src`; returns the exit code."""
    try:
        prog = parse(src)
    except SyntaxErr as e:
        err.write((e.format() + "\n").encode("latin-1"))
        return 65
    it = Interp(out)
    failure = it.run(prog)
    out.flush()
    if failure is not None:
        text = "runtime error: %s\n%s\n" % (failure.message, "\n".join(failure.trace))
        err.write(text.encode("latin-1"))
        return 70
    return 0


def main(argv):
    if len(argv) != 1 or (argv[0].startswith("-") and argv[0] != "-"):
        sys.stderr.write(USAGE)
        return 64
    try:
        data = sys.stdin.buffer.read() if argv[0] == "-" else open(argv[0], "rb").read()
    except OSError as e:
        sys.stderr.write("tarn_ref: cannot open '%s': %s\n" % (argv[0], e.strerror))
        return 66
    src = data.decode("latin-1")
    result = []

    def target():
        result.append(run_source(src, sys.stdout.buffer, sys.stderr.buffer))

    sys.setrecursionlimit(1_000_000)
    threading.stack_size(256 * 1024 * 1024)
    t = threading.Thread(target=target)
    t.start()
    t.join()
    sys.stdout.buffer.flush()
    sys.stderr.buffer.flush()
    return result[0] if result else 70
