# Tarn build and test driver. Step 1 (language, Python reference, tests) is implemented here;
# the C targets are added with the C implementation.
#   make test      everything implemented so far: golden suite on ref + pytest
#   make check     test + differential smoke (ref vs ref) + number-format self check
#   make bless     rewrite tests/**/*.out/.err from the reference (review with git diff!)
#   make gen-report coverage table of the random program generator
#   make ref-sanity  time of fib(22) on the reference interpreter, written to results/ref_sanity.txt
PY     ?= $(HOME)/miniconda3/envs/swecy/bin/python
CORES  ?= 3,4
RUN     = taskset -c $(CORES)
export PYTHONNOUSERSITE = 1

.PHONY: help test test-golden test-pytest check bless gen-report ref-sanity difftest-smoke fmt-selfcheck

help:
	@sed -n '2,7p' Makefile

test: test-golden test-pytest

test-golden:
	$(RUN) $(PY) tools/run_golden.py ref

test-pytest:
	$(RUN) $(PY) -m pytest -q ref/tests

difftest-smoke:
	$(RUN) $(PY) tools/difftest.py --n 200 ref ref

fmt-selfcheck:
	$(RUN) $(PY) tools/fmt_check.py --selfcheck 100000

check: test difftest-smoke fmt-selfcheck

bless:
	$(RUN) $(PY) tools/run_golden.py ref --bless

gen-report:
	$(PY) tools/gen_prog.py --report --n 5000 --write tools/GEN_COVERAGE.md

ref-sanity:
	$(RUN) $(PY) tools/ref_sanity.py
