-- strbuild: same algorithm as bench/tarn/strbuild.tarn
local function build_concat(n)
  local s = ""
  for i = 0, n - 1 do s = s .. "x" end
  return #s
end
local function build_join(n)
  local xs = {}
  for i = 0, n - 1 do xs[#xs + 1] = tostring(i % 100) end
  return #table.concat(xs, ",")
end
print(build_concat(@N_CONCAT@) .. " " .. build_join(@N_JOIN@))
