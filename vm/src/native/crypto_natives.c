/* Copyright (c) 2026 Koloq contributors
 * SPDX-License-Identifier: MIT OR Apache-2.0 */
/* `crypto` core (12 ids, `0x0F01`-`0x0F0C`) -- cryptographic hashing (SHA-2,
 * SHA-3, BLAKE3, and SHA-1 for legacy interop), HMAC, a CSPRNG and a
 * constant-time comparison.
 *
 * Backed by OpenSSL 3.x for everything except BLAKE3, which is not in
 * OpenSSL at all and comes from the algorithm authors' own portable C
 * reference implementation, vendored under third_party/blake3 (see that
 * directory's README.koloq.md for what was taken and how it was verified).
 * OpenSSL for everything it has, the authors' code for BLAKE3: the two
 * most widely checked implementations available, chosen for that rather
 * than for convenience.
 *
 * Failure handling is uniformly SOFT: a
 * native here cannot raise a Koloq-visible exception, so every failure
 * returns a sentinel that crypto.kq checks and turns into CryptoException
 * itself. Empty array<uint8,0> for a digest/HMAC/random-bytes failure, -1
 * for a hash-init failure, and an unknown streaming handle is simply inert.
 *
 * On GC safety: every native here computes its whole result into a C buffer
 * FIRST, then makes exactly one array and memcpy's into it. That ordering is
 * not incidental. This VM's GC roots are the registers, the VM stack, the
 * globals and the vtable cache -- never the C stack -- so an array held only
 * in a native's local is collectable by the NEXT allocation in the same
 * call, as soon as it compacts or sweeps.
 * Nothing in this file allocates twice, which is what keeps it trivially
 * safe; anything added here that does must root the container first.
 */

#include "kqvm/determinism.h"
#include "kqvm/native.h"

#if KQVM_ENABLE_CRYPTO

#include <stdlib.h>
#include <string.h>

#include <openssl/err.h>
#include <openssl/crypto.h>
#include <openssl/evp.h>
#include <openssl/hmac.h>
#include <openssl/rand.h>
#include <openssl/params.h>
#include <openssl/core_names.h>

#include "blake3.h"

#include "kqvm/cpu.h"
#include "kqvm/memory.h"
#include "kqvm/opcode.h"
#include "kqvm/pal.h"
#include "kqvm/rtti.h"

/* crypto.Algorithm's own declaration order (crypto.kq). */
#define KQVM_CRYPTO_ALGO_SHA256   0
#define KQVM_CRYPTO_ALGO_SHA512   1
#define KQVM_CRYPTO_ALGO_SHA3_256 2
#define KQVM_CRYPTO_ALGO_BLAKE3   3

#define KQVM_CRYPTO_MAX_DIGEST 64u

/* ---- byte-array marshalling -------------------------------------------
 * Same shape as hash_natives.c's own reader: a null array reference reads
 * as zero bytes (a null array is an empty one to every byte native)
 * rather than faulting.
 */
static int kqvm_crypto_read_bytes(kqvm_cpu_t* cpu, size_t sp_delta, size_t* out_delta,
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

/* Writes `data` as a fresh array<uint8,0> into the reply slot at `delta`.
 * A program without `array<uint8,0>` registered gets ADDRESS 0, the same
 * graceful fallback every byte-array writer takes.
 */
static int kqvm_crypto_write_bytes(kqvm_cpu_t* cpu, size_t delta, const uint8_t* data, uint32_t len) {
    kqvm_type_id_t byte_array_type;
    if (!kqvm_find_dynamic_array_type(cpu->rtti, KQVM_TYPE_UINT8, &byte_array_type)) {
        kqvm_native_write_stack(cpu, delta, kqvm_val_address(KQVM_TYPE_ADDRESS, 0));
        return 1;
    }
    kqvm_val_t result;
    if (!kqvm_array_create(cpu, byte_array_type, len, len, 1, &result)) {
        cpu->fault_opcode = KQVM_OP_CALLN;
        cpu->status = KQVM_STATUS_FAULTED;
        return 0;
    }
    if (len > 0) {
        kqvm_array_view_t view;
        kqvm_array_load(cpu, result.as.u64, &view);
        memcpy(kqvm_mem_ptr(cpu->mem, view.elements_off), data, len);
    }
    kqvm_native_write_stack(cpu, delta, result);
    return 1;
}

/* ---- one-shot digests ---------------------------------------------------
 * `algo` here is crypto.Algorithm's ordinal, NOT an OpenSSL id; BLAKE3 has
 * no EVP_MD at all, so it is dispatched before OpenSSL is consulted.
 */
static const EVP_MD* kqvm_crypto_evp_md(int32_t algo) {
    switch (algo) {
        case KQVM_CRYPTO_ALGO_SHA256:   return EVP_sha256();
        case KQVM_CRYPTO_ALGO_SHA512:   return EVP_sha512();
        case KQVM_CRYPTO_ALGO_SHA3_256: return EVP_sha3_256();
        default: return NULL;
    }
}

/* A digest's input may be as large as the heap: it is absorbed by slices of KQVM_CRYPTO_SLICE bytes,
 * the message's deadline tested between two (Actor Mesh 7.4 rule 5 bis). */
#define KQVM_CRYPTO_SLICE ((size_t)1 << 20)

/* `data` given to `ctx` by slices; 1, or 0 with `*late` set when the message ran past its longest,
 * or 0 alone when OpenSSL failed. */
static int kqvm_crypto_md_update_by_slices(kqvm_cpu_t* cpu, EVP_MD_CTX* ctx, const uint8_t* data, size_t len, int* late) {
    for (size_t off = 0; off < len; off += KQVM_CRYPTO_SLICE) {
        if (off != 0 && kqvm_native_past_deadline(cpu)) {
            *late = 1;
            return 0;
        }
        size_t n = len - off < KQVM_CRYPTO_SLICE ? len - off : KQVM_CRYPTO_SLICE;
        if (EVP_DigestUpdate(ctx, data + off, n) != 1) {
            return 0;
        }
    }
    return 1;
}

/* As kqvm_crypto_md_update_by_slices, for BLAKE3. */
static int kqvm_crypto_b3_update_by_slices(kqvm_cpu_t* cpu, blake3_hasher* h, const uint8_t* data, size_t len, int* late) {
    for (size_t off = 0; off < len; off += KQVM_CRYPTO_SLICE) {
        if (off != 0 && kqvm_native_past_deadline(cpu)) {
            *late = 1;
            return 0;
        }
        size_t n = len - off < KQVM_CRYPTO_SLICE ? len - off : KQVM_CRYPTO_SLICE;
        blake3_hasher_update(h, data + off, n);
    }
    return 1;
}

/* The digest of `data` by `md` into `out`: its length, 0 on a failure or, `*late` set, past the
 * message's longest. */
static uint32_t kqvm_crypto_md_digest(kqvm_cpu_t* cpu, const EVP_MD* md, const uint8_t* data, size_t len,
                                     uint8_t out[KQVM_CRYPTO_MAX_DIGEST], int* late) {
    EVP_MD_CTX* ctx = EVP_MD_CTX_new();
    unsigned int out_len = 0;
    int ok = ctx != NULL && EVP_DigestInit_ex(ctx, md, NULL) == 1 &&
             kqvm_crypto_md_update_by_slices(cpu, ctx, data, len, late) && EVP_DigestFinal_ex(ctx, out, &out_len) == 1;
    EVP_MD_CTX_free(ctx);
    return ok ? (uint32_t)out_len : 0;
}

static uint32_t kqvm_crypto_digest(kqvm_cpu_t* cpu, int32_t algo, const uint8_t* data, uint32_t len,
                                   uint8_t out[KQVM_CRYPTO_MAX_DIGEST], int* late) {
    if (algo == KQVM_CRYPTO_ALGO_BLAKE3) {
        blake3_hasher h;
        blake3_hasher_init(&h);
        if (!kqvm_crypto_b3_update_by_slices(cpu, &h, data, len, late)) {
            return 0;
        }
        blake3_hasher_finalize(&h, out, BLAKE3_OUT_LEN);
        return BLAKE3_OUT_LEN;
    }
    const EVP_MD* md = kqvm_crypto_evp_md(algo);
    if (md == NULL) {
        return 0;
    }
    return kqvm_crypto_md_digest(cpu, md, data, len, out, late);
}

static int kqvm_crypto_one_shot(kqvm_cpu_t* cpu, int32_t algo) {
    size_t d0;
    const uint8_t* data;
    uint32_t len;
    if (!kqvm_crypto_read_bytes(cpu, 0, &d0, &data, &len)) {
        return 0;
    }
    uint8_t digest[KQVM_CRYPTO_MAX_DIGEST];
    int late = 0;
    uint32_t n = kqvm_crypto_digest(cpu, algo, data, len, digest, &late);
    if (late) {
        return 0;   /* past its longest: the actor faulted */
    }
    return kqvm_crypto_write_bytes(cpu, d0, digest, n);
}

/* SHA-1 is not in crypto.Algorithm at all (it backs no Hasher and no HMAC);
 * it exists only for legacy interop -- `uuid`'s v5 namespace hashing is the
 * real caller -- so it bypasses the algorithm table entirely. */
static int kqvm_native_crypto_sha1(kqvm_cpu_t* cpu) {
    size_t d0;
    const uint8_t* data;
    uint32_t len;
    if (!kqvm_crypto_read_bytes(cpu, 0, &d0, &data, &len)) {
        return 0;
    }
    uint8_t digest[KQVM_CRYPTO_MAX_DIGEST];
    int late = 0;
    uint32_t out_len = kqvm_crypto_md_digest(cpu, EVP_sha1(), data, len, digest, &late);
    if (late) {
        return 0;   /* past its longest: the actor faulted */
    }
    return kqvm_crypto_write_bytes(cpu, d0, digest, out_len);
}

/* ---- HMAC ---------------------------------------------------------------
 * Empty result when the key is empty or the algorithm is unsupported (the
 * failure signal). BLAKE3 has no EVP_MD, so `hmac(BLAKE3, ...)` is one of the
 * unsupported cases -- BLAKE3 has a keyed mode of its own instead of an
 * HMAC construction, and crypto.kq's own
 * Algorithm-to-HMAC surface never offers it.
 */
static int kqvm_native_crypto_hmac(kqvm_cpu_t* cpu) {
    size_t d0;
    kqvm_val_t algo_v = kqvm_native_read_stack(cpu, 0, &d0);
    size_t d1;
    const uint8_t* key;
    uint32_t key_len;
    if (!kqvm_crypto_read_bytes(cpu, d0, &d1, &key, &key_len)) {
        return 0;
    }
    size_t d2;
    const uint8_t* data;
    uint32_t data_len;
    if (!kqvm_crypto_read_bytes(cpu, d0 + d1, &d2, &data, &data_len)) {
        return 0;
    }
    size_t delta = d0 + d1 + d2;

    const EVP_MD* md = kqvm_crypto_evp_md((int32_t)algo_v.as.i64);
    if (md == NULL || key_len == 0) {
        return kqvm_crypto_write_bytes(cpu, delta, NULL, 0);
    }
    /* the data by slices, as a digest's (kqvm_crypto_md_update_by_slices) */
    uint8_t tag[KQVM_CRYPTO_MAX_DIGEST];
    size_t tag_len = 0;
    int late = 0;
    EVP_MAC* mac = EVP_MAC_fetch(NULL, "HMAC", NULL);
    EVP_MAC_CTX* mctx = mac != NULL ? EVP_MAC_CTX_new(mac) : NULL;
    OSSL_PARAM params[2];
    params[0] = OSSL_PARAM_construct_utf8_string(OSSL_MAC_PARAM_DIGEST, (char*)(uintptr_t)EVP_MD_get0_name(md), 0);
    params[1] = OSSL_PARAM_construct_end();
    int ok = mctx != NULL && EVP_MAC_init(mctx, key, key_len, params) == 1;
    for (size_t off = 0; ok && off < data_len; off += KQVM_CRYPTO_SLICE) {
        if (off != 0 && kqvm_native_past_deadline(cpu)) {
            late = 1;
            ok = 0;
            break;
        }
        size_t n = data_len - off < KQVM_CRYPTO_SLICE ? data_len - off : KQVM_CRYPTO_SLICE;
        ok = EVP_MAC_update(mctx, data + off, n) == 1;
    }
    if (ok && EVP_MAC_final(mctx, tag, &tag_len, sizeof tag) != 1) {
        ok = 0;
    }
    EVP_MAC_CTX_free(mctx);
    EVP_MAC_free(mac);
    if (late) {
        return 0;   /* past its longest: the actor faulted */
    }
    return kqvm_crypto_write_bytes(cpu, delta, tag, ok ? (uint32_t)tag_len : 0);
}

/* ---- CSPRNG ------------------------------------------------------------- */

/* Random bytes: OpenSSL's generator -- under `kqvm --deterministic`, the one
 * kqvm_crypto_deterministic_install put in its place. 1 on success, as RAND_bytes. */
int kqvm_crypto_rand_bytes(uint8_t* out, size_t n) {
    return RAND_bytes(out, (int)n);
}

/* The two generators kqvm_crypto_deterministic_install put in place, given back at the end: they are
 * held by the main thread's own storage, which OpenSSL frees only when a thread stops. Registered
 * after OpenSSL's own atexit, so run before it. */
static void kqvm_crypto_deterministic_release(void) {
    RAND_set0_public(NULL, NULL);
    RAND_set0_private(NULL, NULL);
}

/* Under `kqvm --deterministic`, OpenSSL's public and private generators of the thread that runs
 * the program -- the main thread, which the mode's engine runs every actor on -- replaced by two
 * DRBGs (CTR-DRBG, AES-256) whose entropy is the run's seed, through OpenSSL's TEST-RAND: every
 * byte the program's code draws -- `crypto.random_bytes`, the keys, the nonces of the signatures
 * -- comes from the seed, and a run replays; none of it is secret (kqvm.md 8). A call that waits for
 * the outside runs on a thread of its own, with OpenSSL's own generator, as what comes from outside
 * is not reproducible anyway. 0 when OpenSSL refuses one of the steps. */
int kqvm_crypto_deterministic_install(void) {
    uint8_t entropy[256];
    kqvm_det_fill(KQVM_DET_STREAM_CRYPTO, entropy, sizeof entropy);
    EVP_RAND* test = EVP_RAND_fetch(NULL, "TEST-RAND", NULL);
    EVP_RAND* drbg = EVP_RAND_fetch(NULL, "CTR-DRBG", NULL);
    EVP_RAND_CTX* source = test != NULL ? EVP_RAND_CTX_new(test, NULL) : NULL;
    int ok = source != NULL && drbg != NULL;
    unsigned int strength = 256;
    if (ok) {
        OSSL_PARAM p[2] = { OSSL_PARAM_construct_uint(OSSL_RAND_PARAM_STRENGTH, &strength), OSSL_PARAM_construct_end() };
        OSSL_PARAM q[3] = { OSSL_PARAM_construct_octet_string(OSSL_RAND_PARAM_TEST_ENTROPY, entropy, sizeof entropy),
                            OSSL_PARAM_construct_octet_string(OSSL_RAND_PARAM_TEST_NONCE, entropy, 16),
                            OSSL_PARAM_construct_end() };
        ok = EVP_RAND_CTX_set_params(source, p) && EVP_RAND_instantiate(source, strength, 0, NULL, 0, q) &&
             EVP_RAND_enable_locking(source);
    }
    for (int which = 0; ok && which < 2; which++) {
        EVP_RAND_CTX* ctx = EVP_RAND_CTX_new(drbg, source);
        unsigned int never = 0;         /* no reseed: the source gives its entropy once */
        char cipher[] = "AES-256-CTR";
        OSSL_PARAM r[3] = { OSSL_PARAM_construct_utf8_string(OSSL_DRBG_PARAM_CIPHER, cipher, 0),
                            OSSL_PARAM_construct_uint(OSSL_DRBG_PARAM_RESEED_REQUESTS, &never),
                            OSSL_PARAM_construct_end() };
        static const unsigned char personal[2][8] = { "public", "private" };
        ok = ctx != NULL && EVP_RAND_instantiate(ctx, strength, 0, personal[which], 7, r) &&
             EVP_RAND_enable_locking(ctx) &&
             (which == 0 ? RAND_set0_public(NULL, ctx) : RAND_set0_private(NULL, ctx));
        if (!ok) {
            EVP_RAND_CTX_free(ctx);
        }
    }
    if (ok) {
        atexit(kqvm_crypto_deterministic_release);
    }
    EVP_RAND_CTX_free(source);           /* the two DRBGs hold it: this reference was ours */
    EVP_RAND_free(test);
    EVP_RAND_free(drbg);
    OPENSSL_cleanse(entropy, sizeof entropy);
    return ok;
}

static int kqvm_native_crypto_random_bytes(kqvm_cpu_t* cpu) {
    size_t d0;
    kqvm_val_t n_v = kqvm_native_read_stack(cpu, 0, &d0);
    uint64_t n = n_v.as.u64;
    /* n == 0 is handled Koloq-side and never reaches here, which is what
     * keeps "empty" an unambiguous FAILURE signal rather than a legitimate
     * answer (crypto.kq's own comment). A pathological n is refused the
     * same way an entropy failure is. */
    if (n == 0 || n > (uint64_t)UINT32_MAX) {
        return kqvm_crypto_write_bytes(cpu, d0, NULL, 0);
    }
    uint8_t* buf = (uint8_t*)malloc((size_t)n);
    if (buf == NULL) {
        return kqvm_crypto_write_bytes(cpu, d0, NULL, 0);
    }
    uint32_t len = (kqvm_crypto_rand_bytes(buf, (size_t)n) == 1) ? (uint32_t)n : 0;
    int rc = kqvm_crypto_write_bytes(cpu, d0, buf, len);
    OPENSSL_cleanse(buf, (size_t)n);
    free(buf);
    return rc;
}

/* Uniform in [min, max), UNBIASED. The reference uses secrets.randbelow,
 * which rejects rather than folding, so a plain `random % range` here would
 * be a real (if small) distribution difference on ranges that do not divide
 * a power of two -- not the kind of divergence to accept silently in a
 * CSPRNG. Same rejection method: draw the smallest number of bits that
 * covers the range and redraw while the value is out of bounds.
 */
static int kqvm_native_crypto_random_int(kqvm_cpu_t* cpu) {
    size_t d0;
    kqvm_val_t min_v = kqvm_native_read_stack(cpu, 0, &d0);
    size_t d1;
    kqvm_val_t max_v = kqvm_native_read_stack(cpu, d0, &d1);
    size_t delta = d0 + d1;

    int64_t min_i = min_v.as.i64;
    int64_t max_i = max_v.as.i64;
    if (max_i <= min_i) {
        /* crypto.kq validates max > min before calling, so this is the
         * defensive branch: it answers `min`. */
        kqvm_native_write_stack(cpu, delta, kqvm_val_i64(KQVM_TYPE_INT64, min_i));
        return 1;
    }

    uint64_t range = (uint64_t)max_i - (uint64_t)min_i;
    unsigned bits = 0;
    while ((range - 1u) >> bits) {
        bits++;
    }
    uint64_t mask = (bits >= 64) ? ~(uint64_t)0 : (((uint64_t)1 << bits) - 1u);

    uint64_t draw = 0;
    for (int attempt = 0; attempt < 1000; attempt++) {
        uint8_t raw[8];
        if (kqvm_crypto_rand_bytes(raw, sizeof(raw)) != 1) {
            /* Entropy failure: falls back to `min` rather
             * than propagating an exception through a native. */
            kqvm_native_write_stack(cpu, delta, kqvm_val_i64(KQVM_TYPE_INT64, min_i));
            return 1;
        }
        memcpy(&draw, raw, sizeof(draw));
        draw &= mask;
        if (draw < range) {
            kqvm_native_write_stack(cpu, delta,
                                   kqvm_val_i64(KQVM_TYPE_INT64, (int64_t)((uint64_t)min_i + draw)));
            return 1;
        }
    }
    /* Unreachable in practice: masking to the range's own bit width makes
     * each draw succeed with probability > 1/2, so 1000 consecutive
     * rejections is about 2^-1000. Bounded anyway rather than looping
     * forever on a broken RNG. */
    kqvm_native_write_stack(cpu, delta, kqvm_val_i64(KQVM_TYPE_INT64, min_i));
    return 1;
}

/* ---- constant-time comparison -------------------------------------------
 * Differing lengths compare unequal at once, and only the EQUAL-length
 * path is constant time: CRYPTO_memcmp needs equal lengths, so the
 * length check is kept outside it. That leaks nothing:
 * a length difference is not secret here (a digest's length is a
 * property of the algorithm, not of the secret).
 */
static int kqvm_native_crypto_ct_eq(kqvm_cpu_t* cpu) {
    size_t d0;
    const uint8_t* a;
    uint32_t a_len;
    if (!kqvm_crypto_read_bytes(cpu, 0, &d0, &a, &a_len)) {
        return 0;
    }
    size_t d1;
    const uint8_t* b;
    uint32_t b_len;
    if (!kqvm_crypto_read_bytes(cpu, d0, &d1, &b, &b_len)) {
        return 0;
    }
    int equal = (a_len == b_len) &&
                (a_len == 0 || CRYPTO_memcmp(a, b, (size_t)a_len) == 0);
    kqvm_native_write_stack(cpu, d0 + d1, kqvm_val_i64(KQVM_TYPE_BOOL, equal ? 1 : 0));
    return 1;
}

/* ---- streaming hasher ---------------------------------------------------
 * Mutex-protected slots; a slot's state is MUTATED by update, so the mutex
 * covers the whole call, not just the table's shape. A handle is the slot's
 * 1-based index in its low 32 bits and the slot's generation in its high ones.
 *
 * A slot holds native memory (an EVP_MD_CTX) the collector cannot see, so
 * crypto.Hasher registers itself (crypto_hash_bind, 0x0F0D) with the
 * collector's finalisers
 * (gc.h): a copy of the Hasher (`clone`, a message to another actor) owns the
 * state too (`refs`); when the last owner dies,
 * kqvm_crypto_hasher_finalize frees its context, the slot is reused, and its
 * generation moves on -- a stale handle finds nothing, never another state.
 *
 * A slot is either an EVP_MD_CTX or a blake3_hasher, never both: BLAKE3 has
 * no EVP_MD to drive, so it carries its own context inline.
 */
typedef struct kqvm_crypto_hasher {
    int in_use;
    uint32_t gen;    /* the generation handles to this slot carry */
    uint32_t refs;   /* the Hashers that own it: the one that made it, and its copies (gc.h) */
    int32_t algo;
    EVP_MD_CTX* evp; /* NULL for BLAKE3 */
    blake3_hasher b3;
} kqvm_crypto_hasher_t;

static pal_mutex_t* g_kqvm_crypto_mutex = NULL;
static kqvm_crypto_hasher_t* g_kqvm_crypto_hashers = NULL;
static size_t g_kqvm_crypto_hasher_count = 0;
static size_t g_kqvm_crypto_hasher_capacity = 0;
static uint32_t* g_kqvm_crypto_hasher_free = NULL;   /* the slots freed by a finaliser, 0-based */
static size_t g_kqvm_crypto_hasher_free_count = 0;
static size_t g_kqvm_crypto_hasher_free_capacity = 0;

static void kqvm_crypto_hasher_finalize(uint64_t handle);
static void kqvm_crypto_hasher_retain(uint64_t handle);

void kqvm_crypto_module_init(void) {
    if (g_kqvm_crypto_mutex == NULL) {
        g_kqvm_crypto_mutex = pal_mutex_create();
    }
    kqvm_gc_final_set_kind(KQVM_GC_FINAL_CRYPTO_HASHER, kqvm_crypto_hasher_finalize, kqvm_crypto_hasher_retain);
}

void kqvm_crypto_module_destroy(void) {
    if (g_kqvm_crypto_mutex == NULL) {
        return;
    }
    pal_mutex_lock(g_kqvm_crypto_mutex);
    for (size_t i = 0; i < g_kqvm_crypto_hasher_count; i++) {
        if (g_kqvm_crypto_hashers[i].evp != NULL) {
            EVP_MD_CTX_free(g_kqvm_crypto_hashers[i].evp);
        }
    }
    free(g_kqvm_crypto_hashers);
    g_kqvm_crypto_hashers = NULL;
    free(g_kqvm_crypto_hasher_free);
    g_kqvm_crypto_hasher_free = NULL;
    g_kqvm_crypto_hasher_free_count = 0;
    g_kqvm_crypto_hasher_free_capacity = 0;
    g_kqvm_crypto_hasher_count = 0;
    g_kqvm_crypto_hasher_capacity = 0;
    pal_mutex_unlock(g_kqvm_crypto_mutex);
    pal_mutex_destroy(g_kqvm_crypto_mutex);
    g_kqvm_crypto_mutex = NULL;
}

/* Caller holds the mutex. */
static kqvm_crypto_hasher_t* kqvm_crypto_hasher_get_locked(int64_t handle) {
    uint64_t index = (uint64_t)handle & 0xFFFFFFFFu;
    uint32_t gen = (uint32_t)((uint64_t)handle >> 32);
    if (handle < 1 || index < 1 || index > (uint64_t)g_kqvm_crypto_hasher_count) {
        return NULL;
    }
    kqvm_crypto_hasher_t* h = &g_kqvm_crypto_hashers[index - 1];
    return (h->in_use && h->gen == gen) ? h : NULL;
}

/* The collector freed the Hasher that owned `handle` (gc.h): its context is freed and the slot
 * reused, under a new generation. After the module's destruction (the process ending), nothing. */
/* A copy of a Hasher owns its state too (gc.h). */
static void kqvm_crypto_hasher_retain(uint64_t handle) {
    if (g_kqvm_crypto_mutex == NULL) {
        return;
    }
    pal_mutex_lock(g_kqvm_crypto_mutex);
    kqvm_crypto_hasher_t* h = kqvm_crypto_hasher_get_locked((int64_t)handle);
    if (h != NULL) {
        h->refs++;
    }
    pal_mutex_unlock(g_kqvm_crypto_mutex);
}

static void kqvm_crypto_hasher_finalize(uint64_t handle) {
    if (g_kqvm_crypto_mutex == NULL) {
        return;
    }
    pal_mutex_lock(g_kqvm_crypto_mutex);
    kqvm_crypto_hasher_t* h = kqvm_crypto_hasher_get_locked((int64_t)handle);
    if (h != NULL && h->refs > 1) {
        h->refs--;   /* another Hasher (a copy) still owns it */
        h = NULL;
    }
    if (h != NULL) {
        if (h->evp != NULL) {
            EVP_MD_CTX_free(h->evp);
            h->evp = NULL;
        }
        h->in_use = 0;
        h->gen++;
        if (g_kqvm_crypto_hasher_free_count == g_kqvm_crypto_hasher_free_capacity) {
            size_t cap = g_kqvm_crypto_hasher_free_capacity == 0 ? 8 : g_kqvm_crypto_hasher_free_capacity * 2;
            uint32_t* grown = (uint32_t*)realloc(g_kqvm_crypto_hasher_free, cap * sizeof(uint32_t));
            if (grown != NULL) {
                g_kqvm_crypto_hasher_free = grown;
                g_kqvm_crypto_hasher_free_capacity = cap;
            }
        }
        if (g_kqvm_crypto_hasher_free_count < g_kqvm_crypto_hasher_free_capacity) {
            g_kqvm_crypto_hasher_free[g_kqvm_crypto_hasher_free_count++] = (uint32_t)(h - g_kqvm_crypto_hashers);
        }
    }
    pal_mutex_unlock(g_kqvm_crypto_mutex);
}

static int kqvm_native_crypto_hash_init(kqvm_cpu_t* cpu) {
    size_t d0;
    kqvm_val_t algo_v = kqvm_native_read_stack(cpu, 0, &d0);
    int32_t algo = (int32_t)algo_v.as.i64;

    if (algo != KQVM_CRYPTO_ALGO_BLAKE3 && kqvm_crypto_evp_md(algo) == NULL) {
        kqvm_native_write_stack(cpu, d0, kqvm_val_i64(KQVM_TYPE_INT64, -1));
        return 1;
    }

    pal_mutex_lock(g_kqvm_crypto_mutex);
    /* a slot a finaliser freed first, else a new one */
    int reused = g_kqvm_crypto_hasher_free_count > 0;
    size_t index;
    if (reused) {
        index = g_kqvm_crypto_hasher_free[--g_kqvm_crypto_hasher_free_count];
    } else {
        if (g_kqvm_crypto_hasher_count == g_kqvm_crypto_hasher_capacity) {
            size_t new_cap = (g_kqvm_crypto_hasher_capacity == 0) ? 8 : g_kqvm_crypto_hasher_capacity * 2;
            kqvm_crypto_hasher_t* grown =
                (kqvm_crypto_hasher_t*)realloc(g_kqvm_crypto_hashers, new_cap * sizeof(kqvm_crypto_hasher_t));
            if (grown == NULL) {
                pal_mutex_unlock(g_kqvm_crypto_mutex);
                kqvm_native_write_stack(cpu, d0, kqvm_val_i64(KQVM_TYPE_INT64, -1));
                return 1;
            }
            g_kqvm_crypto_hashers = grown;
            g_kqvm_crypto_hasher_capacity = new_cap;
        }
        index = g_kqvm_crypto_hasher_count;
        g_kqvm_crypto_hashers[index].gen = 0;
    }
    kqvm_crypto_hasher_t* slot = &g_kqvm_crypto_hashers[index];
    uint32_t gen = slot->gen;
    memset(slot, 0, sizeof(*slot));
    slot->gen = gen;
    slot->algo = algo;
    slot->refs = 1;
    if (algo == KQVM_CRYPTO_ALGO_BLAKE3) {
        blake3_hasher_init(&slot->b3);
    } else {
        slot->evp = EVP_MD_CTX_new();
        if (slot->evp == NULL || EVP_DigestInit_ex(slot->evp, kqvm_crypto_evp_md(algo), NULL) != 1) {
            if (slot->evp != NULL) {
                EVP_MD_CTX_free(slot->evp);
                slot->evp = NULL;
            }
            if (reused) {
                g_kqvm_crypto_hasher_free_count++;   /* still free */
            }
            pal_mutex_unlock(g_kqvm_crypto_mutex);
            kqvm_native_write_stack(cpu, d0, kqvm_val_i64(KQVM_TYPE_INT64, -1));
            return 1;
        }
    }
    slot->in_use = 1;
    if (!reused) {
        g_kqvm_crypto_hasher_count++;
    }
    int64_t handle = (int64_t)(((uint64_t)gen << 32) | (uint64_t)(index + 1));
    pal_mutex_unlock(g_kqvm_crypto_mutex);

    kqvm_native_write_stack(cpu, d0, kqvm_val_i64(KQVM_TYPE_INT64, handle));

    return 1;
}

static int kqvm_native_crypto_hash_update(kqvm_cpu_t* cpu) {
    size_t d0;
    kqvm_val_t handle_v = kqvm_native_read_stack(cpu, 0, &d0);
    size_t d1;
    const uint8_t* data;
    uint32_t len;
    if (!kqvm_crypto_read_bytes(cpu, d0, &d1, &data, &len)) {
        return 0;
    }
    pal_mutex_lock(g_kqvm_crypto_mutex);
    kqvm_crypto_hasher_t* h = kqvm_crypto_hasher_get_locked(handle_v.as.i64);
    int late = 0;
    if (h != NULL && len > 0) {
        /* by slices, as a one-shot digest: past the message's longest, the actor faults with the
         * hasher half fed, which only that actor holds */
        if (h->algo == KQVM_CRYPTO_ALGO_BLAKE3) {
            (void)kqvm_crypto_b3_update_by_slices(cpu, &h->b3, data, len, &late);
        } else {
            (void)kqvm_crypto_md_update_by_slices(cpu, h->evp, data, len, &late);
        }
    }
    pal_mutex_unlock(g_kqvm_crypto_mutex);
    return late ? 0 : 1; /* void: an unknown handle is a silent no-op */
}

/* NON-DESTRUCTIVE, and that is the whole difficulty on the OpenSSL side.
 * crypto.Hasher.finish() may be called repeatedly and absorbing more
 * afterwards is allowed (a permissive convention shared
 * with hash.Hasher), but EVP_DigestFinal_ex CONSUMES the context. So the
 * context is copied and the copy finalised, leaving the original able to
 * keep absorbing. BLAKE3 needs none of this -- blake3_hasher_finalize does
 * not modify the hasher -- which is why the two paths differ here and
 * nowhere else.
 */
static int kqvm_native_crypto_hash_finish(kqvm_cpu_t* cpu) {
    size_t d0;
    kqvm_val_t handle_v = kqvm_native_read_stack(cpu, 0, &d0);

    uint8_t digest[KQVM_CRYPTO_MAX_DIGEST];
    uint32_t digest_len = 0;

    pal_mutex_lock(g_kqvm_crypto_mutex);
    kqvm_crypto_hasher_t* h = kqvm_crypto_hasher_get_locked(handle_v.as.i64);
    if (h != NULL) {
        if (h->algo == KQVM_CRYPTO_ALGO_BLAKE3) {
            blake3_hasher_finalize(&h->b3, digest, BLAKE3_OUT_LEN);
            digest_len = BLAKE3_OUT_LEN;
        } else {
            EVP_MD_CTX* copy = EVP_MD_CTX_new();
            unsigned int n = 0;
            if (copy != NULL && EVP_MD_CTX_copy_ex(copy, h->evp) == 1 &&
                EVP_DigestFinal_ex(copy, digest, &n) == 1) {
                digest_len = (uint32_t)n;
            }
            if (copy != NULL) {
                EVP_MD_CTX_free(copy);
            }
        }
    }
    pal_mutex_unlock(g_kqvm_crypto_mutex);

    return kqvm_crypto_write_bytes(cpu, d0, digest, digest_len);
}

/* (owner: Hasher, handle: int64) -> void: registers the Hasher object itself with the collector's
 * finalisers: when the collector frees it, the state is freed. The object, not a
  * token it would hold: an array assigned to a field is a copy, and the registered one died at
 * once. A copy of the Hasher (a message to another actor) is registered by the deep copy and
 * owns the state too (gc.h). An unknown handle registers nothing. */
static int kqvm_native_crypto_hash_bind(kqvm_cpu_t* cpu) {
    size_t d0, d1;
    kqvm_val_t owner_v = kqvm_native_read_stack(cpu, 0, &d0);
    kqvm_val_t handle_v = kqvm_native_read_stack(cpu, d0, &d1);
    (void)d1;
    if (owner_v.as.u64 == 0) {
        return 1;
    }
    pal_mutex_lock(g_kqvm_crypto_mutex);
    int known = kqvm_crypto_hasher_get_locked(handle_v.as.i64) != NULL;
    pal_mutex_unlock(g_kqvm_crypto_mutex);
    if (known) {
        (void)kqvm_gc_final_add(&cpu->mem->gc, owner_v.as.u64, KQVM_GC_FINAL_CRYPTO_HASHER, (uint64_t)handle_v.as.i64);
    }
    return 1;
}


static int kqvm_native_run_crypto(kqvm_cpu_t* cpu, uint32_t native_id) {
    switch (native_id) {
        case 0x0F01u: return kqvm_crypto_one_shot(cpu, KQVM_CRYPTO_ALGO_SHA256);
        case 0x0F02u: return kqvm_crypto_one_shot(cpu, KQVM_CRYPTO_ALGO_SHA512);
        case 0x0F03u: return kqvm_native_crypto_hmac(cpu);
        case 0x0F04u: return kqvm_native_crypto_random_bytes(cpu);
        case 0x0F05u: return kqvm_native_crypto_hash_init(cpu);
        case 0x0F06u: return kqvm_native_crypto_hash_update(cpu);
        case 0x0F07u: return kqvm_native_crypto_hash_finish(cpu);
        case 0x0F08u: return kqvm_crypto_one_shot(cpu, KQVM_CRYPTO_ALGO_SHA3_256);
        case 0x0F09u: return kqvm_crypto_one_shot(cpu, KQVM_CRYPTO_ALGO_BLAKE3);
        case 0x0F0Au: return kqvm_native_crypto_ct_eq(cpu);
        case 0x0F0Bu: return kqvm_native_crypto_sha1(cpu);
        case 0x0F0Cu: return kqvm_native_crypto_random_int(cpu);
        case 0x0F0Du: return kqvm_native_crypto_hash_bind(cpu);
        default: break;
    }
    cpu->fault_opcode = KQVM_OP_CALLN;
    cpu->status = KQVM_STATUS_FAULTED;
    return 0;
}

/* What OpenSSL left on the thread's error queue (a DER read before the PEM one, a failed
 * check) is not left to the next call on this thread: SSL_get_error would read it as a TLS
 * session's own, of any actor that runs here. */
int kqvm_native_dispatch_crypto(kqvm_cpu_t* cpu, uint32_t native_id) {
    int rc = kqvm_native_run_crypto(cpu, native_id);
    ERR_clear_error();
    return rc;
}

#endif /* KQVM_ENABLE_CRYPTO */
