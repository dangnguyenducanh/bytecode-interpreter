# methods: same algorithm as bench/tarn/methods.tarn (class with __slots__)
class Vec:
    __slots__ = ("x", "y")
    def __init__(self, x, y):
        self.x = x
        self.y = y
    def add(self, o):
        return Vec(self.x + o.x, self.y + o.y)
    def dot(self, o):
        return self.x * o.x + self.y * o.y
    def scale(self, k):
        return Vec(self.x * k, self.y * k)
def run(n):
    a = Vec(1, 2)
    b = Vec(3, 4)
    s = 0
    for i in range(n):
        c = a.add(b)
        d = c.scale(2)
        s = (s + d.dot(a) + i) % 1000003
    return s
print(run(@N@))
