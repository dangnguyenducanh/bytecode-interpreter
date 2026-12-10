#!/bin/sh
# Run one libFuzzer target on the project's cores (SPEC section 8).
#   fuzz/run_fuzz.sh fuzz_compile 600          10 minutes on cores 3,4 (-fork=2: one child per core)
#   fuzz/run_fuzz.sh fuzz_vm 3600 -seed=1      extra libFuzzer flags are passed through
# The corpus grows in corpora/<target>/ (seeded from fuzz/seeds), crashes land in private/crashes/,
# the log in logs/fuzz_<target>_<start time>.log. Build first with `make fuzz-build`.
set -eu
target=$1
secs=$2
shift 2
cd "$(dirname "$0")/.."
mkdir -p "corpora/$target" private/crashes logs
log="logs/fuzz_${target}_$(date +%Y%m%d_%H%M%S).log"
echo "log: $log"
exec taskset -c "${CORES:-3,4}" "build/fuzz/$target" \
  -max_len=2048 -rss_limit_mb=2048 -timeout=5 -dict=fuzz/tarn.dict -print_final_stats=1 \
  -artifact_prefix=private/crashes/ -fork=2 -max_total_time="$secs" "$@" \
  "corpora/$target" fuzz/seeds > "$log" 2>&1
