# bintrees: same algorithm as bench/tarn/bintrees.tarn (class with __slots__)
class Node:
    __slots__ = ("l", "r")
    def __init__(self, l, r):
        self.l = l
        self.r = r
def make(d):
    if d == 0:
        return Node(None, None)
    return Node(make(d - 1), make(d - 1))
def check(t):
    if t.l is None:
        return 1
    return 1 + check(t.l) + check(t.r)
def run(maxd):
    long_lived = make(maxd)
    d = 4
    while d <= maxd:
        iters = 1
        for k in range(maxd - d + 4):
            iters = iters * 2
        total = 0
        for i in range(iters):
            total = total + check(make(d))
        print(iters, d, total)
        d = d + 4
    print(check(long_lived))
run(@MAXD@)
