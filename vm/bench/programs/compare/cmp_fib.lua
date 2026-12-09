-- Twin of cmp_fib.kq.
local function fib(n)
    if n < 2 then
        return n
    end
    return fib(n - 1) + fib(n - 2)
end
print("fib=" .. fib(tonumber(arg[1])))
