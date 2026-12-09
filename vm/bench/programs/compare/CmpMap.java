// Twin of cmp_map.kq: a map of ints, filled then read.
import java.util.HashMap;

public final class CmpMap {
    public static void main(String[] args) {
        int n = Integer.parseInt(args[0]);
        HashMap<Integer, Integer> m = new HashMap<>();
        int i = 0;
        while (i < n) {
            m.put(i, i);
            i = i + 1;
        }
        long sum = 0;
        int j = 0;
        while (j < n) {
            if (m.containsKey(j)) {
                sum = sum + m.get(j);
            }
            j = j + 1;
        }
        System.out.println("sum=" + sum);
    }
}
