-- Twin of cmp_class.kq: objects as tables with a metatable.
local Point = {}
Point.__index = Point
function Point.new(x, y)
    return setmetatable({ x = x, y = y }, Point)
end
function Point:dot(other)
    return self.x * other.x + self.y * other.y
end

local n = tonumber(arg[1])
local acc = 0
local i = 0
while i < n do
    local p = Point.new(i & 15, (i >> 4) & 15)
    local q = Point.new(3, 4)
    acc = acc + p:dot(q)
    i = i + 1
end
print("acc=" .. acc)
