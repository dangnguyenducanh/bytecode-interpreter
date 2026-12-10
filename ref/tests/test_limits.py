import pytest

from conftest import run


def depth_ok(src):
    code, out, err = run(src)
    return code != 65 or "nesting too deep" not in err


def test_paren_nesting_boundary():
    mk = lambda k: "let x = " + "(" * k + "1" + ")" * k + ";"
    assert depth_ok(mk(198))
    assert not depth_ok(mk(199))


def test_block_nesting_boundary():
    mk = lambda k: "{ " * k + "}" * k
    assert depth_ok(mk(100))
    assert not depth_ok(mk(101))


def test_pattern_nesting_boundary():
    mk = lambda k: "match 1 { " + "[" * k + "x" + "]" * k + " => { } }"
    assert depth_ok(mk(197))
    assert not depth_ok(mk(198))


def test_else_if_chain_counts_as_nesting():
    mk = lambda k: "let x = 1; if x == 0 { }" + "".join(" else if x == %d { }" % i for i in range(1, k + 1))
    assert depth_ok(mk(100))
    assert not depth_ok(mk(300))


@pytest.mark.parametrize("n,expect_ok", [(999, True), (1000, False)])
def test_call_depth(n, expect_ok):
    code, out, err = run("fn d(n) { if n == 0 { return 0; } return 1 + d(n - 1); }\nprint(d(%d));" % n, big_stack=True)
    if expect_ok:
        assert (code, out) == (0, "%d\n" % n)
    else:
        assert code == 70 and err.startswith("runtime error: stack overflow")
        assert err.count("in d()") == 1000 and err.rstrip().endswith("in <script>")


def test_too_many_parameters_and_arguments():
    ok_params = "fn f(%s) {}" % ",".join("p%d" % i for i in range(255))
    assert run(ok_params)[0] == 0
    code, _, err = run("fn f(%s) {}" % ",".join("p%d" % i for i in range(256)))
    assert code == 65 and "can't have more than 255 parameters" in err
    code, _, err = run("print(%s);" % ",".join("1" for _ in range(256)))
    assert code == 65 and "can't have more than 255 arguments" in err
