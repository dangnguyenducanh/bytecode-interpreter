#!/usr/bin/env python3
"""Bounded-heap check of the collector (SPEC M5): a program that allocates far more than
`next_gc` in garbage must end with a small peak heap.

Runs build/release/tarn --stats on a program that builds and drops lists, strings and
closures, parses the `gc:` line of --stats and asserts: the total bytes freed is at least
10x the first collection threshold (1 MiB), and the peak heap stays below 4x that threshold
plus the live data. Writes the numbers to results/gc_bounded.txt.
"""

import os
import re
import subprocess
import sys
import tempfile

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
PROGRAM = """
let keep = [];
for i in 0..3000 {
  let xs = [];
  for j in 0..100 { push(xs, [j, str(j) + "-" + str(i)]); }
  let f = fn() { return xs; };
  if i % 500 == 0 { push(keep, f); }
}
print(len(keep));
"""
THRESHOLD = 1 << 20


def main():
    exe = os.path.join(ROOT, "build/release/tarn")
    with tempfile.NamedTemporaryFile("w", suffix=".tarn", delete=False) as f:
        f.write(PROGRAM)
        path = f.name
    try:
        p = subprocess.run([exe, "--stats", path], capture_output=True, text=True, timeout=60)
    finally:
        os.unlink(path)
    m = re.search(r"gc: (\d+) collections, (\d+) bytes freed, ([\d.]+) ms; heap now (\d+) bytes, peak (\d+), next gc at (\d+)", p.stderr)
    if p.returncode != 0 or not m:
        print("tarn failed:", p.returncode, p.stderr)
        return 1
    runs, freed, ms, now, peak, nxt = int(m[1]), int(m[2]), float(m[3]), int(m[4]), int(m[5]), int(m[6])
    ok = freed >= 10 * THRESHOLD and peak <= 4 * THRESHOLD + 6 * 1024 * 1024 and runs > 0
    line = ("garbage program: %d collections, %d bytes freed (%.1fx the first threshold), gc time %.1f ms, "
            "peak heap %d bytes, heap at exit %d bytes -> %s" % (runs, freed, freed / THRESHOLD, ms, peak, now, "bounded" if ok else "NOT BOUNDED"))
    print(line)
    with open(os.path.join(ROOT, "results", "gc_bounded.txt"), "w") as out:
        out.write("# tools/gc_check.py (build/release/tarn --stats); host load average %s\n" % os.getloadavg()[0])
        out.write(line + "\n")
    return 0 if ok else 1


if __name__ == "__main__":
    sys.exit(main())
