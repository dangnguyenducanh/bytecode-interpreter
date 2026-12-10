"""Command lines of the implementations the tools can run.

Names (also `tarn@VARIANT` and `tarn@VARIANT:stress` for any build/VARIANT/tarn): ref (Python tree-walker, the oracle), tarn (C release VM), tarn-asan
(C VM under ASan+UBSan), tarn-asan-stress (same with --gc-stress), tarn-tw (C
tree-walker). Paths are relative to the repo root; the C binaries come from
the Makefile (see `make help`).
"""

import os
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
PY = sys.executable

IMPLS = {
    "ref": {"argv": [PY, "-m", "tarn_ref"], "env": {"PYTHONPATH": os.path.join(ROOT, "ref"), "PYTHONNOUSERSITE": "1"}, "timeout": 10},
    "tarn": {"argv": [os.path.join(ROOT, "build/release/tarn")], "env": {}, "timeout": 10},
    "tarn-stress": {"argv": [os.path.join(ROOT, "build/release/tarn"), "--gc-stress"], "env": {}, "timeout": 60},
    "tarn-asan": {"argv": [os.path.join(ROOT, "build/asan/tarn")], "env": {}, "timeout": 30},
    "tarn-asan-stress": {"argv": [os.path.join(ROOT, "build/asan/tarn"), "--gc-stress"], "env": {}, "timeout": 60},
    # line-coverage build; tools/coverage.py sets LLVM_PROFILE_FILE through the environment
    "tarn-cov": {"argv": [os.path.join(ROOT, "build/cov/tarn")], "env": {}, "timeout": 30},
    "tarn-tw": {"argv": [os.path.join(ROOT, "build/release/tarn-tw")], "env": {}, "timeout": 10},
}


def spec_of(name):
    """IMPLS[name], or for `tarn@VARIANT[:stress]` the binary build/VARIANT/tarn (ablation and sanitizer variants)."""
    if name in IMPLS:
        return IMPLS[name]
    if name.startswith("tarn-tw@"):
        variant = name[8:]
        return {"argv": [os.path.join(ROOT, "build", variant, "tarn-tw")], "env": {}, "timeout": 60 if "asan" in variant else 10}
    if name.startswith("tarn@"):
        variant, _, mode = name[5:].partition(":")
        argv = [os.path.join(ROOT, "build", variant, "tarn")] + (["--gc-stress"] if mode == "stress" else [])
        return {"argv": argv, "env": {}, "timeout": 60 if "asan" in variant else 10}
    raise KeyError(name)


def command(name, path):
    """(argv, env) to run program file `path` with implementation `name`."""
    spec = spec_of(name)
    env = dict(os.environ)
    env.update(spec["env"])
    return spec["argv"] + [path], env, spec["timeout"]


def expected_code(err_text):
    """Exit code implied by the expected stderr of a golden test."""
    if not err_text:
        return 0
    if err_text.startswith("[line"):
        return 65
    if err_text.startswith("runtime error"):
        return 70
    raise ValueError("expected stderr starts with neither '[line' nor 'runtime error'")
