/* Copyright (c) 2026 Koloq contributors
 * SPDX-License-Identifier: MIT OR Apache-2.0 */
/* `crypto.kdf` (4 ids, 0x0F20-0x0F23), `crypto.cipher` (2, 0x0F30-0x0F31)
 * and `crypto.sign` (7, 0x0F40-0x0F46) -- the three crypto modules that sit
 * on top of the core one.
 *
 * All thirteen are OpenSSL 3.x, and all thirteen are stateless: no handle
 * table, no module init/destroy. That is the whole reason they land in one
 * file rather than three -- they share the byte-array marshalling and
 * nothing else, and splitting them would triple the boilerplate without
 * separating anything.
 *
 * ARGON2ID COMES FROM OPENSSL, NOT FROM A VENDORED COPY -- deliberately,
 * although a vendored Argon2 was considered
 * on the grounds that OpenSSL only offers it "via an optional 3.2+ provider,
 * not reliably present across target systems". Measured here: OpenSSL 3.5.0
 * answers EVP_KDF_fetch("ARGON2ID") on this machine, alongside SCRYPT, HKDF
 * and PBKDF2. Using it costs nothing and saves vendoring a second library
 * with its own licence; the price is that a target whose OpenSSL lacks the
 * provider gets the module's own documented failure path (an empty result,
 * which crypto.kq turns into an exception) instead of a working Argon2. If
 * that ever bites, the P-H-C reference implementation drops in beside
 * BLAKE3 -- the fetch already fails cleanly,
 * so nothing else would have to change.
 *
 * Failure handling is the same soft contract as the core module: an empty
 * array for every derivation/encryption/signature failure, and -1 for a
 * verification that could not even be attempted (as opposed to 0, which
 * means the signature was checked and is wrong).
 */

#include "kqvm/native.h"

#if KQVM_ENABLE_CRYPTO

#include <stdlib.h>
#include <string.h>

#include <openssl/err.h>
#include <openssl/core_names.h>
#include <openssl/crypto.h>
#include <openssl/evp.h>
#include <openssl/kdf.h>
#include <openssl/params.h>
#include <openssl/thread.h>

#include "kqvm/cpu.h"
#include "kqvm/memory.h"
#include "kqvm/opcode.h"
#include "kqvm/rtti.h"

#define KQVM_CRYPTO_KEY_SIZE   32u
#define KQVM_CRYPTO_NONCE_SIZE 12u
#define KQVM_CRYPTO_SIG_SIZE   64u
#define KQVM_CRYPTO_TAG_SIZE   16u

/* ---- shared marshalling (same shape as crypto_natives.c) ---------------- */

static int kqvm_cadv_read_bytes(kqvm_cpu_t* cpu, size_t sp_delta, size_t* out_delta,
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

static int kqvm_cadv_write_bytes(kqvm_cpu_t* cpu, size_t delta, const uint8_t* data, uint32_t len) {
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

/* crypto.kdf's `hash` selector: 0 = SHA-256, 1 = SHA-512. Anything else is
 * unsupported and produces the empty failure result. */
static const char* kqvm_cadv_hash_name(int64_t hash_id) {
    if (hash_id == 0) {
        return "SHA256";
    }
    if (hash_id == 1) {
        return "SHA512";
    }
    return NULL;
}

/* ---- crypto.kdf ---------------------------------------------------------
 * One shape for all four: fetch the named EVP_KDF, fill an OSSL_PARAM list,
 * derive into the caller's requested length. `out_len <= 0` is rejected
 * before OpenSSL sees it, by an explicit guard -- an empty
 * result is this module's failure signal, so a legitimately zero-length
 * derivation would be indistinguishable from one.
 */
static uint8_t* kqvm_cadv_kdf_derive(const char* kdf_name, OSSL_PARAM* params, uint32_t out_len) {
    EVP_KDF* kdf = EVP_KDF_fetch(NULL, kdf_name, NULL);
    if (kdf == NULL) {
        return NULL; /* provider absent -- see the Argon2 note at the top */
    }
    EVP_KDF_CTX* ctx = EVP_KDF_CTX_new(kdf);
    EVP_KDF_free(kdf);
    if (ctx == NULL) {
        return NULL;
    }
    uint8_t* out = (uint8_t*)malloc(out_len);
    if (out == NULL) {
        EVP_KDF_CTX_free(ctx);
        return NULL;
    }
    if (EVP_KDF_derive(ctx, out, (size_t)out_len, params) != 1) {
        OPENSSL_cleanse(out, out_len);
        free(out);
        out = NULL;
    }
    EVP_KDF_CTX_free(ctx);
    return out;
}

static int kqvm_native_crypto_kdf_argon2id(kqvm_cpu_t* cpu) {
    size_t d0, d1, d2, d3, d4, d5;
    const uint8_t* pw;
    uint32_t pw_len;
    if (!kqvm_cadv_read_bytes(cpu, 0, &d0, &pw, &pw_len)) { return 0; }
    const uint8_t* salt;
    uint32_t salt_len;
    if (!kqvm_cadv_read_bytes(cpu, d0, &d1, &salt, &salt_len)) { return 0; }
    kqvm_val_t time_v = kqvm_native_read_stack(cpu, d0 + d1, &d2);
    kqvm_val_t mem_v = kqvm_native_read_stack(cpu, d0 + d1 + d2, &d3);
    kqvm_val_t lanes_v = kqvm_native_read_stack(cpu, d0 + d1 + d2 + d3, &d4);
    kqvm_val_t out_v = kqvm_native_read_stack(cpu, d0 + d1 + d2 + d3 + d4, &d5);
    size_t delta = d0 + d1 + d2 + d3 + d4 + d5;

    int64_t time_cost = time_v.as.i64;
    int64_t mem_kib = mem_v.as.i64;
    int64_t lanes = lanes_v.as.i64;
    int64_t out_len = out_v.as.i64;
    /* Explicit guards, so an out-of-range parameter fails the same way on
     * every platform rather than differing by whatever the linked OpenSSL
     * happens to reject. */
    if (out_len <= 0 || time_cost < 1 || mem_kib < 8 || lanes < 1 ||
        out_len > (int64_t)UINT32_MAX) {
        return kqvm_cadv_write_bytes(cpu, delta, NULL, 0);
    }

    /* OpenSSL's Argon2 refuses lanes > 1 unless the library is allowed more
     * than one thread. Asking for as many threads as lanes makes multi-lane
     * parameters work (the derived key does not depend on the thread
     * count) instead of failing. */
    if (lanes > 1) {
        OSSL_set_max_threads(NULL, (uint64_t)lanes);
    }

    uint32_t t_cost = (uint32_t)time_cost;
    uint32_t m_cost = (uint32_t)mem_kib;
    uint32_t lanes_u = (uint32_t)lanes;
    OSSL_PARAM params[6];
    size_t i = 0;
    params[i++] = OSSL_PARAM_construct_octet_string(OSSL_KDF_PARAM_PASSWORD, (void*)(uintptr_t)pw,
                                                     (size_t)pw_len);
    params[i++] = OSSL_PARAM_construct_octet_string(OSSL_KDF_PARAM_SALT, (void*)(uintptr_t)salt,
                                                     (size_t)salt_len);
    params[i++] = OSSL_PARAM_construct_uint32(OSSL_KDF_PARAM_ITER, &t_cost);
    params[i++] = OSSL_PARAM_construct_uint32(OSSL_KDF_PARAM_ARGON2_MEMCOST, &m_cost);
    params[i++] = OSSL_PARAM_construct_uint32(OSSL_KDF_PARAM_ARGON2_LANES, &lanes_u);
    params[i] = OSSL_PARAM_construct_end();

    uint8_t* derived = kqvm_cadv_kdf_derive("ARGON2ID", params, (uint32_t)out_len);
    int rc = kqvm_cadv_write_bytes(cpu, delta, derived, derived ? (uint32_t)out_len : 0);
    if (derived != NULL) {
        OPENSSL_cleanse(derived, (size_t)out_len);
        free(derived);
    }
    return rc;
}

static int kqvm_native_crypto_kdf_pbkdf2(kqvm_cpu_t* cpu) {
    size_t d0, d1, d2, d3, d4;
    kqvm_val_t hash_v = kqvm_native_read_stack(cpu, 0, &d0);
    const uint8_t* pw;
    uint32_t pw_len;
    if (!kqvm_cadv_read_bytes(cpu, d0, &d1, &pw, &pw_len)) { return 0; }
    const uint8_t* salt;
    uint32_t salt_len;
    if (!kqvm_cadv_read_bytes(cpu, d0 + d1, &d2, &salt, &salt_len)) { return 0; }
    kqvm_val_t iter_v = kqvm_native_read_stack(cpu, d0 + d1 + d2, &d3);
    kqvm_val_t out_v = kqvm_native_read_stack(cpu, d0 + d1 + d2 + d3, &d4);
    size_t delta = d0 + d1 + d2 + d3 + d4;

    const char* digest = kqvm_cadv_hash_name(hash_v.as.i64);
    int64_t iterations = iter_v.as.i64;
    int64_t out_len = out_v.as.i64;
    if (digest == NULL || out_len <= 0 || iterations < 1 || out_len > (int64_t)UINT32_MAX) {
        return kqvm_cadv_write_bytes(cpu, delta, NULL, 0);
    }

    uint32_t iter_u = (uint32_t)iterations;
    OSSL_PARAM params[5];
    size_t i = 0;
    params[i++] = OSSL_PARAM_construct_octet_string(OSSL_KDF_PARAM_PASSWORD, (void*)(uintptr_t)pw,
                                                     (size_t)pw_len);
    params[i++] = OSSL_PARAM_construct_octet_string(OSSL_KDF_PARAM_SALT, (void*)(uintptr_t)salt,
                                                     (size_t)salt_len);
    params[i++] = OSSL_PARAM_construct_uint32(OSSL_KDF_PARAM_ITER, &iter_u);
    params[i++] = OSSL_PARAM_construct_utf8_string(OSSL_KDF_PARAM_DIGEST, (char*)(uintptr_t)digest, 0);
    params[i] = OSSL_PARAM_construct_end();

    uint8_t* derived = kqvm_cadv_kdf_derive("PBKDF2", params, (uint32_t)out_len);
    int rc = kqvm_cadv_write_bytes(cpu, delta, derived, derived ? (uint32_t)out_len : 0);
    if (derived != NULL) {
        OPENSSL_cleanse(derived, (size_t)out_len);
        free(derived);
    }
    return rc;
}

static int kqvm_native_crypto_kdf_scrypt(kqvm_cpu_t* cpu) {
    size_t d0, d1, d2, d3, d4, d5;
    const uint8_t* pw;
    uint32_t pw_len;
    if (!kqvm_cadv_read_bytes(cpu, 0, &d0, &pw, &pw_len)) { return 0; }
    const uint8_t* salt;
    uint32_t salt_len;
    if (!kqvm_cadv_read_bytes(cpu, d0, &d1, &salt, &salt_len)) { return 0; }
    kqvm_val_t n_v = kqvm_native_read_stack(cpu, d0 + d1, &d2);
    kqvm_val_t r_v = kqvm_native_read_stack(cpu, d0 + d1 + d2, &d3);
    kqvm_val_t p_v = kqvm_native_read_stack(cpu, d0 + d1 + d2 + d3, &d4);
    kqvm_val_t out_v = kqvm_native_read_stack(cpu, d0 + d1 + d2 + d3 + d4, &d5);
    size_t delta = d0 + d1 + d2 + d3 + d4 + d5;

    int64_t n = n_v.as.i64, r = r_v.as.i64, p = p_v.as.i64, out_len = out_v.as.i64;
    /* `n` must be a power of two greater than 1 -- checked here
     * explicitly rather than left to whatever the KDF rejects. */
    if (out_len <= 0 || n <= 1 || (n & (n - 1)) != 0 || r < 1 || p < 1 ||
        out_len > (int64_t)UINT32_MAX) {
        return kqvm_cadv_write_bytes(cpu, delta, NULL, 0);
    }

    uint64_t n_u = (uint64_t)n;
    uint32_t r_u = (uint32_t)r;
    uint32_t p_u = (uint32_t)p;
    OSSL_PARAM params[6];
    size_t i = 0;
    params[i++] = OSSL_PARAM_construct_octet_string(OSSL_KDF_PARAM_PASSWORD, (void*)(uintptr_t)pw,
                                                     (size_t)pw_len);
    params[i++] = OSSL_PARAM_construct_octet_string(OSSL_KDF_PARAM_SALT, (void*)(uintptr_t)salt,
                                                     (size_t)salt_len);
    params[i++] = OSSL_PARAM_construct_uint64(OSSL_KDF_PARAM_SCRYPT_N, &n_u);
    params[i++] = OSSL_PARAM_construct_uint32(OSSL_KDF_PARAM_SCRYPT_R, &r_u);
    params[i++] = OSSL_PARAM_construct_uint32(OSSL_KDF_PARAM_SCRYPT_P, &p_u);
    params[i] = OSSL_PARAM_construct_end();

    uint8_t* derived = kqvm_cadv_kdf_derive("SCRYPT", params, (uint32_t)out_len);
    int rc = kqvm_cadv_write_bytes(cpu, delta, derived, derived ? (uint32_t)out_len : 0);
    if (derived != NULL) {
        OPENSSL_cleanse(derived, (size_t)out_len);
        free(derived);
    }
    return rc;
}

static int kqvm_native_crypto_kdf_hkdf(kqvm_cpu_t* cpu) {
    size_t d0, d1, d2, d3, d4;
    kqvm_val_t hash_v = kqvm_native_read_stack(cpu, 0, &d0);
    const uint8_t* ikm;
    uint32_t ikm_len;
    if (!kqvm_cadv_read_bytes(cpu, d0, &d1, &ikm, &ikm_len)) { return 0; }
    const uint8_t* salt;
    uint32_t salt_len;
    if (!kqvm_cadv_read_bytes(cpu, d0 + d1, &d2, &salt, &salt_len)) { return 0; }
    const uint8_t* info;
    uint32_t info_len;
    if (!kqvm_cadv_read_bytes(cpu, d0 + d1 + d2, &d3, &info, &info_len)) { return 0; }
    kqvm_val_t out_v = kqvm_native_read_stack(cpu, d0 + d1 + d2 + d3, &d4);
    size_t delta = d0 + d1 + d2 + d3 + d4;

    const char* digest = kqvm_cadv_hash_name(hash_v.as.i64);
    int64_t out_len = out_v.as.i64;
    if (digest == NULL || out_len <= 0 || out_len > (int64_t)UINT32_MAX) {
        return kqvm_cadv_write_bytes(cpu, delta, NULL, 0);
    }

    OSSL_PARAM params[5];
    size_t i = 0;
    params[i++] = OSSL_PARAM_construct_utf8_string(OSSL_KDF_PARAM_DIGEST, (char*)(uintptr_t)digest, 0);
    params[i++] = OSSL_PARAM_construct_octet_string(OSSL_KDF_PARAM_KEY, (void*)(uintptr_t)ikm,
                                                     (size_t)ikm_len);
    params[i++] = OSSL_PARAM_construct_octet_string(OSSL_KDF_PARAM_SALT, (void*)(uintptr_t)salt,
                                                     (size_t)salt_len);
    params[i++] = OSSL_PARAM_construct_octet_string(OSSL_KDF_PARAM_INFO, (void*)(uintptr_t)info,
                                                     (size_t)info_len);
    params[i] = OSSL_PARAM_construct_end();

    uint8_t* derived = kqvm_cadv_kdf_derive("HKDF", params, (uint32_t)out_len);
    int rc = kqvm_cadv_write_bytes(cpu, delta, derived, derived ? (uint32_t)out_len : 0);
    if (derived != NULL) {
        OPENSSL_cleanse(derived, (size_t)out_len);
        free(derived);
    }
    return rc;
}

/* ---- crypto.cipher ------------------------------------------------------
 * AEAD, algo 0 = AES-256-GCM and 1 = ChaCha20-Poly1305, both with a 32-byte
 * key and a 12-byte nonce. Sealed output is ciphertext||tag, which is what
 * the usual AEAD layout (tag appended); opening returns 0x01||plaintext so
 * that a legitimately EMPTY plaintext stays distinguishable from failure.
 */
static const EVP_CIPHER* kqvm_cadv_aead(int64_t algo) {
    if (algo == 0) {
        return EVP_aes_256_gcm();
    }
    if (algo == 1) {
        return EVP_chacha20_poly1305();
    }
    return NULL;
}

static int kqvm_cadv_read_aead_args(kqvm_cpu_t* cpu, kqvm_val_t* out_algo, const uint8_t** key,
                                    uint32_t* key_len, const uint8_t** nonce, uint32_t* nonce_len,
                                    const uint8_t** data, uint32_t* data_len, const uint8_t** aad,
                                    uint32_t* aad_len, size_t* out_delta) {
    size_t d0, d1, d2, d3, d4;
    *out_algo = kqvm_native_read_stack(cpu, 0, &d0);
    if (!kqvm_cadv_read_bytes(cpu, d0, &d1, key, key_len)) { return 0; }
    if (!kqvm_cadv_read_bytes(cpu, d0 + d1, &d2, nonce, nonce_len)) { return 0; }
    if (!kqvm_cadv_read_bytes(cpu, d0 + d1 + d2, &d3, data, data_len)) { return 0; }
    if (!kqvm_cadv_read_bytes(cpu, d0 + d1 + d2 + d3, &d4, aad, aad_len)) { return 0; }
    *out_delta = d0 + d1 + d2 + d3 + d4;
    return 1;
}

static int kqvm_native_crypto_cipher_aead_seal(kqvm_cpu_t* cpu) {
    kqvm_val_t algo_v;
    const uint8_t *key, *nonce, *pt, *aad;
    uint32_t key_len, nonce_len, pt_len, aad_len;
    size_t delta;
    if (!kqvm_cadv_read_aead_args(cpu, &algo_v, &key, &key_len, &nonce, &nonce_len, &pt, &pt_len,
                                  &aad, &aad_len, &delta)) {
        return 0;
    }
    const EVP_CIPHER* cipher = kqvm_cadv_aead(algo_v.as.i64);
    if (cipher == NULL || key_len != KQVM_CRYPTO_KEY_SIZE || nonce_len != KQVM_CRYPTO_NONCE_SIZE) {
        return kqvm_cadv_write_bytes(cpu, delta, NULL, 0);
    }

    uint8_t* out = (uint8_t*)malloc((size_t)pt_len + KQVM_CRYPTO_TAG_SIZE);
    EVP_CIPHER_CTX* ctx = EVP_CIPHER_CTX_new();
    int ok = 0;
    int len = 0;
    if (out != NULL && ctx != NULL &&
        EVP_EncryptInit_ex(ctx, cipher, NULL, key, nonce) == 1) {
        int total = 0;
        ok = 1;
        if (aad_len > 0 && EVP_EncryptUpdate(ctx, NULL, &len, aad, (int)aad_len) != 1) {
            ok = 0;
        }
        if (ok && pt_len > 0) {
            if (EVP_EncryptUpdate(ctx, out, &len, pt, (int)pt_len) != 1) {
                ok = 0;
            } else {
                total = len;
            }
        }
        if (ok && EVP_EncryptFinal_ex(ctx, out + total, &len) == 1) {
            total += len;
            if (EVP_CIPHER_CTX_ctrl(ctx, EVP_CTRL_AEAD_GET_TAG, (int)KQVM_CRYPTO_TAG_SIZE,
                                     out + total) == 1) {
                total += (int)KQVM_CRYPTO_TAG_SIZE;
            } else {
                ok = 0;
            }
        } else {
            ok = 0;
        }
        len = total;
    }
    if (ctx != NULL) {
        EVP_CIPHER_CTX_free(ctx);
    }
    int rc = kqvm_cadv_write_bytes(cpu, delta, ok ? out : NULL, ok ? (uint32_t)len : 0);
    free(out);
    return rc;
}

static int kqvm_native_crypto_cipher_aead_open(kqvm_cpu_t* cpu) {
    kqvm_val_t algo_v;
    const uint8_t *key, *nonce, *ct, *aad;
    uint32_t key_len, nonce_len, ct_len, aad_len;
    size_t delta;
    if (!kqvm_cadv_read_aead_args(cpu, &algo_v, &key, &key_len, &nonce, &nonce_len, &ct, &ct_len,
                                  &aad, &aad_len, &delta)) {
        return 0;
    }
    const EVP_CIPHER* cipher = kqvm_cadv_aead(algo_v.as.i64);
    if (cipher == NULL || key_len != KQVM_CRYPTO_KEY_SIZE || nonce_len != KQVM_CRYPTO_NONCE_SIZE ||
        ct_len < KQVM_CRYPTO_TAG_SIZE) {
        return kqvm_cadv_write_bytes(cpu, delta, NULL, 0);
    }

    uint32_t body_len = ct_len - KQVM_CRYPTO_TAG_SIZE;
    /* One leading status byte, then the plaintext: an authentication
     * failure and a successfully-decrypted EMPTY plaintext would otherwise
     * both be an empty array. */
    uint8_t* out = (uint8_t*)malloc((size_t)body_len + 1u);
    EVP_CIPHER_CTX* ctx = EVP_CIPHER_CTX_new();
    int ok = 0;
    int total = 0;
    if (out != NULL && ctx != NULL &&
        EVP_DecryptInit_ex(ctx, cipher, NULL, key, nonce) == 1) {
        int len = 0;
        ok = 1;
        out[0] = 0x01u;
        if (aad_len > 0 && EVP_DecryptUpdate(ctx, NULL, &len, aad, (int)aad_len) != 1) {
            ok = 0;
        }
        if (ok && body_len > 0) {
            if (EVP_DecryptUpdate(ctx, out + 1, &len, ct, (int)body_len) != 1) {
                ok = 0;
            } else {
                total = len;
            }
        }
        if (ok && EVP_CIPHER_CTX_ctrl(ctx, EVP_CTRL_AEAD_SET_TAG, (int)KQVM_CRYPTO_TAG_SIZE,
                                       (void*)(uintptr_t)(ct + body_len)) != 1) {
            ok = 0;
        }
        /* The tag check happens HERE: a wrong tag makes Final fail, which is
         * the only thing standing between this and returning forged data. */
        if (ok && EVP_DecryptFinal_ex(ctx, out + 1 + total, &len) == 1) {
            total += len;
        } else {
            ok = 0;
        }
    }
    if (ctx != NULL) {
        EVP_CIPHER_CTX_free(ctx);
    }
    int rc = kqvm_cadv_write_bytes(cpu, delta, ok ? out : NULL, ok ? (uint32_t)(total + 1) : 0);
    if (out != NULL) {
        OPENSSL_cleanse(out, (size_t)body_len + 1u);
        free(out);
    }
    return rc;
}

/* ---- crypto.sign --------------------------------------------------------
 * Ed25519 (sign/verify) and X25519 (key agreement), both on raw 32-byte
 * keys -- no DER, no PEM, which is what makes them the two the module
 * exposes directly.
 */
static int kqvm_cadv_raw_keypair(kqvm_cpu_t* cpu, int evp_type, size_t delta) {
    uint8_t priv[KQVM_CRYPTO_KEY_SIZE];
    uint8_t pub[KQVM_CRYPTO_KEY_SIZE];
    size_t priv_len = sizeof(priv);
    size_t pub_len = sizeof(pub);
    EVP_PKEY* key = EVP_PKEY_Q_keygen(NULL, NULL, (evp_type == EVP_PKEY_ED25519) ? "ED25519" : "X25519");
    int ok = key != NULL &&
             EVP_PKEY_get_raw_private_key(key, priv, &priv_len) == 1 &&
             EVP_PKEY_get_raw_public_key(key, pub, &pub_len) == 1 &&
             priv_len == KQVM_CRYPTO_KEY_SIZE && pub_len == KQVM_CRYPTO_KEY_SIZE;
    if (key != NULL) {
        EVP_PKEY_free(key);
    }
    uint8_t joined[KQVM_CRYPTO_KEY_SIZE * 2];
    if (ok) {
        memcpy(joined, priv, KQVM_CRYPTO_KEY_SIZE);
        memcpy(joined + KQVM_CRYPTO_KEY_SIZE, pub, KQVM_CRYPTO_KEY_SIZE);
    }
    int rc = kqvm_cadv_write_bytes(cpu, delta, ok ? joined : NULL, ok ? sizeof(joined) : 0);
    OPENSSL_cleanse(priv, sizeof(priv));
    OPENSSL_cleanse(joined, sizeof(joined));
    return rc;
}

static int kqvm_cadv_raw_pubkey(kqvm_cpu_t* cpu, int evp_type) {
    size_t d0;
    const uint8_t* priv;
    uint32_t priv_len;
    if (!kqvm_cadv_read_bytes(cpu, 0, &d0, &priv, &priv_len)) { return 0; }
    if (priv_len != KQVM_CRYPTO_KEY_SIZE) {
        return kqvm_cadv_write_bytes(cpu, d0, NULL, 0);
    }
    EVP_PKEY* key = EVP_PKEY_new_raw_private_key(evp_type, NULL, priv, priv_len);
    uint8_t pub[KQVM_CRYPTO_KEY_SIZE];
    size_t pub_len = sizeof(pub);
    int ok = key != NULL && EVP_PKEY_get_raw_public_key(key, pub, &pub_len) == 1 &&
             pub_len == KQVM_CRYPTO_KEY_SIZE;
    if (key != NULL) {
        EVP_PKEY_free(key);
    }
    return kqvm_cadv_write_bytes(cpu, d0, ok ? pub : NULL, ok ? KQVM_CRYPTO_KEY_SIZE : 0);
}

static int kqvm_native_crypto_sign_ed25519_sign(kqvm_cpu_t* cpu) {
    size_t d0, d1;
    const uint8_t* priv;
    uint32_t priv_len;
    if (!kqvm_cadv_read_bytes(cpu, 0, &d0, &priv, &priv_len)) { return 0; }
    const uint8_t* msg;
    uint32_t msg_len;
    if (!kqvm_cadv_read_bytes(cpu, d0, &d1, &msg, &msg_len)) { return 0; }
    size_t delta = d0 + d1;
    if (priv_len != KQVM_CRYPTO_KEY_SIZE) {
        return kqvm_cadv_write_bytes(cpu, delta, NULL, 0);
    }

    EVP_PKEY* key = EVP_PKEY_new_raw_private_key(EVP_PKEY_ED25519, NULL, priv, priv_len);
    EVP_MD_CTX* ctx = EVP_MD_CTX_new();
    uint8_t sig[KQVM_CRYPTO_SIG_SIZE];
    size_t sig_len = sizeof(sig);
    /* Ed25519 is a ONE-SHOT signature in OpenSSL: EVP_DigestSign, never the
     * Update/Final pair -- the algorithm hashes the whole message itself. */
    int ok = key != NULL && ctx != NULL &&
             EVP_DigestSignInit(ctx, NULL, NULL, NULL, key) == 1 &&
             EVP_DigestSign(ctx, sig, &sig_len, msg, (size_t)msg_len) == 1 &&
             sig_len == KQVM_CRYPTO_SIG_SIZE;
    if (ctx != NULL) { EVP_MD_CTX_free(ctx); }
    if (key != NULL) { EVP_PKEY_free(key); }
    return kqvm_cadv_write_bytes(cpu, delta, ok ? sig : NULL, ok ? KQVM_CRYPTO_SIG_SIZE : 0);
}

static int kqvm_native_crypto_sign_ed25519_verify(kqvm_cpu_t* cpu) {
    size_t d0, d1, d2;
    const uint8_t* pub;
    uint32_t pub_len;
    if (!kqvm_cadv_read_bytes(cpu, 0, &d0, &pub, &pub_len)) { return 0; }
    const uint8_t* msg;
    uint32_t msg_len;
    if (!kqvm_cadv_read_bytes(cpu, d0, &d1, &msg, &msg_len)) { return 0; }
    const uint8_t* sig;
    uint32_t sig_len;
    if (!kqvm_cadv_read_bytes(cpu, d0 + d1, &d2, &sig, &sig_len)) { return 0; }
    size_t delta = d0 + d1 + d2;

    /* Three outcomes, not two: 1 verified, 0 checked-and-wrong, -1 could not
     * be checked at all (a key or signature of the wrong size). Collapsing
     * -1 into 0 would report a malformed key as a forged signature. */
    if (pub_len != KQVM_CRYPTO_KEY_SIZE || sig_len != KQVM_CRYPTO_SIG_SIZE) {
        kqvm_native_write_stack(cpu, delta, kqvm_val_i64(KQVM_TYPE_INT32, -1));
        return 1;
    }
    EVP_PKEY* key = EVP_PKEY_new_raw_public_key(EVP_PKEY_ED25519, NULL, pub, pub_len);
    EVP_MD_CTX* ctx = EVP_MD_CTX_new();
    int32_t result = -1;
    if (key != NULL && ctx != NULL && EVP_DigestVerifyInit(ctx, NULL, NULL, NULL, key) == 1) {
        result = (EVP_DigestVerify(ctx, sig, (size_t)sig_len, msg, (size_t)msg_len) == 1) ? 1 : 0;
    }
    if (ctx != NULL) { EVP_MD_CTX_free(ctx); }
    if (key != NULL) { EVP_PKEY_free(key); }
    kqvm_native_write_stack(cpu, delta, kqvm_val_i64(KQVM_TYPE_INT32, result));
    return 1;
}

static int kqvm_native_crypto_sign_x25519_exchange(kqvm_cpu_t* cpu) {
    size_t d0, d1;
    const uint8_t* priv;
    uint32_t priv_len;
    if (!kqvm_cadv_read_bytes(cpu, 0, &d0, &priv, &priv_len)) { return 0; }
    const uint8_t* peer;
    uint32_t peer_len;
    if (!kqvm_cadv_read_bytes(cpu, d0, &d1, &peer, &peer_len)) { return 0; }
    size_t delta = d0 + d1;
    if (priv_len != KQVM_CRYPTO_KEY_SIZE || peer_len != KQVM_CRYPTO_KEY_SIZE) {
        return kqvm_cadv_write_bytes(cpu, delta, NULL, 0);
    }

    EVP_PKEY* mine = EVP_PKEY_new_raw_private_key(EVP_PKEY_X25519, NULL, priv, priv_len);
    EVP_PKEY* theirs = EVP_PKEY_new_raw_public_key(EVP_PKEY_X25519, NULL, peer, peer_len);
    EVP_PKEY_CTX* ctx = (mine != NULL) ? EVP_PKEY_CTX_new(mine, NULL) : NULL;
    uint8_t shared[KQVM_CRYPTO_KEY_SIZE];
    size_t shared_len = sizeof(shared);
    int ok = ctx != NULL && theirs != NULL &&
             EVP_PKEY_derive_init(ctx) == 1 &&
             EVP_PKEY_derive_set_peer(ctx, theirs) == 1 &&
             EVP_PKEY_derive(ctx, shared, &shared_len) == 1 &&
             shared_len == KQVM_CRYPTO_KEY_SIZE;
    if (ctx != NULL) { EVP_PKEY_CTX_free(ctx); }
    if (theirs != NULL) { EVP_PKEY_free(theirs); }
    if (mine != NULL) { EVP_PKEY_free(mine); }
    int rc = kqvm_cadv_write_bytes(cpu, delta, ok ? shared : NULL, ok ? KQVM_CRYPTO_KEY_SIZE : 0);
    OPENSSL_cleanse(shared, sizeof(shared));
    return rc;
}

static int kqvm_native_run_crypto_adv(kqvm_cpu_t* cpu, uint32_t native_id) {
    switch (native_id) {
        case 0x0F20u: return kqvm_native_crypto_kdf_argon2id(cpu);
        case 0x0F21u: return kqvm_native_crypto_kdf_pbkdf2(cpu);
        case 0x0F22u: return kqvm_native_crypto_kdf_scrypt(cpu);
        case 0x0F23u: return kqvm_native_crypto_kdf_hkdf(cpu);
        case 0x0F30u: return kqvm_native_crypto_cipher_aead_seal(cpu);
        case 0x0F31u: return kqvm_native_crypto_cipher_aead_open(cpu);
        case 0x0F40u: return kqvm_cadv_raw_keypair(cpu, EVP_PKEY_ED25519, 0);
        case 0x0F41u: return kqvm_cadv_raw_pubkey(cpu, EVP_PKEY_ED25519);
        case 0x0F42u: return kqvm_native_crypto_sign_ed25519_sign(cpu);
        case 0x0F43u: return kqvm_native_crypto_sign_ed25519_verify(cpu);
        case 0x0F44u: return kqvm_cadv_raw_keypair(cpu, EVP_PKEY_X25519, 0);
        case 0x0F45u: return kqvm_cadv_raw_pubkey(cpu, EVP_PKEY_X25519);
        case 0x0F46u: return kqvm_native_crypto_sign_x25519_exchange(cpu);
        default: break;
    }
    cpu->fault_opcode = KQVM_OP_CALLN;
    cpu->status = KQVM_STATUS_FAULTED;
    return 0;
}

/* What OpenSSL left on the thread's error queue (a DER read before the PEM one, a failed
 * check) is not left to the next call on this thread: SSL_get_error would read it as a TLS
 * session's own, of any actor that runs here. */
int kqvm_native_dispatch_crypto_adv(kqvm_cpu_t* cpu, uint32_t native_id) {
    int rc = kqvm_native_run_crypto_adv(cpu, native_id);
    ERR_clear_error();
    return rc;
}

#endif /* KQVM_ENABLE_CRYPTO */
