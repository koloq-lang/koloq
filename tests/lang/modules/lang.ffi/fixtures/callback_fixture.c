/*
 * Minimal native fixture for lang.ffi's callback() end-to-end test
 * (90-lang.ffi.md).
 *
 * Deliberately scalar-only (no pointer/array parameters): lang.ffi's
 * NativePtr is opaque and non-dereferencable by design (module header,
 * "no raw memory exposed"), so a pointer-based callback (qsort's
 * comparator, bsearch, ...) cannot be meaningfully exercised from Koloq -
 * these two functions instead demonstrate the callback mechanism itself
 * (a C library invoking a Koloq-backed function pointer, synchronously,
 * on the same thread) with plain int32/void signatures.
 */

/* Windows exports only what a DLL declares: dllexport there. */
#ifdef _WIN32
#define FFI_EXPORT __declspec(dllexport)
#else
#define FFI_EXPORT
#endif

FFI_EXPORT int apply_twice(int x, int (*f)(int)) {
    return f(f(x));
}

FFI_EXPORT void call_n_times(int n, void (*f)(void)) {
    for (int i = 0; i < n; i++) {
        f();
    }
}
