#!/bin/bash
# Regenerates every file under results/ that comes from timing runs (about an hour on a quiet pinned core).
#   make bench-build && tools/run_all_bench.sh        (long: run it with setsid nohup, see logs/)
# Order: ablation (8 toggle combinations), main table (tree-walker, baseline, final, CPython, Lua), small size
# (with the Python reference), the commit-by-commit series of the extra optimizations, then the summary and plots.
set -e
cd "$(dirname "$0")/.."
export PYTHONNOUSERSITE=1 LC_ALL=C
PY=${PY:-$HOME/miniconda3/envs/swecy/bin/python}
$PY tools/bench.py --env
$PY tools/bench.py --size full --impls ablation --runs 7 --out results/ablation_full
$PY tools/bench.py --size full --impls tarn-tw,tarn-base,tarn,cpython,lua --runs 7 --out results/bench_full
$PY tools/bench.py --size small --impls ref,tarn-tw,tarn-base,tarn,cpython,lua --runs 7 --out results/bench_small
$PY tools/extra_opts.py
$PY tools/summary.py
