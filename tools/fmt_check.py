#!/usr/bin/env python3
"""Number display-form checker (SPEC 3.3, 5.7).

The display form of a number is defined once, in ref/tarn_ref/values.py
(`fmt_num`): integral values below 1e15 print as integers, everything else as
the shortest `%.{p}g` (p = 1..17) that round-trips. The C implementations must
print exactly the same text. This tool is the Python side of the check:

  tools/fmt_check.py --emit 1000000 > results/fmt_python.txt
        one line per double: 16 hex digits of the IEEE bit pattern, a space, the display form
  tools/fmt_check.py --selfcheck 1000000
        round-trip and shape properties of the Python formatter itself
  tools/fmt_check.py --compare results/fmt_python.txt build/fmt_c.txt
        first differences between two emit files (the C tool writes the same format)
  tools/fmt_check.py --emit 1000000 | build/release/fmt_c | tools/fmt_check.py --compare-md5 results/fmt_python.md5
        the C runtime's display form of the same doubles must hash to the committed md5

The doubles come from a seeded generator (default seed 1) that mixes random bit
patterns (nan, inf, subnormals), integers around the 1e15 switch, short decimals
and powers of ten with +-1 ulp neighbours.
"""

import argparse
import math
import os
import random
import struct
import sys

sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "ref"))
from tarn_ref.values import fmt_num  # noqa: E402


def bits_to_float(b):
    return struct.unpack("<d", struct.pack("<Q", b))[0]


def float_to_bits(x):
    return struct.unpack("<Q", struct.pack("<d", x))[0]


def doubles(n, seed=1):
    r = random.Random(seed)
    for i in range(n):
        k = i % 6
        if k == 0:
            yield bits_to_float(r.getrandbits(64))
        elif k == 1:
            yield float(r.randint(-10**16, 10**16))
        elif k == 2:
            yield round(r.uniform(-1000, 1000), r.randint(0, 8))
        elif k == 3:
            x = 10.0 ** r.randint(-320, 308)
            yield bits_to_float(float_to_bits(x) + r.choice([-1, 0, 1]))
        elif k == 4:
            yield float(10**15 + r.randint(-5, 5)) * r.choice([1, -1, 0.5, 10])
        else:
            yield r.choice([-1, 1]) * r.random() * 10.0 ** r.randint(-30, 30)


def emit(n, seed):
    out = sys.stdout
    for x in doubles(n, seed):
        out.write("%016x %s\n" % (float_to_bits(x), fmt_num(x)))


def selfcheck(n, seed):
    bad = 0
    for x in doubles(n, seed):
        s = fmt_num(x)
        if x != x:
            ok = s == "nan"
        elif math.isinf(x):
            ok = s == ("inf" if x > 0 else "-inf")
        else:
            ok = float(s) == x  # -0 prints "0", and 0.0 == -0.0
            if x == math.floor(x) and abs(x) < 1e15:
                ok = ok and s == str(int(x)) and "e" not in s and "." not in s
            else:
                ok = ok and s != "" and not s.startswith("+")
                # shortest: one digit fewer must not round-trip (checked on the mantissa digits)
                digits = len(s.split("e")[0].replace("-", "").replace(".", "").lstrip("0")) if "e" in s or "." in s else None
                if digits and digits > 1:
                    shorter = "%.*g" % (digits - 1, x)
                    ok = ok and float(shorter) != x
        if not ok:
            bad += 1
            if bad <= 10:
                print("BAD %016x -> %r" % (float_to_bits(x), s))
    print("selfcheck: %d doubles, %d failures" % (n, bad))
    return 1 if bad else 0


def compare(a, b):
    with open(a) as fa, open(b) as fb:
        n = bad = 0
        for la, lb in zip(fa, fb):
            n += 1
            if la != lb:
                bad += 1
                if bad <= 10:
                    print("DIFF line %d: %r vs %r" % (n, la.rstrip(), lb.rstrip()))
        extra = sum(1 for _ in fa) + sum(1 for _ in fb)
    print("compared %d lines, %d differ%s" % (n, bad, ", files have different lengths" if extra else ""))
    return 1 if bad or extra else 0


def compare_md5(path):
    import hashlib

    want = open(path).read().split()[0]
    got = hashlib.md5(sys.stdin.buffer.read()).hexdigest()
    print("C display form md5 %s, expected %s: %s" % (got, want, "OK" if got == want else "MISMATCH"))
    return 0 if got == want else 1


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--emit", type=int, metavar="N")
    ap.add_argument("--selfcheck", type=int, metavar="N")
    ap.add_argument("--compare", nargs=2, metavar=("A", "B"))
    ap.add_argument("--compare-md5", metavar="FILE", help="md5 of stdin must equal the md5 in FILE")
    ap.add_argument("--seed", type=int, default=1)
    args = ap.parse_args()
    if args.emit:
        emit(args.emit, args.seed)
        return 0
    if args.selfcheck:
        return selfcheck(args.selfcheck, args.seed)
    if args.compare:
        return compare(*args.compare)
    if args.compare_md5:
        return compare_md5(args.compare_md5)
    ap.error("give --emit, --selfcheck, --compare or --compare-md5")


if __name__ == "__main__":
    sys.exit(main())
