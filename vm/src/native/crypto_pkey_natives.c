/* Copyright (c) 2026 Koloq contributors
 * SPDX-License-Identifier: MIT OR Apache-2.0 */
/* `crypto.pkey` (9 ids, 0x0F50-0x0F58) and `crypto.x509` (4, 0x0F60-0x0F63)
 * -- asymmetric keys carried as DER, and certificate introspection.
 * OpenSSL throughout, stateless like crypto.kdf, crypto.cipher and
 * crypto.sign.
 *
 * DER IS THE INTERCHANGE FORMAT, and that is the whole shape of this module:
 * a private key is PKCS#8 DER, a public key is SPKI DER, an ECDSA signature
 * is DER-encoded (r,s), and a certificate is accepted as either DER or PEM.
 * Nothing here invents an encoding -- every one of those is a standard
 * one, so a key written here loads in any other tool that speaks it,
 * and the reverse.
 *
 * The X.509 parse result is the delicate one: a fixed list of `key=value`
 * lines joined by newlines, and every field has a fixed
 * spelling, exactly, or a conformance program's `.ref` disagrees on text that
 * is nobody's idea of a specification. The three that are easy to get
 * subtly wrong are called out at the function itself: RFC 4514 name order,
 * a serial printed as lowercase hex WITHOUT leading zeros, and timestamps in
 * ISO-8601 with a +00:00 offset rather than OpenSSL's own spelling.
 *
 * Failure handling is the same soft contract as the rest of crypto: an empty
 * array or string for anything that could not be produced, and -1 (not 0)
 * for a verification that could not even be attempted.
 */

#include "kqvm/native.h"

#if KQVM_ENABLE_CRYPTO

#include <stdlib.h>
#include <string.h>
#include <time.h>
#if defined(_WIN32)
#define strtok_r strtok_s
#define strdup _strdup
#define timegm _mkgmtime
#endif


#include <openssl/bn.h>
#include <openssl/crypto.h>
#include <openssl/ec.h>
#include <openssl/err.h>
#include <openssl/evp.h>
#include <openssl/pem.h>
#include <openssl/rand.h>
#include <openssl/rsa.h>
#include <openssl/x509.h>
#include <openssl/x509v3.h>

#include "kqvm/cpu.h"
#include "kqvm/memory.h"
#include "kqvm/opcode.h"
#include "kqvm/pal.h"
#include "kqvm/rtti.h"

/* ---- shared marshalling ------------------------------------------------- */

static int kqvm_pk_read_bytes(kqvm_cpu_t* cpu, size_t sp_delta, size_t* out_delta,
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

static int kqvm_pk_write_bytes(kqvm_cpu_t* cpu, size_t delta, const uint8_t* data, uint32_t len) {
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

/* `crypto.pkey.PkeyHash` -- 0 = SHA-256, 1 = SHA-384, 2 = SHA-512.
 *
 * NOT the same selector as `crypto.kdf`'s, which has only two values and
 * puts SHA-512 at 1. Two modules, two enums, the same parameter name: the
 * first draft of this file reused the KDF mapping and every SHA-512
 * signature silently became "unsupported hash" -- which the wrapper reports
 * as a verification that could not be attempted, so a legitimate signature
 * looked like a broken key. The three curves each have their conventional
 * partner digest (P-256/SHA-256, P-384/SHA-384, P-521/SHA-512), which is
 * why this enum has a middle value the KDF one does not need.
 */
static const EVP_MD* kqvm_pk_md(int64_t hash_id) {
    if (hash_id == 0) { return EVP_sha256(); }
    if (hash_id == 1) { return EVP_sha384(); }
    if (hash_id == 2) { return EVP_sha512(); }
    return NULL;
}

/* ---- key loading --------------------------------------------------------
 * A private key arrives as PKCS#8 DER and a public key as SPKI DER, both
 * the standard encodings, the ones this module writes.
 */
static EVP_PKEY* kqvm_pk_load_private(const uint8_t* der, uint32_t len) {
    if (der == NULL || len == 0) {
        return NULL;
    }
    const uint8_t* p = der;
    PKCS8_PRIV_KEY_INFO* p8 = d2i_PKCS8_PRIV_KEY_INFO(NULL, &p, (long)len);
    if (p8 == NULL) {
        return NULL;
    }
    EVP_PKEY* key = EVP_PKCS82PKEY(p8);
    PKCS8_PRIV_KEY_INFO_free(p8);
    return key;
}

static EVP_PKEY* kqvm_pk_load_public(const uint8_t* der, uint32_t len) {
    if (der == NULL || len == 0) {
        return NULL;
    }
    const uint8_t* p = der;
    return d2i_PUBKEY(NULL, &p, (long)len);
}

/* Writes `key`'s private half as PKCS#8 DER into a malloc'd buffer. */
static uint8_t* kqvm_pk_private_der(EVP_PKEY* key, uint32_t* out_len) {
    PKCS8_PRIV_KEY_INFO* p8 = EVP_PKEY2PKCS8(key);
    if (p8 == NULL) {
        return NULL;
    }
    uint8_t* der = NULL;
    int len = i2d_PKCS8_PRIV_KEY_INFO(p8, &der);
    PKCS8_PRIV_KEY_INFO_free(p8);
    if (len <= 0) {
        return NULL;
    }
    *out_len = (uint32_t)len;
    return der;
}

static uint8_t* kqvm_pk_public_der(EVP_PKEY* key, uint32_t* out_len) {
    uint8_t* der = NULL;
    int len = i2d_PUBKEY(key, &der);
    if (len <= 0) {
        return NULL;
    }
    *out_len = (uint32_t)len;
    return der;
}

/* ---- key generation ----------------------------------------------------- */

static int kqvm_native_pkey_rsa_generate(kqvm_cpu_t* cpu) {
    size_t d0;
    kqvm_val_t bits_v = kqvm_native_read_stack(cpu, 0, &d0);
    int64_t bits = bits_v.as.i64;
    /* The reference accepts exactly these three sizes; anything else is an
     * empty result rather than whatever OpenSSL would tolerate. */
    if (bits != 2048 && bits != 3072 && bits != 4096) {
        return kqvm_pk_write_bytes(cpu, d0, NULL, 0);
    }
    EVP_PKEY* key = EVP_PKEY_Q_keygen(NULL, NULL, "RSA", (size_t)bits);
    uint32_t len = 0;
    uint8_t* der = (key != NULL) ? kqvm_pk_private_der(key, &len) : NULL;
    if (key != NULL) { EVP_PKEY_free(key); }
    int rc = kqvm_pk_write_bytes(cpu, d0, der, der ? len : 0);
    OPENSSL_free(der);
    return rc;
}

static int kqvm_native_pkey_ec_generate(kqvm_cpu_t* cpu) {
    size_t d0;
    kqvm_val_t curve_v = kqvm_native_read_stack(cpu, 0, &d0);
    const char* group;
    switch (curve_v.as.i64) {
        case 0: group = "P-256"; break;
        case 1: group = "P-384"; break;
        case 2: group = "P-521"; break;
        default:
            return kqvm_pk_write_bytes(cpu, d0, NULL, 0);
    }
    EVP_PKEY* key = EVP_PKEY_Q_keygen(NULL, NULL, "EC", group);
    uint32_t len = 0;
    uint8_t* der = (key != NULL) ? kqvm_pk_private_der(key, &len) : NULL;
    if (key != NULL) { EVP_PKEY_free(key); }
    int rc = kqvm_pk_write_bytes(cpu, d0, der, der ? len : 0);
    OPENSSL_free(der);
    return rc;
}

static int kqvm_native_pkey_public_from_private(kqvm_cpu_t* cpu) {
    size_t d0;
    const uint8_t* priv;
    uint32_t priv_len;
    if (!kqvm_pk_read_bytes(cpu, 0, &d0, &priv, &priv_len)) { return 0; }
    EVP_PKEY* key = kqvm_pk_load_private(priv, priv_len);
    uint32_t len = 0;
    uint8_t* der = (key != NULL) ? kqvm_pk_public_der(key, &len) : NULL;
    if (key != NULL) { EVP_PKEY_free(key); }
    int rc = kqvm_pk_write_bytes(cpu, d0, der, der ? len : 0);
    OPENSSL_free(der);
    return rc;
}

/* inspect(der) -> 4 bytes: [algo][bits, 24-bit big-endian]. Accepts a
 * private OR a public key, private first, then public
 * -- the caller does not have to say which it holds. */
static int kqvm_native_pkey_inspect(kqvm_cpu_t* cpu) {
    size_t d0;
    const uint8_t* der;
    uint32_t der_len;
    if (!kqvm_pk_read_bytes(cpu, 0, &d0, &der, &der_len)) { return 0; }

    EVP_PKEY* key = kqvm_pk_load_private(der, der_len);
    if (key == NULL) {
        key = kqvm_pk_load_public(der, der_len);
    }
    uint8_t out[4];
    int ok = 0;
    if (key != NULL) {
        int base = EVP_PKEY_base_id(key);
        int bits = EVP_PKEY_get_bits(key);
        if (base == EVP_PKEY_RSA || base == EVP_PKEY_RSA_PSS) {
            out[0] = 0;
            ok = 1;
        } else if (base == EVP_PKEY_EC) {
            out[0] = 1;
            ok = 1;
        }
        if (ok) {
            out[1] = (uint8_t)((bits >> 16) & 0xFF);
            out[2] = (uint8_t)((bits >> 8) & 0xFF);
            out[3] = (uint8_t)(bits & 0xFF);
        }
        EVP_PKEY_free(key);
    }
    return kqvm_pk_write_bytes(cpu, d0, ok ? out : NULL, ok ? 4u : 0u);
}

/* ---- RSA / EC signatures ------------------------------------------------
 * One signing path for both: EVP_DigestSign over the whole message. RSA
 * additionally picks a padding -- scheme 1 is PSS with a salt the length of
 * the digest, anything else is PKCS#1 v1.5, so the default
 * is the most widely accepted padding.
 */
static int kqvm_pk_sign(kqvm_cpu_t* cpu, int want_base, int64_t hash_id, int64_t scheme,
                        const uint8_t* priv, uint32_t priv_len, const uint8_t* msg,
                        uint32_t msg_len, size_t delta) {
    const EVP_MD* md = kqvm_pk_md(hash_id);
    EVP_PKEY* key = (md != NULL) ? kqvm_pk_load_private(priv, priv_len) : NULL;
    if (key == NULL) {
        return kqvm_pk_write_bytes(cpu, delta, NULL, 0);
    }
    int base = EVP_PKEY_base_id(key);
    if (base != want_base) {
        /* Signing an EC key with the RSA entry point (or the reverse) is a
         * caller mistake, answered empty (the failure signal) rather than
         * silently doing the other algorithm. */
        EVP_PKEY_free(key);
        return kqvm_pk_write_bytes(cpu, delta, NULL, 0);
    }

    EVP_MD_CTX* ctx = EVP_MD_CTX_new();
    EVP_PKEY_CTX* pctx = NULL;
    uint8_t* sig = NULL;
    size_t sig_len = 0;
    int ok = ctx != NULL && EVP_DigestSignInit(ctx, &pctx, md, NULL, key) == 1;
    if (ok && want_base == EVP_PKEY_RSA && scheme == 1) {
        ok = EVP_PKEY_CTX_set_rsa_padding(pctx, RSA_PKCS1_PSS_PADDING) == 1 &&
             EVP_PKEY_CTX_set_rsa_pss_saltlen(pctx, RSA_PSS_SALTLEN_DIGEST) == 1;
    }
    if (ok) {
        ok = EVP_DigestSign(ctx, NULL, &sig_len, msg, (size_t)msg_len) == 1;
    }
    if (ok) {
        sig = (uint8_t*)malloc(sig_len);
        ok = sig != NULL && EVP_DigestSign(ctx, sig, &sig_len, msg, (size_t)msg_len) == 1;
    }
    if (ctx != NULL) { EVP_MD_CTX_free(ctx); }
    EVP_PKEY_free(key);
    int rc = kqvm_pk_write_bytes(cpu, delta, ok ? sig : NULL, ok ? (uint32_t)sig_len : 0);
    free(sig);
    return rc;
}

static int kqvm_pk_verify(kqvm_cpu_t* cpu, int want_base, int64_t hash_id, int64_t scheme,
                          const uint8_t* pub, uint32_t pub_len, const uint8_t* msg,
                          uint32_t msg_len, const uint8_t* sig, uint32_t sig_len, size_t delta) {
    const EVP_MD* md = kqvm_pk_md(hash_id);
    EVP_PKEY* key = (md != NULL) ? kqvm_pk_load_public(pub, pub_len) : NULL;
    int32_t result = -1; /* could not be checked at all */
    if (key != NULL && EVP_PKEY_base_id(key) == want_base) {
        EVP_MD_CTX* ctx = EVP_MD_CTX_new();
        EVP_PKEY_CTX* pctx = NULL;
        int ready = ctx != NULL && EVP_DigestVerifyInit(ctx, &pctx, md, NULL, key) == 1;
        if (ready && want_base == EVP_PKEY_RSA && scheme == 1) {
            ready = EVP_PKEY_CTX_set_rsa_padding(pctx, RSA_PKCS1_PSS_PADDING) == 1 &&
                    EVP_PKEY_CTX_set_rsa_pss_saltlen(pctx, RSA_PSS_SALTLEN_DIGEST) == 1;
        }
        if (ready) {
            result = (EVP_DigestVerify(ctx, sig, (size_t)sig_len, msg, (size_t)msg_len) == 1) ? 1 : 0;
        }
        if (ctx != NULL) { EVP_MD_CTX_free(ctx); }
    }
    if (key != NULL) { EVP_PKEY_free(key); }
    kqvm_native_write_stack(cpu, delta, kqvm_val_i64(KQVM_TYPE_INT32, result));
    return 1;
}

static int kqvm_native_pkey_rsa_sign(kqvm_cpu_t* cpu) {
    size_t d0, d1, d2, d3;
    const uint8_t* priv;
    uint32_t priv_len;
    if (!kqvm_pk_read_bytes(cpu, 0, &d0, &priv, &priv_len)) { return 0; }
    const uint8_t* msg;
    uint32_t msg_len;
    if (!kqvm_pk_read_bytes(cpu, d0, &d1, &msg, &msg_len)) { return 0; }
    kqvm_val_t hash_v = kqvm_native_read_stack(cpu, d0 + d1, &d2);
    kqvm_val_t scheme_v = kqvm_native_read_stack(cpu, d0 + d1 + d2, &d3);
    return kqvm_pk_sign(cpu, EVP_PKEY_RSA, hash_v.as.i64, scheme_v.as.i64, priv, priv_len, msg,
                        msg_len, d0 + d1 + d2 + d3);
}

static int kqvm_native_pkey_rsa_verify(kqvm_cpu_t* cpu) {
    size_t d0, d1, d2, d3, d4;
    const uint8_t* pub;
    uint32_t pub_len;
    if (!kqvm_pk_read_bytes(cpu, 0, &d0, &pub, &pub_len)) { return 0; }
    const uint8_t* msg;
    uint32_t msg_len;
    if (!kqvm_pk_read_bytes(cpu, d0, &d1, &msg, &msg_len)) { return 0; }
    const uint8_t* sig;
    uint32_t sig_len;
    if (!kqvm_pk_read_bytes(cpu, d0 + d1, &d2, &sig, &sig_len)) { return 0; }
    kqvm_val_t hash_v = kqvm_native_read_stack(cpu, d0 + d1 + d2, &d3);
    kqvm_val_t scheme_v = kqvm_native_read_stack(cpu, d0 + d1 + d2 + d3, &d4);
    return kqvm_pk_verify(cpu, EVP_PKEY_RSA, hash_v.as.i64, scheme_v.as.i64, pub, pub_len, msg,
                          msg_len, sig, sig_len, d0 + d1 + d2 + d3 + d4);
}

static int kqvm_native_pkey_ec_sign(kqvm_cpu_t* cpu) {
    size_t d0, d1, d2;
    const uint8_t* priv;
    uint32_t priv_len;
    if (!kqvm_pk_read_bytes(cpu, 0, &d0, &priv, &priv_len)) { return 0; }
    const uint8_t* msg;
    uint32_t msg_len;
    if (!kqvm_pk_read_bytes(cpu, d0, &d1, &msg, &msg_len)) { return 0; }
    kqvm_val_t hash_v = kqvm_native_read_stack(cpu, d0 + d1, &d2);
    return kqvm_pk_sign(cpu, EVP_PKEY_EC, hash_v.as.i64, 0, priv, priv_len, msg, msg_len,
                        d0 + d1 + d2);
}

static int kqvm_native_pkey_ec_verify(kqvm_cpu_t* cpu) {
    size_t d0, d1, d2, d3;
    const uint8_t* pub;
    uint32_t pub_len;
    if (!kqvm_pk_read_bytes(cpu, 0, &d0, &pub, &pub_len)) { return 0; }
    const uint8_t* msg;
    uint32_t msg_len;
    if (!kqvm_pk_read_bytes(cpu, d0, &d1, &msg, &msg_len)) { return 0; }
    const uint8_t* sig;
    uint32_t sig_len;
    if (!kqvm_pk_read_bytes(cpu, d0 + d1, &d2, &sig, &sig_len)) { return 0; }
    kqvm_val_t hash_v = kqvm_native_read_stack(cpu, d0 + d1 + d2, &d3);
    return kqvm_pk_verify(cpu, EVP_PKEY_EC, hash_v.as.i64, 0, pub, pub_len, msg, msg_len, sig,
                          sig_len, d0 + d1 + d2 + d3);
}

static int kqvm_native_pkey_ecdh(kqvm_cpu_t* cpu) {
    size_t d0, d1;
    const uint8_t* priv;
    uint32_t priv_len;
    if (!kqvm_pk_read_bytes(cpu, 0, &d0, &priv, &priv_len)) { return 0; }
    const uint8_t* peer;
    uint32_t peer_len;
    if (!kqvm_pk_read_bytes(cpu, d0, &d1, &peer, &peer_len)) { return 0; }
    size_t delta = d0 + d1;

    EVP_PKEY* mine = kqvm_pk_load_private(priv, priv_len);
    EVP_PKEY* theirs = kqvm_pk_load_public(peer, peer_len);
    uint8_t* secret = NULL;
    size_t secret_len = 0;
    int ok = 0;
    if (mine != NULL && theirs != NULL && EVP_PKEY_base_id(mine) == EVP_PKEY_EC &&
        EVP_PKEY_base_id(theirs) == EVP_PKEY_EC) {
        EVP_PKEY_CTX* ctx = EVP_PKEY_CTX_new(mine, NULL);
        /* A curve mismatch fails at derive_set_peer, which is exactly where
         * it should: the two keys are individually valid. */
        ok = ctx != NULL && EVP_PKEY_derive_init(ctx) == 1 &&
             EVP_PKEY_derive_set_peer(ctx, theirs) == 1 &&
             EVP_PKEY_derive(ctx, NULL, &secret_len) == 1;
        if (ok) {
            secret = (uint8_t*)malloc(secret_len);
            ok = secret != NULL && EVP_PKEY_derive(ctx, secret, &secret_len) == 1;
        }
        if (ctx != NULL) { EVP_PKEY_CTX_free(ctx); }
    }
    if (mine != NULL) { EVP_PKEY_free(mine); }
    if (theirs != NULL) { EVP_PKEY_free(theirs); }
    int rc = kqvm_pk_write_bytes(cpu, delta, ok ? secret : NULL, ok ? (uint32_t)secret_len : 0);
    if (secret != NULL) {
        OPENSSL_cleanse(secret, secret_len);
        free(secret);
    }
    return rc;
}

/* ---- X.509 --------------------------------------------------------------
 * DER first, PEM second -- trying both is the reason a
 * caller never has to say which it holds.
 */
static X509* kqvm_pk_load_cert(const uint8_t* raw, uint32_t len) {
    if (raw == NULL || len == 0) {
        return NULL;
    }
    const uint8_t* p = raw;
    X509* cert = d2i_X509(NULL, &p, (long)len);
    if (cert != NULL) {
        return cert;
    }
    BIO* bio = BIO_new_mem_buf(raw, (int)len);
    if (bio == NULL) {
        return NULL;
    }
    cert = PEM_read_bio_X509(bio, NULL, NULL, NULL);
    BIO_free(bio);
    return cert;
}

/* Appends `text` to a bounded buffer, tracking overflow rather than
 * truncating silently mid-field. */
typedef struct {
    char* data;
    size_t len;
    size_t cap;
    int overflow;
} kqvm_pk_buf_t;

static void kqvm_pk_append(kqvm_pk_buf_t* b, const char* text, size_t n) {
    if (b->overflow || n == 0) {
        return;
    }
    if (b->len + n + 1 > b->cap) {
        b->overflow = 1;
        return;
    }
    memcpy(b->data + b->len, text, n);
    b->len += n;
    b->data[b->len] = '\0';
}

static void kqvm_pk_append_str(kqvm_pk_buf_t* b, const char* text) {
    kqvm_pk_append(b, text, strlen(text));
}

/* A name in RFC 4514 form. OpenSSL's XN_FLAG_RFC2253 is the same grammar and
 * the same REVERSED RDN order RFC 4514 prescribes (most specific first);
 * without the reversal every subject line would read backwards. */
static void kqvm_pk_name_rfc4514(const X509_NAME* name, kqvm_pk_buf_t* out) {
    BIO* bio = BIO_new(BIO_s_mem());
    if (bio == NULL) {
        return;
    }
    X509_NAME_print_ex(bio, name, 0, XN_FLAG_RFC2253);
    char* data = NULL;
    long n = BIO_get_mem_data(bio, &data);
    if (n > 0) {
        kqvm_pk_append(out, data, (size_t)n);
    }
    BIO_free(bio);
}

static void kqvm_pk_common_name(const X509_NAME* name, kqvm_pk_buf_t* out) {
    int idx = X509_NAME_get_index_by_NID(name, NID_commonName, -1);
    if (idx < 0) {
        return;
    }
    /* const: OpenSSL 4 returns these read-only (an error under -Werror otherwise); 3.x accepts it. */
    const X509_NAME_ENTRY* entry = X509_NAME_get_entry(name, idx);
    const ASN1_STRING* value = (entry != NULL) ? X509_NAME_ENTRY_get_data(entry) : NULL;
    if (value == NULL) {
        return;
    }
    unsigned char* utf8 = NULL;
    int n = ASN1_STRING_to_UTF8(&utf8, value);
    if (n > 0) {
        kqvm_pk_append(out, (const char*)utf8, (size_t)n);
    }
    OPENSSL_free(utf8);
}

/* ISO-8601 with an explicit +00:00 offset: "2024-01-31T12:00:00+00:00",
 * seconds always present, no fraction. OpenSSL's own ASN1_TIME_print
 * spelling ("Jan 31 12:00:00 2024 GMT") is not used. */
static void kqvm_pk_time_iso(const ASN1_TIME* t, kqvm_pk_buf_t* out) {
    struct tm tm;
    memset(&tm, 0, sizeof(tm));
    if (t == NULL || ASN1_TIME_to_tm(t, &tm) != 1) {
        return;
    }
    char text[64];
    snprintf(text, sizeof(text), "%04d-%02d-%02dT%02d:%02d:%02d+00:00", tm.tm_year + 1900,
             tm.tm_mon + 1, tm.tm_mday, tm.tm_hour, tm.tm_min, tm.tm_sec);
    kqvm_pk_append_str(out, text);
}

/* Lowercase hex, no leading zeros ("0" for zero). BN_bn2hex
 * gives uppercase and pads to an even digit count, so both have to be
 * undone or every serial differs in the first character. */
static void kqvm_pk_serial_hex(X509* cert, kqvm_pk_buf_t* out) {
    ASN1_INTEGER* serial = X509_get_serialNumber(cert);
    BIGNUM* bn = (serial != NULL) ? ASN1_INTEGER_to_BN(serial, NULL) : NULL;
    char* hex = (bn != NULL) ? BN_bn2hex(bn) : NULL;
    if (hex != NULL) {
        const char* p = hex;
        while (p[0] == '0' && p[1] != '\0') {
            p++;
        }
        char lowered[256];
        size_t n = strlen(p);
        if (n < sizeof(lowered)) {
            for (size_t i = 0; i < n; i++) {
                char c = p[i];
                lowered[i] = (c >= 'A' && c <= 'F') ? (char)(c - 'A' + 'a') : c;
            }
            kqvm_pk_append(out, lowered, n);
        }
    }
    OPENSSL_free(hex);
    if (bn != NULL) { BN_free(bn); }
}

/* Alternative names as `san` reads them, space-separated: `dns:a ip:10.0.0.1`. */
static void kqvm_pk_names(const GENERAL_NAMES* names, kqvm_pk_buf_t* out) {
    int written = 0;
    for (int i = 0; i < sk_GENERAL_NAME_num(names); i++) {
        const GENERAL_NAME* gn = sk_GENERAL_NAME_value(names, i);
        char entry[512];
        entry[0] = '\0';
        if (gn->type == GEN_DNS || gn->type == GEN_EMAIL || gn->type == GEN_URI) {
            const char* prefix = (gn->type == GEN_DNS)     ? "dns:"
                                 : (gn->type == GEN_EMAIL) ? "email:"
                                                           : "uri:";
            unsigned char* utf8 = NULL;
            int n = ASN1_STRING_to_UTF8(&utf8, gn->d.ia5);
            if (n > 0 && (size_t)n + strlen(prefix) < sizeof(entry)) {
                snprintf(entry, sizeof(entry), "%s%.*s", prefix, n, (const char*)utf8);
            }
            OPENSSL_free(utf8);
        } else if (gn->type == GEN_IPADD) {
            const unsigned char* ip = ASN1_STRING_get0_data(gn->d.iPAddress);
#if OPENSSL_VERSION_PREREQ(4, 1)
            int n = (int)ASN1_STRING_get_length(gn->d.iPAddress);   /* 4 or 16 bytes */
#else
            int n = ASN1_STRING_length(gn->d.iPAddress);   /* deprecated in 4.1 */
#endif
            if (n == 4) {
                snprintf(entry, sizeof(entry), "ip:%u.%u.%u.%u", ip[0], ip[1], ip[2], ip[3]);
            } else if (n == 16) {
                /* 46 is RFC 5952's own maximum ("::ffff:255.255.255.255" plus
                 * a scope) -- the PAL's contract, not INET6_ADDRSTRLEN, which
                 * is a POSIX name this file no longer sees. */
                char buf[46];
                if (pal_format_ipv6(ip, buf, sizeof(buf))) {
                    snprintf(entry, sizeof(entry), "ip:%s", buf);
                }
            }
        }
        if (entry[0] != '\0') {
            if (written > 0) {
                kqvm_pk_append_str(out, " ");
            }
            kqvm_pk_append_str(out, entry);
            written++;
        }
    }
}

static void kqvm_pk_san(X509* cert, kqvm_pk_buf_t* out) {
    GENERAL_NAMES* names = (GENERAL_NAMES*)X509_get_ext_d2i(cert, NID_subject_alt_name, NULL, NULL);
    if (names != NULL) {
        kqvm_pk_names(names, out);
        GENERAL_NAMES_free(names);
    }
}

/* The `key=value` description shared by `crypto.x509.parse` and `net.tls`'s
 * TLS_GET_PEER_CERT. The two differ only at the tail -- the certificate
 * module reports `version` and `is_ca`, the TLS one stops at the fingerprint,
 * each mirroring what its own reference native emits -- so a single builder
 * with one flag keeps the eight shared lines from drifting apart. It takes
 * DER rather than an `X509*` so native.h never has to mention an OpenSSL
 * type. Returns the length written, or 0 if the input would not parse or the
 * description overflowed `out_cap`.
 */
size_t kqvm_crypto_x509_describe(const uint8_t* der, uint32_t der_len, char* out,
                                 size_t out_cap, int include_version) {
    if (out == NULL || out_cap == 0) {
        return 0;
    }
    out[0] = '\0';
    X509* cert = kqvm_pk_load_cert(der, der_len);
    if (cert == NULL) {
        return 0;
    }

    kqvm_pk_buf_t buf = {out, 0, out_cap, 0};

    kqvm_pk_append_str(&buf, "subject=");
    kqvm_pk_name_rfc4514(X509_get_subject_name(cert), &buf);
    kqvm_pk_append_str(&buf, "\nissuer=");
    kqvm_pk_name_rfc4514(X509_get_issuer_name(cert), &buf);
    kqvm_pk_append_str(&buf, "\ncommon_name=");
    kqvm_pk_common_name(X509_get_subject_name(cert), &buf);
    kqvm_pk_append_str(&buf, "\nsan=");
    kqvm_pk_san(cert, &buf);
    kqvm_pk_append_str(&buf, "\nnot_before=");
    kqvm_pk_time_iso(X509_get0_notBefore(cert), &buf);
    kqvm_pk_append_str(&buf, "\nnot_after=");
    kqvm_pk_time_iso(X509_get0_notAfter(cert), &buf);
    kqvm_pk_append_str(&buf, "\nserial_number=");
    kqvm_pk_serial_hex(cert, &buf);

    /* The fingerprint is over the DER form, so a PEM input fingerprints the
     * same as the DER it decodes to. */
    kqvm_pk_append_str(&buf, "\nfingerprint_sha256=");
    uint8_t* re_der = NULL;
    int re_len = i2d_X509(cert, &re_der);
    if (re_len > 0) {
        uint8_t digest[EVP_MAX_MD_SIZE];
        unsigned int digest_len = 0;
        if (EVP_Digest(re_der, (size_t)re_len, digest, &digest_len, EVP_sha256(), NULL) == 1) {
            char hex[EVP_MAX_MD_SIZE * 2 + 1];
            for (unsigned int i = 0; i < digest_len; i++) {
                snprintf(hex + i * 2, 3, "%02x", digest[i]);
            }
            kqvm_pk_append(&buf, hex, (size_t)digest_len * 2);
        }
    }
    OPENSSL_free(re_der);

    if (include_version) {
        /* X509_get_version is 0-based (v1 == 0); the result reports the
         * human number. */
        char tail[64];
        snprintf(tail, sizeof(tail), "\nversion=%ld\nis_ca=%d", X509_get_version(cert) + 1,
                 X509_check_ca(cert) ? 1 : 0);
        kqvm_pk_append_str(&buf, tail);
    }

    X509_free(cert);
    if (buf.overflow) {
        out[0] = '\0';
        return 0;
    }
    return buf.len;
}

static int kqvm_native_x509_parse(kqvm_cpu_t* cpu) {
    size_t d0;
    const uint8_t* raw;
    uint32_t raw_len;
    if (!kqvm_pk_read_bytes(cpu, 0, &d0, &raw, &raw_len)) { return 0; }

    char storage[8192];
    size_t len = kqvm_crypto_x509_describe(raw, raw_len, storage, sizeof(storage), 1);
    uint64_t addr = kqvm_cpu_alloc_string_result(cpu, storage, len);
    kqvm_native_write_stack(cpu, d0, kqvm_val_address(KQVM_TYPE_STRING, addr));
    return 1;
}

static int kqvm_native_x509_to_der(kqvm_cpu_t* cpu) {
    size_t d0;
    const uint8_t* raw;
    uint32_t raw_len;
    if (!kqvm_pk_read_bytes(cpu, 0, &d0, &raw, &raw_len)) { return 0; }
    X509* cert = kqvm_pk_load_cert(raw, raw_len);
    uint8_t* der = NULL;
    int len = (cert != NULL) ? i2d_X509(cert, &der) : 0;
    if (cert != NULL) { X509_free(cert); }
    int rc = kqvm_pk_write_bytes(cpu, d0, (len > 0) ? der : NULL, (len > 0) ? (uint32_t)len : 0);
    OPENSSL_free(der);
    return rc;
}

static int kqvm_native_x509_public_key(kqvm_cpu_t* cpu) {
    size_t d0;
    const uint8_t* raw;
    uint32_t raw_len;
    if (!kqvm_pk_read_bytes(cpu, 0, &d0, &raw, &raw_len)) { return 0; }
    X509* cert = kqvm_pk_load_cert(raw, raw_len);
    EVP_PKEY* key = (cert != NULL) ? X509_get_pubkey(cert) : NULL;
    uint32_t len = 0;
    uint8_t* der = (key != NULL) ? kqvm_pk_public_der(key, &len) : NULL;
    if (key != NULL) { EVP_PKEY_free(key); }
    if (cert != NULL) { X509_free(cert); }
    int rc = kqvm_pk_write_bytes(cpu, d0, der, der ? len : 0);
    OPENSSL_free(der);
    return rc;
}

static int kqvm_native_x509_check_issued(kqvm_cpu_t* cpu) {
    size_t d0, d1;
    const uint8_t* cert_raw;
    uint32_t cert_len;
    if (!kqvm_pk_read_bytes(cpu, 0, &d0, &cert_raw, &cert_len)) { return 0; }
    const uint8_t* issuer_raw;
    uint32_t issuer_len;
    if (!kqvm_pk_read_bytes(cpu, d0, &d1, &issuer_raw, &issuer_len)) { return 0; }
    size_t delta = d0 + d1;

    X509* cert = kqvm_pk_load_cert(cert_raw, cert_len);
    X509* issuer = kqvm_pk_load_cert(issuer_raw, issuer_len);
    int32_t result = -1; /* a parse failure, not a verdict */
    if (cert != NULL && issuer != NULL) {
        /* BOTH halves: the names must line up AND the
         * issuer's key must actually have signed this certificate. Checking
         * only the signature would accept a certificate whose issuer field
         * names someone else; checking only the names would accept a forgery. */
        int names_ok = X509_check_issued(issuer, cert) == X509_V_OK;
        EVP_PKEY* key = X509_get_pubkey(issuer);
        int sig_ok = key != NULL && X509_verify(cert, key) == 1;
        if (key != NULL) { EVP_PKEY_free(key); }
        result = (names_ok && sig_ok) ? 1 : 0;
    }
    if (cert != NULL) { X509_free(cert); }
    if (issuer != NULL) { X509_free(issuer); }
    kqvm_native_write_stack(cpu, delta, kqvm_val_i64(KQVM_TYPE_INT32, result));
    return 1;
}

/* ---- crypto.x509: making, signing and validating certificates (0x0F64-0x0F6A) ---- */

/* A STRING argument, malloc'd and NUL-terminated ("" for none). */
static char* kqvm_x5_read_text(kqvm_cpu_t* cpu, size_t at, size_t* d) {
    kqvm_val_t v = kqvm_native_read_stack(cpu, at, d);
    uint32_t n = 0;
    const uint8_t* b = v.as.u64 != 0 ? kqvm_string_bytes(cpu->mem, v.as.u64, &n) : NULL;
    char* s = (char*)malloc((size_t)n + 1);
    if (s == NULL) return NULL;
    if (b != NULL && n > 0) memcpy(s, b, n);
    s[n] = '\0';
    return s;
}

static int kqvm_x5_fail(kqvm_cpu_t* cpu, const char* why) {
    return kqvm_cpu_throw_exception_with_message(cpu, KQVM_OP_CALLN, "crypto_x509_X509Exception", why, strlen(why));
}

/* The value of `key` in a spec text ("key=value" lines), malloc'd; "" when absent. */
static char* kqvm_x5_spec(const char* spec, const char* key) {
    size_t kn = strlen(key);
    const char* line = spec;
    while (line != NULL && *line != '\0') {
        const char* end = strchr(line, '\n');
        size_t n = end != NULL ? (size_t)(end - line) : strlen(line);
        if (n > kn && strncmp(line, key, kn) == 0 && line[kn] == '=') {
            char* v = (char*)malloc(n - kn);
            if (v == NULL) return NULL;
            memcpy(v, line + kn + 1, n - kn - 1);
            v[n - kn - 1] = '\0';
            return v;
        }
        line = end != NULL ? end + 1 : NULL;
    }
    char* v = (char*)malloc(1);
    if (v != NULL) v[0] = '\0';
    return v;
}

/* "CN=a,O=b" into a name, read as RFC 4514 writes it (the last entry is the first RDN), so
   that the certificate gives the same text back; 0 when an entry is not "K=V" or OpenSSL refuses the key. */
static int kqvm_x5_name(X509_NAME* name, const char* text) {
    char* copy = strdup(text);
    if (copy == NULL) return 0;
    int ok = 1;
    char* save = NULL;
    for (char* part = strtok_r(copy, ",", &save); part != NULL && ok; part = strtok_r(NULL, ",", &save)) {
        while (*part == ' ') part++;
        char* eq = strchr(part, '=');
        if (eq == NULL || eq == part) {
            ok = 0;
            break;
        }
        *eq = '\0';
        ok = X509_NAME_add_entry_by_txt(name, part, MBSTRING_UTF8, (const unsigned char*)(eq + 1), -1, 0, 0) == 1;
    }
    free(copy);
    return ok;
}

/* A new name holding "CN=a,O=b" (as kqvm_x5_name reads it); NULL when it is not one. The
   name a certificate or a request holds is read-only from OpenSSL 4 on: a name is built
   apart, then set (X509_set_subject_name and X509_REQ_set_subject_name keep a copy), and
   the caller frees it. */
static X509_NAME* kqvm_x5_new_name(const char* text) {
    X509_NAME* name = X509_NAME_new();
    if (name != NULL && !kqvm_x5_name(name, text)) {
        X509_NAME_free(name);
        name = NULL;
    }
    return name;
}

/* ISO-8601 UTC ("2026-11-17T00:00:00Z", or a date alone) into an ASN1_TIME. */
static int kqvm_x5_time(ASN1_TIME* t, const char* iso) {
    char digits[16];
    size_t n = 0;
    for (const char* c = iso; *c != '\0' && n < 14; c++) {
        if (*c >= '0' && *c <= '9') digits[n++] = *c;
    }
    while (n < 14) digits[n++] = '0';
    digits[14] = 'Z';
    digits[15] = '\0';
    return ASN1_TIME_set_string_X509(t, digits) == 1;
}

/* An extension named by its NID, built from `value` in the context `ctx`. */
static int kqvm_x5_add_ext(X509* cert, X509V3_CTX* ctx, int nid, const char* value) {
    X509_EXTENSION* ext = X509V3_EXT_conf_nid(NULL, ctx, nid, value);
    if (ext == NULL) return 0;
    int ok = X509_add_ext(cert, ext, -1) == 1;
    X509_EXTENSION_free(ext);
    return ok;
}

#define KQVM_X5_SAN_KINDS "an alternative name is not dns:, ip:, uri: or email:, or the list is too long"

/* "dns:a ip:b" -> "DNS:a,IP:b"; "" for none. 0 when a name has another kind or the list
   does not fit. */
static int kqvm_x5_san_conf(const char* san, char* out, size_t cap) {
    out[0] = '\0';
    char* copy = strdup(san);
    if (copy == NULL) return 0;
    int ok = 1;
    char* save = NULL;
    for (char* part = strtok_r(copy, " ", &save); part != NULL && ok; part = strtok_r(NULL, " ", &save)) {
        const char* kind = strncmp(part, "dns:", 4) == 0 ? "DNS:" : strncmp(part, "ip:", 3) == 0 ? "IP:"
                         : strncmp(part, "uri:", 4) == 0 ? "URI:" : strncmp(part, "email:", 6) == 0 ? "email:" : NULL;
        const char* value = strchr(part, ':');
        if (kind == NULL || value == NULL) {
            ok = 0;
            break;
        }
        size_t used = strlen(out);
        int n = snprintf(out + used, cap - used, "%s%s%s", used > 0 ? "," : "", kind, value + 1);
        ok = n >= 0 && (size_t)n < cap - used;
    }
    free(copy);
    return ok;
}

/* The spec's names of key usages ("digital_signature key_cert_sign") as OpenSSL's. 0 when a
   name is unknown or the list does not fit. */
static int kqvm_x5_usage_conf(const char* names, int extended, char* out, size_t cap) {
    static const char* const map[][2] = {
        {"digital_signature", "digitalSignature"}, {"content_commitment", "nonRepudiation"},
        {"key_encipherment", "keyEncipherment"},   {"data_encipherment", "dataEncipherment"},
        {"key_agreement", "keyAgreement"},         {"key_cert_sign", "keyCertSign"},
        {"crl_sign", "cRLSign"},                   {"server_auth", "serverAuth"},
        {"client_auth", "clientAuth"},             {"code_signing", "codeSigning"},
        {"email_protection", "emailProtection"},   {"time_stamping", "timeStamping"},
    };
    snprintf(out, cap, "%s", extended ? "" : "critical");
    char* copy = strdup(names);
    if (copy == NULL) return 0;
    int ok = 1;
    char* save = NULL;
    for (char* part = strtok_r(copy, " ", &save); part != NULL && ok; part = strtok_r(NULL, " ", &save)) {
        ok = 0;
        for (size_t i = 0; i < sizeof(map) / sizeof(map[0]); i++) {
            if (strcmp(part, map[i][0]) == 0) {
                size_t used = strlen(out);
                int n = snprintf(out + used, cap - used, "%s%s", used > 0 ? "," : "", map[i][1]);
                ok = n >= 0 && (size_t)n < cap - used;
                break;
            }
        }
    }
    free(copy);
    return ok;
}

/* The digest a key signs with: none for Ed25519, SHA-256 otherwise. */
static const EVP_MD* kqvm_x5_md(EVP_PKEY* key) {
    return EVP_PKEY_id(key) == EVP_PKEY_ED25519 ? NULL : EVP_sha256();
}

/* A certificate of `spec` for `subject_key` (its public half), signed by `issuer_key` as
 * `issuer` (NULL: self-signed); `subject_name` replaces the spec's subject when not NULL.
 * NULL with why in `why`. */
static X509* kqvm_x5_make(const char* spec, const X509_NAME* subject_name, EVP_PKEY* subject_key, X509* issuer,
                         EVP_PKEY* issuer_key, char* why, size_t why_cap) {
    X509* cert = X509_new();
    char* subject = kqvm_x5_spec(spec, "subject");
    char* san = kqvm_x5_spec(spec, "san");
    char* nb = kqvm_x5_spec(spec, "not_before");
    char* na = kqvm_x5_spec(spec, "not_after");
    char* is_ca = kqvm_x5_spec(spec, "is_ca");
    char* path_len = kqvm_x5_spec(spec, "path_length");
    char* ku = kqvm_x5_spec(spec, "key_usage");
    char* eku = kqvm_x5_spec(spec, "extended_key_usage");
    char* dns = kqvm_x5_spec(spec, "permitted_dns");
    const char* fail = NULL;
    if (cert == NULL || subject == NULL || san == NULL || nb == NULL || na == NULL || is_ca == NULL ||
        path_len == NULL || ku == NULL || eku == NULL || dns == NULL) {
        fail = "out of memory";
    }
    if (fail == NULL) {
        X509_set_version(cert, 2);
        unsigned char rnd[16];
        BIGNUM* bn = NULL;
        if (kqvm_crypto_rand_bytes(rnd, sizeof(rnd)) != 1 || (rnd[0] &= 0x7F, bn = BN_bin2bn(rnd, sizeof(rnd), NULL)) == NULL ||
            BN_to_ASN1_INTEGER(bn, X509_get_serialNumber(cert)) == NULL) {
            fail = "no serial number";
        }
        BN_free(bn);
    }
    if (fail == NULL) {
        if (subject_name != NULL) {
            X509_set_subject_name(cert, subject_name);
        } else {
            X509_NAME* name = subject[0] == '\0' ? NULL : kqvm_x5_new_name(subject);
            if (name == NULL || !X509_set_subject_name(cert, name)) {
                fail = "the subject is not a list of K=V: give it as `CN=name,O=org`";
            }
            X509_NAME_free(name);
        }
    }
    if (fail == NULL && !X509_set_issuer_name(cert, issuer != NULL ? X509_get_subject_name(issuer)
                                                                  : X509_get_subject_name(cert))) {
        fail = "no issuer name";
    }
    if (fail == NULL && (nb[0] == '\0' || na[0] == '\0' || !kqvm_x5_time(X509_getm_notBefore(cert), nb) ||
                         !kqvm_x5_time(X509_getm_notAfter(cert), na))) {
        fail = "not_before and not_after are ISO-8601 UTC times";
    }
    if (fail == NULL && X509_set_pubkey(cert, subject_key) != 1) {
        fail = "the subject's public key is refused";
    }
    X509V3_CTX ctx;
    if (fail == NULL) {
        X509V3_set_ctx(&ctx, issuer != NULL ? issuer : cert, cert, NULL, NULL, 0);
        char conf[1024];
        int ca = strcmp(is_ca, "true") == 0;
        if (ca && path_len[0] != '\0' && strcmp(path_len, "-1") != 0) {
            snprintf(conf, sizeof(conf), "critical,CA:TRUE,pathlen:%s", path_len);
        } else {
            snprintf(conf, sizeof(conf), "critical,CA:%s", ca ? "TRUE" : "FALSE");
        }
        if (!kqvm_x5_add_ext(cert, &ctx, NID_basic_constraints, conf) ||
            !kqvm_x5_add_ext(cert, &ctx, NID_subject_key_identifier, "hash")) {
            fail = "the basic constraints are refused";
        }
        if (fail == NULL && issuer != NULL && !kqvm_x5_add_ext(cert, &ctx, NID_authority_key_identifier, "keyid:always")) {
            fail = "the issuer has no key identifier";
        }
        if (fail == NULL && !kqvm_x5_san_conf(san, conf, sizeof(conf))) {
            fail = KQVM_X5_SAN_KINDS;
        } else if (fail == NULL && conf[0] != '\0' && !kqvm_x5_add_ext(cert, &ctx, NID_subject_alt_name, conf)) {
            fail = "a subject alternative name is refused";
        }
        if (fail == NULL && !kqvm_x5_usage_conf(ku, 0, conf, sizeof(conf))) {
            fail = "an unknown key usage: see CertificateSpec.key_usage for the names";
        } else if (fail == NULL && strcmp(conf, "critical") != 0 && !kqvm_x5_add_ext(cert, &ctx, NID_key_usage, conf)) {
            fail = "a key usage is refused";
        }
        if (fail == NULL && !kqvm_x5_usage_conf(eku, 1, conf, sizeof(conf))) {
            fail = "an unknown extended key usage: see CertificateSpec.extended_key_usage for the names";
        } else if (fail == NULL && conf[0] != '\0' && !kqvm_x5_add_ext(cert, &ctx, NID_ext_key_usage, conf)) {
            fail = "an extended key usage is refused";
        }
        if (fail == NULL && dns[0] != '\0') {
            char nc[1024] = "critical";
            char* copy = strdup(dns);
            int fits = copy != NULL;
            char* save = NULL;
            for (char* part = copy != NULL ? strtok_r(copy, " ", &save) : NULL; part != NULL && fits; part = strtok_r(NULL, " ", &save)) {
                size_t used = strlen(nc);
                int n = snprintf(nc + used, sizeof(nc) - used, ",permitted;DNS:%s", part);
                fits = n >= 0 && (size_t)n < sizeof(nc) - used;
            }
            free(copy);
            if (!fits || !kqvm_x5_add_ext(cert, &ctx, NID_name_constraints, nc)) {
                fail = "the name constraints are refused";
            }
        }
    }
    if (fail == NULL && X509_sign(cert, issuer_key, kqvm_x5_md(issuer_key)) <= 0) {
        fail = "the signature failed: the issuer's key does not sign";
    }
    free(subject); free(san); free(nb); free(na); free(is_ca); free(path_len); free(ku); free(eku); free(dns);
    if (fail != NULL) {
        snprintf(why, why_cap, "%s", fail);
        X509_free(cert);
        return NULL;
    }
    return cert;
}

static int kqvm_x5_write_cert(kqvm_cpu_t* cpu, size_t delta, X509* cert) {
    uint8_t* der = NULL;
    int n = i2d_X509(cert, &der);
    X509_free(cert);
    if (n <= 0) return kqvm_x5_fail(cpu, "the certificate cannot be written");
    int rc = kqvm_pk_write_bytes(cpu, delta, der, (uint32_t)n);
    OPENSSL_free(der);
    return rc;
}

/* crypto_x509_issue(spec, subject_public_key, issuer_der, issuer_key) -> array<uint8>: the
 * certificate's DER; an empty issuer is a self-signed certificate (the key signs itself). */
static int kqvm_native_x509_issue(kqvm_cpu_t* cpu) {
    size_t d0, d1, d2, d3;
    char* spec = kqvm_x5_read_text(cpu, 0, &d0);
    const uint8_t *pub, *iss, *ikey;
    uint32_t pub_len, iss_len, ikey_len;
    if (spec == NULL || !kqvm_pk_read_bytes(cpu, d0, &d1, &pub, &pub_len) ||
        !kqvm_pk_read_bytes(cpu, d0 + d1, &d2, &iss, &iss_len) || !kqvm_pk_read_bytes(cpu, d0 + d1 + d2, &d3, &ikey, &ikey_len)) {
        free(spec);
        return 0;
    }
    size_t delta = d0 + d1 + d2 + d3;
    EVP_PKEY* issuer_key = kqvm_pk_load_private(ikey, ikey_len);
    X509* issuer = iss_len > 0 ? kqvm_pk_load_cert(iss, iss_len) : NULL;
    EVP_PKEY* subject_key = pub_len > 0 ? kqvm_pk_load_public(pub, pub_len) : issuer_key;
    char why[256] = "";
    X509* cert = NULL;
    if (issuer_key == NULL) {
        snprintf(why, sizeof(why), "the issuer's private key is not PKCS#8 DER");
    } else if (iss_len > 0 && issuer == NULL) {
        snprintf(why, sizeof(why), "the issuer is not a certificate");
    } else if (subject_key == NULL) {
        snprintf(why, sizeof(why), "the subject's public key is not SPKI DER");
    } else {
        cert = kqvm_x5_make(spec, NULL, subject_key, issuer, issuer_key, why, sizeof(why));
    }
    if (subject_key != NULL && subject_key != issuer_key) EVP_PKEY_free(subject_key);
    EVP_PKEY_free(issuer_key);
    X509_free(issuer);
    free(spec);
    if (cert == NULL) return kqvm_x5_fail(cpu, why);
    return kqvm_x5_write_cert(cpu, delta, cert);
}

/* crypto_x509_request(subject, san, private_key) -> array<uint8>: a PKCS#10 request, DER. */
static int kqvm_native_x509_request(kqvm_cpu_t* cpu) {
    size_t d0, d1, d2;
    char* subject = kqvm_x5_read_text(cpu, 0, &d0);
    char* san = kqvm_x5_read_text(cpu, d0, &d1);
    const uint8_t* key_der;
    uint32_t key_len;
    if (subject == NULL || san == NULL || !kqvm_pk_read_bytes(cpu, d0 + d1, &d2, &key_der, &key_len)) {
        free(subject);
        free(san);
        return 0;
    }
    size_t delta = d0 + d1 + d2;
    EVP_PKEY* key = kqvm_pk_load_private(key_der, key_len);
    X509_REQ* req = X509_REQ_new();
    const char* fail = NULL;
    if (key == NULL) fail = "the private key is not PKCS#8 DER";
    if (fail == NULL) {
        X509_NAME* name = req != NULL ? kqvm_x5_new_name(subject) : NULL;
        if (name == NULL || !X509_REQ_set_subject_name(req, name)) {
            fail = "the subject is not a list of K=V: give it as `CN=name,O=org`";
        }
        X509_NAME_free(name);
    }
    if (fail == NULL && X509_REQ_set_pubkey(req, key) != 1) fail = "the key is refused";
    char conf[1024];
    if (fail == NULL && !kqvm_x5_san_conf(san, conf, sizeof(conf))) {
        fail = KQVM_X5_SAN_KINDS;
    } else if (fail == NULL && conf[0] != '\0') {
        STACK_OF(X509_EXTENSION)* exts = sk_X509_EXTENSION_new_null();
        X509_EXTENSION* ext = X509V3_EXT_conf_nid(NULL, NULL, NID_subject_alt_name, conf);
        if (exts == NULL || ext == NULL || !sk_X509_EXTENSION_push(exts, ext) || X509_REQ_add_extensions(req, exts) != 1) {
            fail = "a subject alternative name is refused";
        }
        sk_X509_EXTENSION_pop_free(exts, X509_EXTENSION_free);
    }
    if (fail == NULL && X509_REQ_sign(req, key, kqvm_x5_md(key)) <= 0) fail = "the request cannot be signed";
    uint8_t* der = NULL;
    int n = fail == NULL ? i2d_X509_REQ(req, &der) : 0;
    X509_REQ_free(req);
    EVP_PKEY_free(key);
    free(subject);
    free(san);
    if (fail != NULL || n <= 0) return kqvm_x5_fail(cpu, fail != NULL ? fail : "the request cannot be written");
    int rc = kqvm_pk_write_bytes(cpu, delta, der, (uint32_t)n);
    OPENSSL_free(der);
    return rc;
}

/* The spec with the request's alternative names in front ("san=..." is read first), when the
   request has some; NULL otherwise. */
static char* kqvm_x5_request_names(X509_REQ* req, const char* spec) {
    STACK_OF(X509_EXTENSION)* exts = X509_REQ_get_extensions(req);
    GENERAL_NAMES* names = exts != NULL ? (GENERAL_NAMES*)X509V3_get_d2i(exts, NID_subject_alt_name, NULL, NULL) : NULL;
    sk_X509_EXTENSION_pop_free(exts, X509_EXTENSION_free);
    if (names == NULL) return NULL;
    char text[1024];
    kqvm_pk_buf_t buf = {text, 0, sizeof(text), 0};
    text[0] = '\0';
    kqvm_pk_names(names, &buf);
    GENERAL_NAMES_free(names);
    if (buf.overflow || buf.len == 0) return NULL;
    size_t n = strlen("san=") + buf.len + 1 + strlen(spec) + 1;
    char* out = (char*)malloc(n);
    if (out != NULL) snprintf(out, n, "san=%s\n%s", text, spec);
    return out;
}

/* crypto_x509_issue_from_request(csr, spec, issuer_der, issuer_key) -> array<uint8>: the
 * request's signature checked, its key certified; its subject when the spec has none, its
 * names when the spec gives none. */
static int kqvm_native_x509_issue_from_request(kqvm_cpu_t* cpu) {
    size_t d0, d1, d2, d3;
    const uint8_t *csr, *iss, *ikey;
    uint32_t csr_len, iss_len, ikey_len;
    if (!kqvm_pk_read_bytes(cpu, 0, &d0, &csr, &csr_len)) return 0;
    char* spec = kqvm_x5_read_text(cpu, d0, &d1);
    if (spec == NULL || !kqvm_pk_read_bytes(cpu, d0 + d1, &d2, &iss, &iss_len) ||
        !kqvm_pk_read_bytes(cpu, d0 + d1 + d2, &d3, &ikey, &ikey_len)) {
        free(spec);
        return 0;
    }
    size_t delta = d0 + d1 + d2 + d3;
    const uint8_t* p = csr;
    X509_REQ* req = csr_len > 0 ? d2i_X509_REQ(NULL, &p, (long)csr_len) : NULL;
    EVP_PKEY* req_key = req != NULL ? X509_REQ_get_pubkey(req) : NULL;
    EVP_PKEY* issuer_key = kqvm_pk_load_private(ikey, ikey_len);
    X509* issuer = kqvm_pk_load_cert(iss, iss_len);
    char why[256] = "";
    X509* cert = NULL;
    if (req == NULL || req_key == NULL) {
        snprintf(why, sizeof(why), "not a certificate request (PKCS#10 DER)");
    } else if (X509_REQ_verify(req, req_key) != 1) {
        snprintf(why, sizeof(why), "the request's signature does not check: it was not made by its key");
    } else if (issuer_key == NULL || issuer == NULL) {
        snprintf(why, sizeof(why), "the issuer or its private key is not readable");
    } else {
        char* subject = kqvm_x5_spec(spec, "subject");
        char* own = kqvm_x5_spec(spec, "san");
        char* with_names = own != NULL && own[0] == '\0' ? kqvm_x5_request_names(req, spec) : NULL;
        free(own);
        cert = kqvm_x5_make(with_names != NULL ? with_names : spec, subject != NULL && subject[0] == '\0' ? X509_REQ_get_subject_name(req) : NULL, req_key,
                           issuer, issuer_key, why, sizeof(why));
        free(subject);
        free(with_names);
    }
    EVP_PKEY_free(req_key);
    EVP_PKEY_free(issuer_key);
    X509_free(issuer);
    X509_REQ_free(req);
    free(spec);
    if (cert == NULL) return kqvm_x5_fail(cpu, why);
    return kqvm_x5_write_cert(cpu, delta, cert);
}

/* Certificates packed as u32 count, then each u32 length and its DER, into a stack. */
static STACK_OF(X509)* kqvm_x5_unpack(const uint8_t* b, uint32_t len) {
    STACK_OF(X509)* out = sk_X509_new_null();
    if (out == NULL || len < 4) return out;
    uint32_t count, pos = 4;
    memcpy(&count, b, 4);
    for (uint32_t i = 0; i < count && pos + 4 <= len; i++) {
        uint32_t n;
        memcpy(&n, b + pos, 4);
        pos += 4;
        if (pos + n > len) break;
        X509* c = kqvm_pk_load_cert(b + pos, n);
        if (c != NULL) sk_X509_push(out, c);
        pos += n;
    }
    return out;
}

/* crypto_x509_revocation_list(issuer_der, issuer_key, revoked, this_update, next_update) ->
 * array<uint8>: a revocation list (v2) the issuer signs, DER: the serial numbers of `revoked`
 * (lowercase hexadecimal, as serial_number gives them, separated by spaces), each revoked at
 * this_update; the authority key identifier, and a CRL number that grows with this_update
 * (its digits, YYYYMMDDHHMMSS), so that a later list replaces an earlier one. */
static int kqvm_native_x509_revocation_list(kqvm_cpu_t* cpu) {
    size_t d0, d1, d2, d3, d4;
    const uint8_t *iss, *ikey;
    uint32_t iss_len, ikey_len;
    if (!kqvm_pk_read_bytes(cpu, 0, &d0, &iss, &iss_len) || !kqvm_pk_read_bytes(cpu, d0, &d1, &ikey, &ikey_len)) {
        return 0;
    }
    char* revoked = kqvm_x5_read_text(cpu, d0 + d1, &d2);
    char* this_update = kqvm_x5_read_text(cpu, d0 + d1 + d2, &d3);
    char* next_update = kqvm_x5_read_text(cpu, d0 + d1 + d2 + d3, &d4);
    size_t delta = d0 + d1 + d2 + d3 + d4;
    const char* fail = (revoked == NULL || this_update == NULL || next_update == NULL) ? "out of memory" : NULL;
    X509* issuer = fail == NULL ? kqvm_pk_load_cert(iss, iss_len) : NULL;
    EVP_PKEY* key = fail == NULL ? kqvm_pk_load_private(ikey, ikey_len) : NULL;
    if (fail == NULL && issuer == NULL) fail = "the issuer is not a certificate";
    if (fail == NULL && key == NULL) fail = "the issuer's private key is not PKCS#8 DER";
    if (fail == NULL && X509_check_private_key(issuer, key) != 1) fail = "the private key is not the issuer's";
    X509_CRL* crl = fail == NULL ? X509_CRL_new() : NULL;
    ASN1_TIME* last = ASN1_TIME_new();
    ASN1_TIME* next = ASN1_TIME_new();
    if (fail == NULL && (crl == NULL || last == NULL || next == NULL)) fail = "out of memory";
    if (fail == NULL && (!kqvm_x5_time(last, this_update) || !kqvm_x5_time(next, next_update))) {
        fail = "this_update and next_update are ISO-8601 UTC times";
    }
    if (fail == NULL && (X509_CRL_set_version(crl, X509_CRL_VERSION_2) != 1 ||
                         X509_CRL_set_issuer_name(crl, X509_get_subject_name(issuer)) != 1 ||
                         X509_CRL_set1_lastUpdate(crl, last) != 1 || X509_CRL_set1_nextUpdate(crl, next) != 1)) {
        fail = "the revocation list cannot be made";
    }
    char* save = NULL;
    for (char* serial = fail == NULL ? strtok_r(revoked, " ", &save) : NULL; serial != NULL && fail == NULL;
         serial = strtok_r(NULL, " ", &save)) {
        BIGNUM* bn = NULL;
        ASN1_INTEGER* number = NULL;
        X509_REVOKED* entry = NULL;
        if (BN_hex2bn(&bn, serial) != (int)strlen(serial)) {
            fail = "a revoked serial number is not hexadecimal";
        } else if ((number = BN_to_ASN1_INTEGER(bn, NULL)) == NULL || (entry = X509_REVOKED_new()) == NULL ||
                   X509_REVOKED_set_serialNumber(entry, number) != 1 || X509_REVOKED_set_revocationDate(entry, last) != 1 ||
                   X509_CRL_add0_revoked(crl, entry) != 1) {
            fail = "a revoked serial number is refused";
            X509_REVOKED_free(entry);
        }
        ASN1_INTEGER_free(number);
        BN_free(bn);
    }
    if (fail == NULL) {
        X509V3_CTX ctx;
        X509V3_set_ctx(&ctx, issuer, NULL, NULL, crl, 0);
        X509_EXTENSION* aki = X509V3_EXT_conf_nid(NULL, &ctx, NID_authority_key_identifier, "keyid:always");
        if (aki == NULL || X509_CRL_add_ext(crl, aki, -1) != 1) fail = "the issuer has no key identifier";
        X509_EXTENSION_free(aki);
    }
    if (fail == NULL) {
        char digits[16];
        size_t n = 0;
        for (const char* c = this_update; *c != '\0' && n < 14; c++) {
            if (*c >= '0' && *c <= '9') digits[n++] = *c;
        }
        while (n < 14) digits[n++] = '0';
        digits[14] = '\0';
        BIGNUM* bn = NULL;
        ASN1_INTEGER* number = (BN_dec2bn(&bn, digits) > 0) ? BN_to_ASN1_INTEGER(bn, NULL) : NULL;
        if (number == NULL || X509_CRL_add1_ext_i2d(crl, NID_crl_number, number, 0, 0) != 1) fail = "the CRL number is refused";
        ASN1_INTEGER_free(number);
        BN_free(bn);
    }
    if (fail == NULL && (X509_CRL_sort(crl) != 1 || X509_CRL_sign(crl, key, kqvm_x5_md(key)) <= 0)) {
        fail = "the signature failed: the issuer's key does not sign";
    }
    uint8_t* der = NULL;
    int der_len = fail == NULL ? i2d_X509_CRL(crl, &der) : 0;
    if (fail == NULL && der_len <= 0) fail = "the revocation list cannot be written";
    X509_CRL_free(crl);
    ASN1_TIME_free(last);
    ASN1_TIME_free(next);
    EVP_PKEY_free(key);
    X509_free(issuer);
    free(revoked);
    free(this_update);
    free(next_update);
    ERR_clear_error();
    if (fail != NULL) {
        OPENSSL_free(der);
        return kqvm_x5_fail(cpu, fail);
    }
    int rc = kqvm_pk_write_bytes(cpu, delta, der, (uint32_t)der_len);
    OPENSSL_free(der);
    return rc;
}

/* The stable name of why a chain is refused. */
static const char* kqvm_x5_reason(int err) {
    switch (err) {
        case X509_V_ERR_CERT_HAS_EXPIRED: return "expired";
        case X509_V_ERR_CERT_NOT_YET_VALID: return "not_yet_valid";
        case X509_V_ERR_UNABLE_TO_GET_ISSUER_CERT:
        case X509_V_ERR_UNABLE_TO_GET_ISSUER_CERT_LOCALLY:
        case X509_V_ERR_SELF_SIGNED_CERT_IN_CHAIN:
        case X509_V_ERR_DEPTH_ZERO_SELF_SIGNED_CERT:
        case X509_V_ERR_UNABLE_TO_VERIFY_LEAF_SIGNATURE: return "unknown_issuer";
        case X509_V_ERR_CERT_SIGNATURE_FAILURE:
        case X509_V_ERR_UNABLE_TO_DECRYPT_CERT_SIGNATURE: return "bad_signature";
        case X509_V_ERR_INVALID_CA:
        case X509_V_ERR_KEYUSAGE_NO_CERTSIGN: return "not_a_ca";
        case X509_V_ERR_PATH_LENGTH_EXCEEDED: return "path_too_long";
        case X509_V_ERR_PERMITTED_VIOLATION:
        case X509_V_ERR_EXCLUDED_VIOLATION:
        case X509_V_ERR_SUBTREE_MINMAX:
        case X509_V_ERR_UNSUPPORTED_NAME_SYNTAX:
        case X509_V_ERR_UNSUPPORTED_CONSTRAINT_TYPE: return "name_constraints";
        case X509_V_ERR_INVALID_PURPOSE: return "purpose";
        case X509_V_ERR_HOSTNAME_MISMATCH: return "hostname";
        default: return "invalid";
    }
}

/* crypto_x509_verify_chain(leaf, intermediates, roots, purpose, hostname, at) -> array<uint8>:
 * u8 valid, u32 n and the reason's n bytes, then the chain packed (count, each length and
 * DER), leaf first. `purpose`: 0 any, 1 a server, 2 a client. `at` "" is now. */
static int kqvm_native_x509_verify_chain(kqvm_cpu_t* cpu) {
    size_t d0, d1, d2, d3, d4, d5;
    const uint8_t *leaf_b, *mid_b, *root_b;
    uint32_t leaf_len, mid_len, root_len;
    if (!kqvm_pk_read_bytes(cpu, 0, &d0, &leaf_b, &leaf_len) || !kqvm_pk_read_bytes(cpu, d0, &d1, &mid_b, &mid_len) ||
        !kqvm_pk_read_bytes(cpu, d0 + d1, &d2, &root_b, &root_len)) {
        return 0;
    }
    kqvm_val_t purpose_v = kqvm_native_read_stack(cpu, d0 + d1 + d2, &d3);
    char* host = kqvm_x5_read_text(cpu, d0 + d1 + d2 + d3, &d4);
    char* at = kqvm_x5_read_text(cpu, d0 + d1 + d2 + d3 + d4, &d5);
    size_t delta = d0 + d1 + d2 + d3 + d4 + d5;
    X509* leaf = kqvm_pk_load_cert(leaf_b, leaf_len);
    STACK_OF(X509)* mids = kqvm_x5_unpack(mid_b, mid_len);
    STACK_OF(X509)* roots = kqvm_x5_unpack(root_b, root_len);
    X509_STORE* store = X509_STORE_new();
    X509_STORE_CTX* ctx = X509_STORE_CTX_new();
    const char* reason = NULL;
    int valid = 0;
    if (leaf == NULL || host == NULL || at == NULL || store == NULL || ctx == NULL || mids == NULL || roots == NULL) {
        reason = "invalid";
    } else {
        for (int i = 0; i < sk_X509_num(roots); i++) X509_STORE_add_cert(store, sk_X509_value(roots, i));
        X509_STORE_CTX_init(ctx, store, leaf, mids);
        X509_VERIFY_PARAM* param = X509_STORE_CTX_get0_param(ctx);
        X509_VERIFY_PARAM_set_flags(param, X509_V_FLAG_X509_STRICT);
        if (purpose_v.as.i64 == 1) X509_STORE_CTX_set_purpose(ctx, X509_PURPOSE_SSL_SERVER);
        if (purpose_v.as.i64 == 2) X509_STORE_CTX_set_purpose(ctx, X509_PURPOSE_SSL_CLIENT);
        if (host[0] != '\0') X509_VERIFY_PARAM_set1_host(param, host, 0);
        if (at[0] != '\0') {
            ASN1_TIME* t = ASN1_TIME_new();
            struct tm tm;
            if (t != NULL && kqvm_x5_time(t, at) && ASN1_TIME_to_tm(t, &tm) == 1) {
                X509_VERIFY_PARAM_set_time(param, timegm(&tm));
            }
            ASN1_TIME_free(t);
        }
        valid = X509_verify_cert(ctx) == 1;
        if (!valid) reason = kqvm_x5_reason(X509_STORE_CTX_get_error(ctx));
    }
    unsigned char* packed = NULL;
    size_t packed_len = 0, cap = 0;
#define X5_PUT(p, n) do {                                                                    \
        if (packed_len + (n) > cap) {                                                        \
            cap = (packed_len + (n)) * 2 + 64;                                               \
            unsigned char* g = (unsigned char*)realloc(packed, cap);                         \
            if (g == NULL) { free(packed); packed = NULL; packed_len = 0; cap = 0; break; }  \
            packed = g;                                                                      \
        }                                                                                    \
        memcpy(packed + packed_len, (p), (n));                                               \
        packed_len += (n);                                                                   \
    } while (0)
    uint8_t v = (uint8_t)valid;
    X5_PUT(&v, 1);
    uint32_t rn = reason != NULL ? (uint32_t)strlen(reason) : 0;
    X5_PUT(&rn, 4);
    if (rn > 0) X5_PUT(reason, rn);
    STACK_OF(X509)* chain = valid ? X509_STORE_CTX_get0_chain(ctx) : NULL;
    uint32_t count = chain != NULL ? (uint32_t)sk_X509_num(chain) : 0;
    X5_PUT(&count, 4);
    for (uint32_t i = 0; i < count; i++) {
        unsigned char* der = NULL;
        int n = i2d_X509(sk_X509_value(chain, (int)i), &der);
        uint32_t un = n > 0 ? (uint32_t)n : 0;
        X5_PUT(&un, 4);
        if (un > 0) X5_PUT(der, un);
        OPENSSL_free(der);
    }
#undef X5_PUT
    X509_STORE_CTX_free(ctx);
    X509_STORE_free(store);
    sk_X509_pop_free(mids, X509_free);
    sk_X509_pop_free(roots, X509_free);
    X509_free(leaf);
    free(host);
    free(at);
    int rc = kqvm_pk_write_bytes(cpu, delta, packed, (uint32_t)packed_len);
    free(packed);
    return rc;
}

/* crypto_x509_ed25519_private(raw) / crypto_x509_ed25519_public(raw) -> array<uint8>: an
 * Ed25519 key of crypto.sign (32 raw bytes) as PKCS#8 / SPKI DER, the forms crypto.x509 and
 * crypto.pkey take. */
static int kqvm_native_x509_ed25519(kqvm_cpu_t* cpu, int private_half) {
    size_t d0;
    const uint8_t* raw;
    uint32_t len;
    if (!kqvm_pk_read_bytes(cpu, 0, &d0, &raw, &len)) return 0;
    EVP_PKEY* key = len == 32 ? (private_half ? EVP_PKEY_new_raw_private_key(EVP_PKEY_ED25519, NULL, raw, 32)
                                              : EVP_PKEY_new_raw_public_key(EVP_PKEY_ED25519, NULL, raw, 32))
                              : NULL;
    if (key == NULL) {
        return kqvm_x5_fail(cpu, "an Ed25519 key has 32 bytes");
    }
    uint32_t n = 0;
    uint8_t* der = private_half ? kqvm_pk_private_der(key, &n) : kqvm_pk_public_der(key, &n);
    EVP_PKEY_free(key);
    if (der == NULL) return kqvm_x5_fail(cpu, "the key cannot be written");
    int rc = kqvm_pk_write_bytes(cpu, d0, der, n);
    OPENSSL_free(der);
    return rc;
}

static int kqvm_native_run_crypto_pkey(kqvm_cpu_t* cpu, uint32_t native_id) {
    switch (native_id) {
        case 0x0F50u: return kqvm_native_pkey_rsa_generate(cpu);
        case 0x0F51u: return kqvm_native_pkey_ec_generate(cpu);
        case 0x0F52u: return kqvm_native_pkey_public_from_private(cpu);
        case 0x0F53u: return kqvm_native_pkey_inspect(cpu);
        case 0x0F54u: return kqvm_native_pkey_rsa_sign(cpu);
        case 0x0F55u: return kqvm_native_pkey_rsa_verify(cpu);
        case 0x0F56u: return kqvm_native_pkey_ec_sign(cpu);
        case 0x0F57u: return kqvm_native_pkey_ec_verify(cpu);
        case 0x0F58u: return kqvm_native_pkey_ecdh(cpu);
        case 0x0F60u: return kqvm_native_x509_parse(cpu);
        case 0x0F61u: return kqvm_native_x509_to_der(cpu);
        case 0x0F62u: return kqvm_native_x509_public_key(cpu);
        case 0x0F63u: return kqvm_native_x509_check_issued(cpu);
        case 0x0F64u: return kqvm_native_x509_issue(cpu);
        case 0x0F65u: return kqvm_native_x509_request(cpu);
        case 0x0F66u: return kqvm_native_x509_issue_from_request(cpu);
        case 0x0F67u: return kqvm_native_x509_verify_chain(cpu);
        case 0x0F68u: return kqvm_native_x509_ed25519(cpu, 1);
        case 0x0F69u: return kqvm_native_x509_ed25519(cpu, 0);
        case 0x0F6Au: return kqvm_native_x509_revocation_list(cpu);
        default: break;
    }
    cpu->fault_opcode = KQVM_OP_CALLN;
    cpu->status = KQVM_STATUS_FAULTED;
    return 0;
}

/* What OpenSSL left on the thread's error queue (a DER read before the PEM one, a failed
 * check) is not left to the next call on this thread: SSL_get_error would read it as a TLS
 * session's own, of any actor that runs here. */
int kqvm_native_dispatch_crypto_pkey(kqvm_cpu_t* cpu, uint32_t native_id) {
    int rc = kqvm_native_run_crypto_pkey(cpu, native_id);
    ERR_clear_error();
    return rc;
}

#endif /* KQVM_ENABLE_CRYPTO */
