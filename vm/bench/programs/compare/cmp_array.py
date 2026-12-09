import sys

n = int(sys.argv[1])
a = []
i = 0
while i < n:
    a.append(i)
    i = i + 1
total = 0
j = 0
while j < n:
    total = total + a[j]
    j = j + 1
print("sum=" + str(total))
