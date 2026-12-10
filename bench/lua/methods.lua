-- methods: same algorithm as bench/tarn/methods.tarn (metatable + __index)
local Vec = {}
Vec.__index = Vec
local function new(x, y) return setmetatable({x = x, y = y}, Vec) end
function Vec.add(self, o) return new(self.x + o.x, self.y + o.y) end
function Vec.dot(self, o) return self.x * o.x + self.y * o.y end
function Vec.scale(self, k) return new(self.x * k, self.y * k) end
local function run(n)
  local a = new(1, 2)
  local b = new(3, 4)
  local s = 0
  for i = 0, n - 1 do
    local c = a:add(b)
    local d = c:scale(2)
    s = (s + d:dot(a) + i) % 1000003
  end
  return s
end
print(run(@N@))
