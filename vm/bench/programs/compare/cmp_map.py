import sys

n = int(sys.argv[1])
m = {}
i = 0
while i < n:
    m[i] = i
    i = i + 1
total = 0
j = 0
while j < n:
    if j in m:
        total = total + m[j]
    j = j + 1
print("sum=" + str(total))
