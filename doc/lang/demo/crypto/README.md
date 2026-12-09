# Cryptographic Primitives & CSPRNG (`crypto`)

A comprehensive demonstration of standard cryptographic hashing (NIST SHA-2, SHA-3, BLAKE3), cryptographically secure pseudorandomness (CSPRNG), and HMAC message authentication with constant-time verification in Koloq.

## Features Covered

1. **CSPRNG (Cryptographically Secure Pseudo-Random Number Generation)**:
   - High-entropy random byte buffer generation (`crypto.random_bytes()`) for session tokens and symmetric keys.
   - Bounded uniform random integer generation (`crypto.random_int()`) for secure OTP verification codes.
2. **Cryptographic Digests**:
   - Industry-standard hashes: SHA-256, SHA-512, SHA3-256 (Keccak), and modern tree-hashing with BLAKE3.
   - Algorithmic dispatch via `crypto.digest()` and `enum crypto.Algorithm`.
3. **Streaming Hasher (`crypto.Hasher`)**:
   - Progressive ingestion of streamed payloads (`update()`).
   - Finalizing digests (`finish()`) and resetting internal states for reuse (`reset()`).
4. **Message Authentication Codes (HMAC)**:
   - Computing integrity tags with `crypto.hmac_sha256()` and `crypto.hmac_sha512()`.
   - Timing attack mitigation using `crypto.constant_time_equals()` for constant-time tag comparison.
   - Validating tamper detection on manipulated message payloads.

## Building and Running

This demo is a package of the demos workspace (see [the demos README](../README.md#running-the-demos)).
With the Koloq environment initialized, from this directory:

```bash
koloq run
```

or from `doc/lang/demo/`: `koloq run -p crypto_demo`. koloq builds the demo (and what it depends on)
into `doc/lang/demo/target/debug/`, then runs it.

