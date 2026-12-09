-- Twin of cmp_array.kq.
local n = tonumber(arg[1])
local a = {}
local i = 0
while i < n do
    a[#a + 1] = i
    i = i + 1
end
local sum = 0
local j = 0
while j < n do
    sum = sum + a[j + 1]
    j = j + 1
end
print("sum=" .. sum)
