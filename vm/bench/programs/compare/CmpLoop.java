// Twin of cmp_loop.kq: the same logic, in Java.
public final class CmpLoop {
    public static void main(String[] args) {
        int n = Integer.parseInt(args[0]);
        long sum = 0;
        int i = 0;
        while (i < n) {
            sum = sum + (i & 7);
            i = i + 1;
        }
        System.out.println("sum=" + sum);
    }
}
