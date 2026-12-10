-- closures: same algorithm as bench/tarn/closures.tarn
local function make_counter() local n = 0; return function() n = n + 1; return n end end
local function compose(f, g) return function(x) return f(g(x)) end end
local function run(n1, n2)
  local c = make_counter()
  local s = 0
  for i = 0, n1 - 1 do s = (s + c()) % 1000003 end
  local inc = function(x) return x + 1 end
  local f = inc
  for k = 0, 8 do f = compose(f, inc) end
  for i = 0, n2 - 1 do s = (s + f(i)) % 1000003 end
  return s
end
print(run(@N1@, @N2@))
