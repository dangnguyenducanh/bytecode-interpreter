# fib: naive recursive fibonacci (same algorithm as bench/tarn/fib.tarn)
def fib(n):
    if n < 2:
        return n
    return fib(n - 1) + fib(n - 2)
print(fib(@N@))
