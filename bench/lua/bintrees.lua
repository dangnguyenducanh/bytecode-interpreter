-- bintrees: same algorithm as bench/tarn/bintrees.tarn (tables {left, right})
local function make(d)
  if d == 0 then return {false, false} end
  return {make(d - 1), make(d - 1)}
end
local function check(t)
  if not t[1] then return 1 end
  return 1 + check(t[1]) + check(t[2])
end
local function run(maxd)
  local long_lived = make(maxd)
  local d = 4
  while d <= maxd do
    local iters = 1
    for k = 0, maxd - d + 3 do iters = iters * 2 end
    local total = 0
    for i = 0, iters - 1 do total = total + check(make(d)) end
    print(iters .. " " .. d .. " " .. total)
    d = d + 4
  end
  print(check(long_lived))
end
run(@MAXD@)
