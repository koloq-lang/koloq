/* Copyright (c) 2026 Koloq contributors
 * SPDX-License-Identifier: MIT OR Apache-2.0 */
/* `hash` (0x0B01, 0x0B05-0x0B08): fast non-cryptographic
 * hashing (xxHash64; FNV-1a 64-bit) plus the
 * error-detection checksums CRC-32/IEEE, CRC-64/XZ and Adler-32. Every
 * algorithm here is a standard, well-known one hand-rolled in C, bit-exact
 * (xxHash64, FNV-1a, CRC-64/XZ with its table-building loop, and
 * CRC-32/IEEE and Adler-32 as zlib's `crc32`/`adler32` compute them) --
 * no external library needed for any of them.
 *
 * The ids 0x0B02-0x0B04 are unused: hash.Hasher keeps the bytes it absorbs in the heap and
 * hashes them at once, so no native state outlives a Hasher.
 */
#include "kqvm/native.h"

#if KQVM_ENABLE_HASH
#include "kqvm/opcode.h"
#include "kqvm/pal.h"

#include <stdlib.h>
#include <string.h>

#define KQVM_NATIVE_ID_HASH_XX64 0x0B01u
#define KQVM_NATIVE_ID_HASH_FNV1A 0x0B05u
#define KQVM_NATIVE_ID_HASH_CRC32 0x0B06u
#define KQVM_NATIVE_ID_HASH_CRC64 0x0B07u
#define KQVM_NATIVE_ID_HASH_ADLER32 0x0B08u

/* How many bytes a hash takes between two tests of its message's deadline. */
#define KQVM_HASH_SLICE ((size_t)1 << 20)

/* ---- Little-endian byte readers ---------------------------------------
 * Explicit byte assembly, not a native-order memcpy -- xxHash64's own
 * spec reads 8/4-byte little-endian words regardless of host byte order
 * (same reasoning as value.c's own kqvm_read_le).
 */
static uint64_t kqvm_hash_read_le64(const uint8_t* p) {
    uint64_t v = 0;
    for (int i = 0; i < 8; i++) {
        v |= ((uint64_t)p[i]) << (8 * i);
    }
    return v;
}

static uint32_t kqvm_hash_read_le32(const uint8_t* p) {
    uint32_t v = 0;
    for (int i = 0; i < 4; i++) {
        v |= ((uint32_t)p[i]) << (8 * i);
    }
    return v;
}

/* ---- xxHash64 -----------------------------------------------------------
 * Every operation wraps in unsigned 64-bit arithmetic, as the algorithm
 * requires, so no explicit masking is needed in C.
 */
#define KQVM_XXH_P1 0x9E3779B185EBCA87ULL
#define KQVM_XXH_P2 0xC2B2AE3D27D4EB4FULL
#define KQVM_XXH_P3 0x165667B19E3779F9ULL
#define KQVM_XXH_P4 0x85EBCA77C2B2AE63ULL
#define KQVM_XXH_P5 0x27D4EB2F165667C5ULL

static uint64_t kqvm_hash_rotl64(uint64_t x, int r) {
    return (x << r) | (x >> (64 - r));
}

static uint64_t kqvm_xxh_round(uint64_t acc, uint64_t inp) {
    acc += inp * KQVM_XXH_P2;
    acc = kqvm_hash_rotl64(acc, 31);
    acc *= KQVM_XXH_P1;
    return acc;
}

static uint64_t kqvm_xxh_merge_round(uint64_t acc, uint64_t val) {
    val = kqvm_xxh_round(0, val);
    acc ^= val;
    acc = acc * KQVM_XXH_P1 + KQVM_XXH_P4;
    return acc;
}

static uint64_t kqvm_xxh_avalanche(uint64_t h) {
    h ^= h >> 33;
    h *= KQVM_XXH_P2;
    h ^= h >> 29;
    h *= KQVM_XXH_P3;
    h ^= h >> 32;
    return h;
}

/* xxHash64 of `data`; 0, with `*late` set, when the message ran past its longest
 * (kqvm_native_past_deadline, tested every KQVM_HASH_SLICE bytes). */
static uint64_t kqvm_hash_xxh64(kqvm_cpu_t* cpu, const uint8_t* data, size_t len, uint64_t seed, int* late) {
    size_t i = 0;
    uint64_t h;
    if (len >= 32) {
        uint64_t v1 = seed + KQVM_XXH_P1 + KQVM_XXH_P2;
        uint64_t v2 = seed + KQVM_XXH_P2;
        uint64_t v3 = seed + 0;
        uint64_t v4 = seed - KQVM_XXH_P1;
        size_t limit = len - 32;
        while (i <= limit) {
            if (i != 0 && (i & (KQVM_HASH_SLICE - 1u)) == 0 && kqvm_native_past_deadline(cpu)) {
                *late = 1;
                return 0;
            }
            v1 = kqvm_xxh_round(v1, kqvm_hash_read_le64(data + i)); i += 8;
            v2 = kqvm_xxh_round(v2, kqvm_hash_read_le64(data + i)); i += 8;
            v3 = kqvm_xxh_round(v3, kqvm_hash_read_le64(data + i)); i += 8;
            v4 = kqvm_xxh_round(v4, kqvm_hash_read_le64(data + i)); i += 8;
        }
        h = kqvm_hash_rotl64(v1, 1) + kqvm_hash_rotl64(v2, 7) + kqvm_hash_rotl64(v3, 12) + kqvm_hash_rotl64(v4, 18);
        h = kqvm_xxh_merge_round(h, v1);
        h = kqvm_xxh_merge_round(h, v2);
        h = kqvm_xxh_merge_round(h, v3);
        h = kqvm_xxh_merge_round(h, v4);
    } else {
        h = seed + KQVM_XXH_P5;
    }
    h += (uint64_t)len;

    size_t remaining = len - i;
    while (remaining >= 8) {
        h ^= kqvm_xxh_round(0, kqvm_hash_read_le64(data + i));
        h = kqvm_hash_rotl64(h, 27) * KQVM_XXH_P1 + KQVM_XXH_P4;
        i += 8;
        remaining -= 8;
    }
    if (remaining >= 4) {
        h ^= (uint64_t)kqvm_hash_read_le32(data + i) * KQVM_XXH_P1;
        h = kqvm_hash_rotl64(h, 23) * KQVM_XXH_P2 + KQVM_XXH_P3;
        i += 4;
        remaining -= 4;
    }
    while (remaining > 0) {
        h ^= (uint64_t)data[i] * KQVM_XXH_P5;
        h = kqvm_hash_rotl64(h, 11) * KQVM_XXH_P1;
        i += 1;
        remaining -= 1;
    }
    return kqvm_xxh_avalanche(h);
}

/* ---- FNV-1a 64-bit ------------------------------------------------------- */
#define KQVM_FNV_OFFSET 0xCBF29CE484222325ULL
#define KQVM_FNV_PRIME 0x100000001B3ULL

/* FNV-1a continued from `h` over `data`: the hash so far, so that an input hashed by slices gives
 * the hash of the whole. */
static uint64_t kqvm_hash_fnv1a(const uint8_t* data, size_t len, uint64_t h) {
    for (size_t i = 0; i < len; i++) {
        h ^= data[i];
        h *= KQVM_FNV_PRIME;
    }
    return h;
}

/* ---- CRC-32/IEEE (the zlib/gzip/PNG/Ethernet polynomial, reflected) ------ */
static uint32_t g_kqvm_hash_crc32_table[256];

static void kqvm_hash_crc32_build_table(void) {
    for (uint32_t n = 0; n < 256; n++) {
        uint32_t c = n;
        for (int k = 0; k < 8; k++) {
            c = (c & 1u) ? (0xEDB88320u ^ (c >> 1)) : (c >> 1);
        }
        g_kqvm_hash_crc32_table[n] = c;
    }
}

static uint32_t kqvm_hash_crc32(const uint8_t* data, size_t len, uint32_t prev) {
    uint32_t crc = prev ^ 0xFFFFFFFFu;
    for (size_t i = 0; i < len; i++) {
        crc = g_kqvm_hash_crc32_table[(crc ^ data[i]) & 0xFFu] ^ (crc >> 8);
    }
    return crc ^ 0xFFFFFFFFu;
}

/* ---- CRC-64/XZ (ECMA-182 polynomial, reflected, init/xorout all-ones) ----
 * The checksum used by the .xz container -- not in any C standard library,
 * so its 256-entry table is built once here.
 */
static uint64_t g_kqvm_hash_crc64_table[256];

static void kqvm_hash_crc64_build_table(void) {
    const uint64_t poly = 0xC96C5795D7870F42ULL;
    for (uint32_t n = 0; n < 256; n++) {
        uint64_t c = n;
        for (int k = 0; k < 8; k++) {
            c = (c & 1u) ? (poly ^ (c >> 1)) : (c >> 1);
        }
        g_kqvm_hash_crc64_table[n] = c;
    }
}

static uint64_t kqvm_hash_crc64(const uint8_t* data, size_t len, uint64_t prev) {
    uint64_t crc = prev ^ 0xFFFFFFFFFFFFFFFFULL;
    for (size_t i = 0; i < len; i++) {
        crc = g_kqvm_hash_crc64_table[(crc ^ data[i]) & 0xFFu] ^ (crc >> 8);
    }
    return crc ^ 0xFFFFFFFFFFFFFFFFULL;
}

/* ---- Adler-32 (as used by zlib) -------------------------------------------
 * `prev` is a PRIOR Adler-32 result (1 to start, matching zlib's own
 * "empty input hashes to 1" convention) -- decomposing it back into its
 * own (a, b) running-sum state is exactly what zlib's own adler32_combine-
 * free resumption already does internally, so this needs no separate
 * "state" concept the way the CRCs' `prev` doesn't either.
 */
static uint32_t kqvm_hash_adler32(const uint8_t* data, size_t len, uint32_t prev) {
    uint32_t a = prev & 0xFFFFu;
    uint32_t b = (prev >> 16) & 0xFFFFu;
    for (size_t i = 0; i < len; i++) {
        a = (a + data[i]) % 65521u;
        b = (b + a) % 65521u;
    }
    return (b << 16) | a;
}

/* The CRC tables, built once, single-threaded, before any worker could call a hash native
 * (main.c). There is no xxHash64 stream handle table: hash.Hasher keeps its bytes in the heap,
 * so no native state outlives a Hasher. */
void kqvm_hash_module_init(void) {
    static int built = 0;
    if (!built) {
        kqvm_hash_crc32_build_table();
        kqvm_hash_crc64_build_table();
        built = 1;
    }
}

/* ---- native wrappers ------------------------------------------------------
 * A hash runs over its whole input in one call, and the input may be as large as the heap: each
 * one goes by slices of KQVM_HASH_SLICE bytes and tests its message's deadline between two
 * (Actor Mesh 7.4 rule 5 bis). Past it, the native returns 0, the actor faulted. The four
 * checksums carry their running value from one slice to the next, so the result is the one
 * hash of the whole. */

/* The checksum `kind` of `data`, from `prev`, by slices; 1, or 0 when the message ran past its
 * longest. */
enum { KQVM_HASH_FNV1A, KQVM_HASH_CRC32, KQVM_HASH_CRC64, KQVM_HASH_ADLER32 };
static int kqvm_hash_by_slices(kqvm_cpu_t* cpu, int kind, const uint8_t* data, size_t len, uint64_t prev,
                              uint64_t* out) {
    uint64_t h = prev;
    for (size_t off = 0; off < len; off += KQVM_HASH_SLICE) {
        if (off != 0 && kqvm_native_past_deadline(cpu)) {
            return 0;
        }
        size_t n = len - off < KQVM_HASH_SLICE ? len - off : KQVM_HASH_SLICE;
        switch (kind) {
            case KQVM_HASH_FNV1A: h = kqvm_hash_fnv1a(data + off, n, h); break;
            case KQVM_HASH_CRC32: h = kqvm_hash_crc32(data + off, n, (uint32_t)h); break;
            case KQVM_HASH_CRC64: h = kqvm_hash_crc64(data + off, n, h); break;
            default: h = kqvm_hash_adler32(data + off, n, (uint32_t)h); break;
        }
    }
    *out = h;
    return 1;
}

static int kqvm_native_hash_xx64(kqvm_cpu_t* cpu) {
    size_t d0, d1;
    kqvm_val_t s = kqvm_native_read_stack(cpu, 0, &d0);
    if (s.tag != KQVM_TYPE_STRING) {
        cpu->fault_opcode = KQVM_OP_CALLN;
        cpu->status = KQVM_STATUS_FAULTED;
        return 0;
    }
    uint32_t len;
    const uint8_t* bytes = kqvm_string_bytes(cpu->mem, s.as.u64, &len);
    kqvm_val_t seed_v = kqvm_native_read_stack(cpu, d0, &d1);
    int late = 0;
    uint64_t result = kqvm_hash_xxh64(cpu, bytes, len, seed_v.as.u64, &late);
    if (late) {
        return 0;   /* past its longest: the actor faulted */
    }
    kqvm_native_write_stack(cpu, d0 + d1, kqvm_val_u64(KQVM_TYPE_UINT64, result));
    return 1;
}

static int kqvm_native_hash_fnv1a(kqvm_cpu_t* cpu) {
    size_t d0;
    kqvm_val_t s = kqvm_native_read_stack(cpu, 0, &d0);
    if (s.tag != KQVM_TYPE_STRING) {
        cpu->fault_opcode = KQVM_OP_CALLN;
        cpu->status = KQVM_STATUS_FAULTED;
        return 0;
    }
    uint32_t len;
    const uint8_t* bytes = kqvm_string_bytes(cpu->mem, s.as.u64, &len);
    uint64_t result;
    if (!kqvm_hash_by_slices(cpu, KQVM_HASH_FNV1A, bytes, len, KQVM_FNV_OFFSET, &result)) {
        return 0;
    }
    kqvm_native_write_stack(cpu, d0, kqvm_val_u64(KQVM_TYPE_UINT64, result));
    return 1;
}

/* (data: array<uint8,0>) -> (bytes, delta) -- a null array ref reads as
 * zero elements ("empty for a null ref").
 */
static int kqvm_native_hash_read_uint8_array(kqvm_cpu_t* cpu, size_t sp_delta, size_t* out_delta,
                                             const uint8_t** out_bytes, uint32_t* out_len) {
    kqvm_val_t arr_v = kqvm_native_read_stack(cpu, sp_delta, out_delta);
    if (arr_v.as.u64 == 0) {
        *out_bytes = NULL;
        *out_len = 0;
        return 1;
    }
    kqvm_array_view_t view;
    if (!kqvm_array_load(cpu, arr_v.as.u64, &view)) {
        cpu->fault_opcode = KQVM_OP_CALLN;
        cpu->status = KQVM_STATUS_FAULTED;
        return 0;
    }
    *out_bytes = kqvm_obj_at(cpu->mem, view.elements_off);
    *out_len = view.size;
    return 1;
}

static int kqvm_native_hash_crc32(kqvm_cpu_t* cpu) {
    size_t d0, d1;
    const uint8_t* bytes;
    uint32_t len;
    if (!kqvm_native_hash_read_uint8_array(cpu, 0, &d0, &bytes, &len)) {
        return 0;
    }
    kqvm_val_t prev_v = kqvm_native_read_stack(cpu, d0, &d1);
    uint64_t result;
    if (!kqvm_hash_by_slices(cpu, KQVM_HASH_CRC32, bytes, len, (uint32_t)prev_v.as.u64, &result)) {
        return 0;
    }
    kqvm_native_write_stack(cpu, d0 + d1, kqvm_val_u64(KQVM_TYPE_UINT32, result));
    return 1;
}

static int kqvm_native_hash_crc64(kqvm_cpu_t* cpu) {
    size_t d0, d1;
    const uint8_t* bytes;
    uint32_t len;
    if (!kqvm_native_hash_read_uint8_array(cpu, 0, &d0, &bytes, &len)) {
        return 0;
    }
    kqvm_val_t prev_v = kqvm_native_read_stack(cpu, d0, &d1);
    uint64_t result;
    if (!kqvm_hash_by_slices(cpu, KQVM_HASH_CRC64, bytes, len, prev_v.as.u64, &result)) {
        return 0;
    }
    kqvm_native_write_stack(cpu, d0 + d1, kqvm_val_u64(KQVM_TYPE_UINT64, result));
    return 1;
}

static int kqvm_native_hash_adler32(kqvm_cpu_t* cpu) {
    size_t d0, d1;
    const uint8_t* bytes;
    uint32_t len;
    if (!kqvm_native_hash_read_uint8_array(cpu, 0, &d0, &bytes, &len)) {
        return 0;
    }
    kqvm_val_t prev_v = kqvm_native_read_stack(cpu, d0, &d1);
    uint64_t result;
    if (!kqvm_hash_by_slices(cpu, KQVM_HASH_ADLER32, bytes, len, (uint32_t)prev_v.as.u64, &result)) {
        return 0;
    }
    kqvm_native_write_stack(cpu, d0 + d1, kqvm_val_u64(KQVM_TYPE_UINT32, result));
    return 1;
}

int kqvm_native_dispatch_hash(kqvm_cpu_t* cpu, uint32_t native_id) {
    switch (native_id) {
        case KQVM_NATIVE_ID_HASH_XX64: return kqvm_native_hash_xx64(cpu);
        case KQVM_NATIVE_ID_HASH_FNV1A: return kqvm_native_hash_fnv1a(cpu);
        case KQVM_NATIVE_ID_HASH_CRC32: return kqvm_native_hash_crc32(cpu);
        case KQVM_NATIVE_ID_HASH_CRC64: return kqvm_native_hash_crc64(cpu);
        case KQVM_NATIVE_ID_HASH_ADLER32: return kqvm_native_hash_adler32(cpu);
        default:
            cpu->fault_opcode = KQVM_OP_CALLN;
            cpu->status = KQVM_STATUS_FAULTED;
            return 0;
    }
}
#endif /* KQVM_ENABLE_HASH */
