-- sieve: same algorithm as bench/tarn/sieve.tarn (table indexed from 0)
local function sieve(n)
  local flags = {}
  for i = 0, n - 1 do flags[i] = true end
  local i = 2
  while i * i < n do
    if flags[i] then
      local j = i * i
      while j < n do flags[j] = false; j = j + i end
    end
    i = i + 1
  end
  local c = 0
  for k = 2, n - 1 do if flags[k] then c = c + 1 end end
  return c
end
print(sieve(@N@))
