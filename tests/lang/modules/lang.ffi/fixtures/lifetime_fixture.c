/*
 * Native fixture for lang.ffi's lifetimes: a string returned as the very
 * pointer the caller passed in (the VM reads the result before it frees its
 * argument copy), and a function called again after its library
 * was closed (it must raise, not jump into the unloaded code).
 */

/* Windows exports only what a DLL declares: dllexport there. */
#ifdef _WIN32
#define FFI_EXPORT __declspec(dllexport)
#else
#define FFI_EXPORT
#endif

FFI_EXPORT const char *echo_string(const char *s) {
    return s;
}

FFI_EXPORT int twice(int v) {
    return v * 2;
}
