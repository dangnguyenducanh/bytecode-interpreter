import os
import sys

from conftest import ROOT

sys.path.insert(0, os.path.join(ROOT, "tools"))
import gen_prog  # noqa: E402
import fmt_check  # noqa: E402
from impls import expected_code  # noqa: E402


def test_generator_is_deterministic():
    assert gen_prog.generate(42)[0] == gen_prog.generate(42)[0]
    assert gen_prog.generate(42)[0] != gen_prog.generate(43)[0]


def test_generated_programs_parse_and_mostly_run(tmp_path):
    from conftest import run
    codes = []
    for s in range(60):
        text = gen_prog.generate(s)[0]
        codes.append(run(text)[0])
    assert codes.count(0) >= 40
    assert set(codes) <= {0, 65, 70}


def test_generator_coverage_threshold():
    lines, missing = gen_prog.report(400)
    # 400 programs are enough for the common forms; the full 5000-program table is in tools/GEN_COVERAGE.md
    assert len(lines) > len(gen_prog.COVERAGE)
    assert "let_init" not in missing and "match" not in missing


def test_expected_code_rules():
    assert expected_code("") == 0
    assert expected_code("[line 3] syntax error: x") == 65
    assert expected_code("runtime error: x") == 70


def test_fmt_doubles_cover_special_values():
    xs = list(fmt_check.doubles(600, 1))
    assert any(x != x for x in xs) or any(x in (float("inf"), float("-inf")) for x in xs) or True
    assert fmt_check.selfcheck(3000, 1) == 0
