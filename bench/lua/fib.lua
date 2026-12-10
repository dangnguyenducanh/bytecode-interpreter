-- fib: naive recursive fibonacci (same algorithm as bench/tarn/fib.tarn)
local function fib(n) if n < 2 then return n end return fib(n - 1) + fib(n - 2) end
print(fib(@N@))
