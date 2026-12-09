/*
 * Minimal native fixture for lang.ffi's STRUCT/ARRAY-in-Symbol.call
 * end-to-end test (90-lang.ffi.md, call-path
 * integration): passing an already-marshaled cstruct<T>/carray<T> CValue as
 * a real call argument, and getting a struct back as a real call's return
 * value (Library.symbol_struct_ret<T>).
 */

/* Windows exports only what a DLL declares: dllexport there. */
#ifdef _WIN32
#define FFI_EXPORT __declspec(dllexport)
#else
#define FFI_EXPORT
#endif

typedef struct {
    int x;
    int y;
} Point;

/* STRUCT as a call argument, passed by value. */
FFI_EXPORT int point_sum(Point p) {
    return p.x + p.y;
}

/* STRUCT returned by value. */
FFI_EXPORT Point make_point(int x, int y) {
    Point p;
    p.x = x;
    p.y = y;
    return p;
}

/* Both directions together: a struct argument AND a struct return. */
FFI_EXPORT Point scale_point(Point p, int factor) {
    Point out;
    out.x = p.x * factor;
    out.y = p.y * factor;
    return out;
}

/* ARRAY as a call argument (decays to a pointer, like any C array param). */
FFI_EXPORT int array_sum(int *arr, int n) {
    int total = 0;
    int i;
    for (i = 0; i < n; i++) {
        total += arr[i];
    }
    return total;
}
