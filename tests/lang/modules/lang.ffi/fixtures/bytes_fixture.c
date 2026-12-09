/*
 * Minimal native fixture for lang.ffi's read_bytes()/carray<uint8> BLOB
 * support test: a native-owned buffer read back via read_bytes() (mirrors
 * sqlite3_column_blob's pointer + sqlite3_column_bytes' length shape), and
 * a Koloq-built byte array passed IN as a real call argument (mirrors
 * sqlite3_bind_blob's shape).
 */

/* Windows exports only what a DLL declares: dllexport there. */
#ifdef _WIN32
#define FFI_EXPORT __declspec(dllexport)
#else
#define FFI_EXPORT
#endif

static const unsigned char BLOB_DATA[5] = {10, 20, 30, 40, 50};

/* OUT direction: a native-owned buffer + its length, read back via
 * read_bytes(). */
FFI_EXPORT const void *get_blob(void) {
    return BLOB_DATA;
}

FFI_EXPORT int get_blob_len(void) {
    return 5;
}

/* IN direction: a Koloq array<uint8> passed by value (decays to a
 * pointer), like sqlite3_bind_blob's data argument. */
FFI_EXPORT int bytes_sum(const unsigned char *data, int n) {
    int total = 0;
    int i;
    for (i = 0; i < n; i++) {
        total += data[i];
    }
    return total;
}
