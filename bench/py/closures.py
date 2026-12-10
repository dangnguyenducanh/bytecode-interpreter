# closures: same algorithm as bench/tarn/closures.tarn
def make_counter():
    n = 0
    def counter():
        nonlocal n
        n = n + 1
        return n
    return counter
def compose(f, g):
    return lambda x: f(g(x))
def run(n1, n2):
    c = make_counter()
    s = 0
    for i in range(n1):
        s = (s + c()) % 1000003
    inc = lambda x: x + 1
    f = inc
    for k in range(9):
        f = compose(f, inc)
    for i in range(n2):
        s = (s + f(i)) % 1000003
    return s
print(run(@N1@, @N2@))
