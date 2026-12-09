-- Twin of cmp_loop.kq.
local n = tonumber(arg[1])
local sum = 0
local i = 0
while i < n do
    sum = sum + (i & 7)
    i = i + 1
end
print("sum=" .. sum)
