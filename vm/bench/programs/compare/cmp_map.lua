-- Twin of cmp_map.kq. Integer keys 0..n-1: Lua puts most of them in the
-- array part of the table, as it would for any program written this way.
local n = tonumber(arg[1])
local m = {}
local i = 0
while i < n do
    m[i] = i
    i = i + 1
end
local sum = 0
local j = 0
while j < n do
    local v = m[j]
    if v ~= nil then
        sum = sum + v
    end
    j = j + 1
end
print("sum=" .. sum)
