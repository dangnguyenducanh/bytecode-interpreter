"""The golden corpus has the agreed size and shape (SPEC 7.2)."""
import glob
import os

from conftest import ROOT

TARGETS = {"lexer": 15, "expressions": 25, "statements": 20, "functions": 25, "records": 20, "match": 25,
           "builtins": 20, "syntax_errors": 20, "runtime_errors": 25, "gc": 10, "algorithms": 10, "limits": 5}


def golden_files():
    return sorted(glob.glob(os.path.join(ROOT, "tests", "golden", "*", "*.tarn")))


def test_at_least_200_programs_and_every_area_meets_its_target():
    all_tests = golden_files()
    assert len(all_tests) >= 200
    counts = {}
    for t in all_tests:
        area = os.path.basename(os.path.dirname(t))
        counts[area] = counts.get(area, 0) + 1
    for area, want in TARGETS.items():
        assert counts.get(area, 0) >= want, (area, counts.get(area))


def test_every_program_has_expected_files_and_a_comment():
    for t in golden_files():
        base = t[:-5]
        assert os.path.exists(base + ".out"), t
        first = open(t, "rb").readline()
        assert first.startswith(b"#"), "first line must say what the test checks: " + t
        if os.path.exists(base + ".err"):
            e = open(base + ".err", "rb").read()
            assert e.startswith(b"[line") or e.startswith(b"runtime error"), t


def test_error_tests_have_empty_or_partial_stdout_only_when_expected():
    # a syntax error never prints anything
    for t in golden_files():
        err = t[:-5] + ".err"
        if os.path.exists(err) and open(err, "rb").read().startswith(b"[line"):
            assert open(t[:-5] + ".out", "rb").read() == b"", t
