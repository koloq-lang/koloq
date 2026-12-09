import sys

n = int(sys.argv[1])
total = 0
i = 0
while i < n:
    total = total + (i & 7)
    i = i + 1
print("sum=" + str(total))
