import io
import os
import sys
import threading

HERE = os.path.dirname(os.path.abspath(__file__))
REF = os.path.dirname(HERE)
ROOT = os.path.dirname(REF)
sys.path.insert(0, REF)
sys.path.insert(0, os.path.join(ROOT, "tools"))

from tarn_ref.main import run_source  # noqa: E402


def run(src, big_stack=False):
    """Run a Tarn program in-process; returns (exit code, stdout text, stderr text)."""
    out, err = io.BytesIO(), io.BytesIO()
    box = []

    def target():
        box.append(run_source(src, out, err))

    sys.setrecursionlimit(1_000_000)
    threading.stack_size(256 * 1024 * 1024 if big_stack else 64 * 1024 * 1024)
    t = threading.Thread(target=target)
    t.start()
    t.join()
    return box[0], out.getvalue().decode("latin-1"), err.getvalue().decode("latin-1")
