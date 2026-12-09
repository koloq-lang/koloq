// Twin of cmp_array.kq: a growable array of ints, then a sum.
public final class CmpArray {
    public static void main(String[] args) {
        int n = Integer.parseInt(args[0]);
        int[] a = new int[0];
        int size = 0;
        int i = 0;
        while (i < n) {
            if (size == a.length) {
                a = java.util.Arrays.copyOf(a, Math.max(8, a.length * 2));
            }
            a[size++] = i;
            i = i + 1;
        }
        long sum = 0;
        int j = 0;
        while (j < n) {
            sum = sum + a[j];
            j = j + 1;
        }
        System.out.println("sum=" + sum);
    }
}
