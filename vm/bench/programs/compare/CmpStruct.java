// Twin of cmp_struct.kq: by-value composites. Java has no value type
// before Valhalla: a record is an object, as the tuple is in cmp_struct.py.
public final class CmpStruct {
    record Vec(int x, int y, int z) { }

    static int dot(Vec a, Vec b) {
        return a.x() * b.x() + a.y() * b.y() + a.z() * b.z();
    }

    static Vec bump(Vec v, int d) {
        return new Vec(v.x() + d, v.y(), v.z() - d);
    }

    public static void main(String[] args) {
        int n = Integer.parseInt(args[0]);
        long acc = 0;
        Vec[] table = new Vec[16];
        for (int k = 0; k < 16; k++) {
            table[k] = new Vec(k, k + 1, k + 2);
        }
        int i = 0;
        while (i < n) {
            Vec p = new Vec(i & 15, (i >> 4) & 15, 3);
            Vec q = p;
            Vec r = bump(q, 1);
            Vec s = table[i & 15];
            table[(i + 1) & 15] = r;
            int t0 = s.x();
            int t1 = r.z();
            Object w = Integer.valueOf(t0 + t1);
            acc = acc + dot(p, s) + (Integer) w;
            i = i + 1;
        }
        System.out.println("acc=" + acc);
    }
}
