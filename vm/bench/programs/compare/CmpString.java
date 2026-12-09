// Twin of cmp_string.kq: a string built piece by piece, then read char by char.
public final class CmpString {
    public static void main(String[] args) {
        int n = Integer.parseInt(args[0]);
        StringBuilder sb = new StringBuilder();
        int k = 0;
        while (k < n) {
            sb.append("x");
            k = k + 1;
        }
        String s = sb.toString();
        long sum = 0;
        int i = 0;
        while (i < s.length()) {
            sum = sum + s.charAt(i);
            i = i + 1;
        }
        System.out.println("sum=" + sum);
    }
}
