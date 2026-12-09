-- Twin of cmp_struct.kq: a struct is a table, as the tuple is in Python.
local function dot(a, b)
    return a.x * b.x + a.y * b.y + a.z * b.z
end
local function bump(v, d)
    return { x = v.x + d, y = v.y, z = v.z - d }
end

local n = tonumber(arg[1])
local acc = 0
local tbl = {}
for k = 0, 15 do
    tbl[k] = { x = k, y = k + 1, z = k + 2 }
end
local i = 0
while i < n do
    local p = { x = i & 15, y = (i >> 4) & 15, z = 3 }
    local q = p
    local r = bump(q, 1)
    local s = tbl[i & 15]
    tbl[(i + 1) & 15] = r
    local t = { s.x, r.z }
    local w = t[1] + t[2]
    acc = acc + dot(p, s) + w
    i = i + 1
end
print("acc=" .. acc)
