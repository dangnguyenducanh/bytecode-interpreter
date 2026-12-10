-- loops: same algorithm as bench/tarn/loops.tarn (Lua integers, Tarn doubles)
local function run(n)
  local s = 0
  for i = 0, n - 1 do for j = 0, n - 1 do s = s + (i * j) % 7 end end
  return s
end
print(run(@N@))
