/*
 * Minimal native fixture for lang.ffi's out_param()/CType.OUT end-to-end
 * test (90-lang.ffi.md).
 *
 * Three shapes, chosen to mirror what a real out-parameter API (e.g.
 * SQLite's sqlite3_open/sqlite3_prepare_v2) actually looks like:
 *   - a single scalar out-parameter (make_value)
 *   - multiple independent out-parameters in one call (make_two)
 *   - a return value AND an out-parameter together (fill_optional) -
 *     exactly sqlite3_open's own shape (int rc, plus a written-through
 *     handle), the case that most directly de-risks using this mechanism
 *     for a real sqlite driver.
 */

/* Windows exports only what a DLL declares: dllexport there. */
#ifdef _WIN32
#define FFI_EXPORT __declspec(dllexport)
#else
#define FFI_EXPORT
#endif

FFI_EXPORT void make_value(int in, int *out) {
    *out = in * 2;
}

FFI_EXPORT void make_two(int a, int b, int *sum, int *diff) {
    *sum = a + b;
    *diff = a - b;
}

FFI_EXPORT int fill_optional(int in, int *out) {
    *out = in + 100;
    return in * 3;
}
