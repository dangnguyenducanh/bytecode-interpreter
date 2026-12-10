"""The README's language tour (examples/tour.tarn) prints what examples/tour.out and tour.err say."""
import os

from conftest import ROOT, run


def test_tour():
    d = os.path.join(ROOT, "examples")
    src = open(os.path.join(d, "tour.tarn"), encoding="latin-1").read()
    code, out, err = run(src)
    assert code == 70
    assert out == open(os.path.join(d, "tour.out"), encoding="latin-1").read()
    assert err == open(os.path.join(d, "tour.err"), encoding="latin-1").read()
