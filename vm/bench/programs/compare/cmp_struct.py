import sys

# Twin of cmp_struct.kq: a struct is a value, so every copy is a new object
# (CPython has no inline composite; the tuple of three ints is the closest).

def dot(a, b):
    return a[0] * b[0] + a[1] * b[1] + a[2] * b[2]

def bump(v, d):
    return (v[0] + d, v[1], v[2] - d)

n = int(sys.argv[1])
acc = 0
table = []
k = 0
while k < 16:
    table.append((k, k + 1, k + 2))
    k = k + 1
i = 0
while i < n:
    p = (i & 15, (i >> 4) & 15, 3)
    q = p
    r = bump(q, 1)
    s = table[i & 15]
    table[(i + 1) & 15] = r
    t = (s[0], r[2])
    w = t[0] + t[1]
    acc = acc + dot(p, s) + w
    i = i + 1
print("acc=" + str(acc))
