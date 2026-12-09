// Twin of cmp_fib.kq: recursive calls.
public final class CmpFib {
    static int fib(int n) {
        if (n < 2) {
            return n;
        }
        return fib(n - 1) + fib(n - 2);
    }

    public static void main(String[] args) {
        int n = Integer.parseInt(args[0]);
        System.out.println("fib=" + fib(n));
    }
}
