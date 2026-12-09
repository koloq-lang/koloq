import sys

n = int(sys.argv[1])
parts = []
k = 0
while k < n:
    parts.append("x")
    k = k + 1
s = "".join(parts)
total = 0
i = 0
while i < len(s):
    total = total + ord(s[i])
    i = i + 1
print("sum=" + str(total))
