-- Twin of cmp_string.kq: a buffer joined once, then read byte by byte.
local n = tonumber(arg[1])
local parts = {}
local k = 0
while k < n do
    parts[#parts + 1] = "x"
    k = k + 1
end
local s = table.concat(parts)
local sum = 0
local i = 1
while i <= #s do
    sum = sum + string.byte(s, i)
    i = i + 1
end
print("sum=" .. sum)
