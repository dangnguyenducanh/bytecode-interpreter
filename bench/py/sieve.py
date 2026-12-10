# sieve: same algorithm as bench/tarn/sieve.tarn
def sieve(n):
    flags = []
    for i in range(n):
        flags.append(True)
    i = 2
    while i * i < n:
        if flags[i]:
            j = i * i
            while j < n:
                flags[j] = False
                j = j + i
        i = i + 1
    c = 0
    for k in range(2, n):
        if flags[k]:
            c = c + 1
    return c
print(sieve(@N@))
