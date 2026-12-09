import sys

class Point:
    __slots__ = ("x", "y")
    def __init__(self, x, y):
        self.x = x
        self.y = y
    def dot(self, other):
        return self.x * other.x + self.y * other.y

n = int(sys.argv[1])
acc = 0
i = 0
while i < n:
    p = Point(i & 15, (i >> 4) & 15)
    q = Point(3, 4)
    acc = acc + p.dot(q)
    i = i + 1
print("acc=" + str(acc))
