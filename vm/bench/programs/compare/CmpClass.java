// Twin of cmp_class.kq: two objects allocated and a method call per iteration.
public final class CmpClass {
    static final class Point {
        int x;
        int y;
        Point(int x, int y) {
            this.x = x;
            this.y = y;
        }
        int dot(Point other) {
            return x * other.x + y * other.y;
        }
    }

    public static void main(String[] args) {
        int n = Integer.parseInt(args[0]);
        long acc = 0;
        int i = 0;
        while (i < n) {
            Point p = new Point(i & 15, (i >> 4) & 15);
            Point q = new Point(3, 4);
            acc = acc + p.dot(q);
            i = i + 1;
        }
        System.out.println("acc=" + acc);
    }
}
