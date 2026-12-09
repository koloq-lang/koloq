/* Copyright (c) 2026 Koloq contributors
 * SPDX-License-Identifier: MIT OR Apache-2.0 */
/* The digests of `crypto` with no OpenSSL (KQVM_ENABLE_CRYPTO_LITE, kqvm_config.h): SHA-256 in
 * portable C (FIPS 180-4) and BLAKE3 from third_party/blake3, for a build with
 * KQVM_ENABLE_CRYPTO=0 such as WebAssembly. Every other crypto native stays unknown there and
 * faults at its call, as any native of a module left out of the build. */
#include "kqvm/native.h"

#if !KQVM_ENABLE_CRYPTO && KQVM_ENABLE_CRYPTO_LITE

#include <string.h>
#include "blake3.h"
#include "kqvm/cpu.h"
#include "kqvm/memory.h"
#include "kqvm/opcode.h"
#include "kqvm/rtti.h"

typedef struct { uint32_t h[8]; } lite_sha256_t;

static const uint32_t K[64] = {
 0x428a2f98,0x71374491,0xb5c0fbcf,0xe9b5dba5,0x3956c25b,0x59f111f1,0x923f82a4,0xab1c5ed5,
 0xd807aa98,0x12835b01,0x243185be,0x550c7dc3,0x72be5d74,0x80deb1fe,0x9bdc06a7,0xc19bf174,
 0xe49b69c1,0xefbe4786,0x0fc19dc6,0x240ca1cc,0x2de92c6f,0x4a7484aa,0x5cb0a9dc,0x76f988da,
 0x983e5152,0xa831c66d,0xb00327c8,0xbf597fc7,0xc6e00bf3,0xd5a79147,0x06ca6351,0x14292967,
 0x27b70a85,0x2e1b2138,0x4d2c6dfc,0x53380d13,0x650a7354,0x766a0abb,0x81c2c92e,0x92722c85,
 0xa2bfe8a1,0xa81a664b,0xc24b8b70,0xc76c51a3,0xd192e819,0xd6990624,0xf40e3585,0x106aa070,
 0x19a4c116,0x1e376c08,0x2748774c,0x34b0bcb5,0x391c0cb3,0x4ed8aa4a,0x5b9cca4f,0x682e6ff3,
 0x748f82ee,0x78a5636f,0x84c87814,0x8cc70208,0x90befffa,0xa4506ceb,0xbef9a3f7,0xc67178f2};

#define ROR(x, n) (((x) >> (n)) | ((x) << (32 - (n))))

static void lite_block(lite_sha256_t* s, const uint8_t* p) {
    uint32_t w[64], a, b, c, d, e, f, g, h;
    for (int i = 0; i < 16; i++) {
        w[i] = (uint32_t)p[4*i] << 24 | (uint32_t)p[4*i+1] << 16 | (uint32_t)p[4*i+2] << 8 | p[4*i+3];
    }
    for (int i = 16; i < 64; i++) {
        uint32_t s0 = ROR(w[i-15], 7) ^ ROR(w[i-15], 18) ^ (w[i-15] >> 3);
        uint32_t s1 = ROR(w[i-2], 17) ^ ROR(w[i-2], 19) ^ (w[i-2] >> 10);
        w[i] = w[i-16] + s0 + w[i-7] + s1;
    }
    a = s->h[0]; b = s->h[1]; c = s->h[2]; d = s->h[3];
    e = s->h[4]; f = s->h[5]; g = s->h[6]; h = s->h[7];
    for (int i = 0; i < 64; i++) {
        uint32_t t1 = h + (ROR(e, 6) ^ ROR(e, 11) ^ ROR(e, 25)) + ((e & f) ^ (~e & g)) + K[i] + w[i];
        uint32_t t2 = (ROR(a, 2) ^ ROR(a, 13) ^ ROR(a, 22)) + ((a & b) ^ (a & c) ^ (b & c));
        h = g; g = f; f = e; e = d + t1; d = c; c = b; b = a; a = t1 + t2;
    }
    s->h[0] += a; s->h[1] += b; s->h[2] += c; s->h[3] += d;
    s->h[4] += e; s->h[5] += f; s->h[6] += g; s->h[7] += h;
}

static void lite_sha256(const uint8_t* data, uint32_t len, uint8_t out[32]) {
    lite_sha256_t s = {{0x6a09e667,0xbb67ae85,0x3c6ef372,0xa54ff53a,0x510e527f,0x9b05688c,0x1f83d9ab,0x5be0cd19}};
    uint32_t i = 0;
    for (; i + 64 <= len; i += 64) { lite_block(&s, data + i); }
    uint8_t tail[128] = {0};
    uint32_t rest = len - i;
    if (rest) { memcpy(tail, data + i, rest); }
    tail[rest] = 0x80;
    uint32_t total = rest + 9 <= 64 ? 64 : 128;
    uint64_t bits = (uint64_t)len * 8;
    for (int k = 0; k < 8; k++) { tail[total - 1 - k] = (uint8_t)(bits >> (8 * k)); }
    lite_block(&s, tail);
    if (total == 128) { lite_block(&s, tail + 64); }
    for (int k = 0; k < 8; k++) {
        out[4*k] = (uint8_t)(s.h[k] >> 24); out[4*k+1] = (uint8_t)(s.h[k] >> 16);
        out[4*k+2] = (uint8_t)(s.h[k] >> 8); out[4*k+3] = (uint8_t)s.h[k];
    }
}

static int lite_fault(kqvm_cpu_t* cpu) {
    cpu->fault_opcode = KQVM_OP_CALLN;
    cpu->status = KQVM_STATUS_FAULTED;
    return 0;
}

/* Reads the byte array argument (a null array is an empty one), digests it, and writes a fresh
 * array<uint8,0> into the reply slot. The digest is computed first and the array made once:
 * the GC does not scan the C stack, so nothing allocated here may wait for a second
 * allocation. A program without array<uint8,0> registered gets address 0, as in
 * crypto_natives.c. */
static int lite_one_shot(kqvm_cpu_t* cpu, int blake) {
    size_t d0;
    kqvm_val_t arr_v = kqvm_native_read_stack(cpu, 0, &d0);
    const uint8_t* data = NULL; uint32_t len = 0;
    if (arr_v.as.u64 != 0) {
        kqvm_array_view_t view;
        if (!kqvm_array_load(cpu, arr_v.as.u64, &view)) { return lite_fault(cpu); }
        data = kqvm_obj_at(cpu->mem, view.elements_off); len = view.size;
    }
    uint8_t digest[32];
    if (blake) {
        blake3_hasher hs; blake3_hasher_init(&hs);
        blake3_hasher_update(&hs, data, len); blake3_hasher_finalize(&hs, digest, 32);
    } else {
        lite_sha256(data, len, digest);
    }
    kqvm_type_id_t byte_array_type;
    if (!kqvm_find_dynamic_array_type(cpu->rtti, KQVM_TYPE_UINT8, &byte_array_type)) {
        kqvm_native_write_stack(cpu, d0, kqvm_val_address(KQVM_TYPE_ADDRESS, 0));
        return 1;
    }
    kqvm_val_t result;
    if (!kqvm_array_create(cpu, byte_array_type, 32, 32, 1, &result)) { return lite_fault(cpu); }
    kqvm_array_view_t view;
    kqvm_array_load(cpu, result.as.u64, &view);
    memcpy(kqvm_mem_ptr(cpu->mem, view.elements_off), digest, 32);
    kqvm_native_write_stack(cpu, d0, result);
    return 1;
}

/* 0x0F01 crypto_sha256, 0x0F09 crypto_blake3: the ids of the native catalogue. */
int kqvm_native_crypto_lite_known(uint32_t native_id) { return native_id == 0x0F01u || native_id == 0x0F09u; }

int kqvm_native_dispatch_crypto_lite(kqvm_cpu_t* cpu, uint32_t native_id) {
    return lite_one_shot(cpu, native_id == 0x0F09u);
}

#endif
