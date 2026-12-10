import math

import pytest

from tarn_ref.values import fmt_num, display, Instance, RecType


@pytest.mark.parametrize("x,s", [
    (0.0, "0"), (-0.0, "0"), (1.0, "1"), (-7.0, "-7"), (3.5, "3.5"), (0.1, "0.1"),
    (0.1 + 0.2, "0.30000000000000004"), (1 / 3, "0.3333333333333333"),
    (1e14, "100000000000000"), (999999999999999.0, "999999999999999"), (1e15, "1e+15"),
    (-1e15, "-1e+15"), (1e21, "1e+21"), (1.5e-7, "1.5e-07"), (5e-324, "5e-324"),
    (123456789012345678.0, "1.2345678901234568e+17"), (4503599627370496.5, "4503599627370496"),
    (math.inf, "inf"), (-math.inf, "-inf"), (math.nan, "nan"), (1.7976931348623157e308, "1.7976931348623157e+308"),
])
def test_fmt_num(x, s):
    assert fmt_num(x) == s


def test_strings_raw_at_top_level_quoted_inside():
    assert display("a\nb") == "a\nb"
    assert display(["a\nb", 'q"', "t\t", "back\\"]) == '["a\\nb", "q\\"", "t\\t", "back\\\\"]'
    assert display([None, True, False, 1.0, [2.0]]) == "[nil, true, false, 1, [2]]"


def test_instance_and_nesting_limit():
    rt = RecType("P", ["a"])
    assert display(Instance(rt, ["s"])) == 'P("s")'
    deep = []
    cur = deep
    for _ in range(20):
        nxt = []
        cur.append(nxt)
        cur = nxt
    s = display(deep)
    assert s.count("[") == 17 and "..." in s
