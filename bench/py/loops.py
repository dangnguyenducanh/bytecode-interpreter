# loops: same algorithm as bench/tarn/loops.tarn (Python ints, Tarn doubles)
def run(n):
    s = 0
    for i in range(n):
        for j in range(n):
            s = s + (i * j) % 7
    return s
print(run(@N@))
