# Authenticated Symmetric Encryption (`crypto.cipher`)

A comprehensive demonstration of Authenticated Encryption with Associated Data (AEAD) using AES-256-GCM (NIST SP 800-38D) and ChaCha20-Poly1305 (RFC 8439) in Koloq.

## Features Covered

1. **AEAD Standards & Specifications**:
   - Algorithms: `AeadAlgorithm.AES_256_GCM` and `AeadAlgorithm.CHACHA20_POLY1305`.
   - Cryptographic parameters: 256-bit keys (`KEY_SIZE = 32`), 96-bit nonces (`NONCE_SIZE = 12`), and 128-bit authentication tags (`TAG_SIZE = 16`).
2. **Authenticated Encryption (`crypto.cipher.seal`)**:
   - Random 96-bit nonce generation with CSPRNG (`random_nonce()`).
   - Sealing payloads together with authenticated metadata (AAD - Associated Data).
3. **Authenticated Decryption (`crypto.cipher.open`)**:
   - Decrypting ciphertext and simultaneously verifying cryptographic authentication tags.
4. **Cryptographic Security Invariants**:
   - **Associated Data Binding**: Rejecting attempts to use valid ciphertext with altered protocol headers (tampered AAD).
   - **Ciphertext Integrity**: Immediate failure and rejection upon bit-flipping manipulation in ciphertext.
   - **Key Authenticity**: Rejection of incorrect decryption keys via `crypto.cipher.CipherException`.

## Building and Running

This demo is a package of the demos workspace (see [the demos README](../README.md#running-the-demos)).
With the Koloq environment initialized, from this directory:

```bash
koloq run
```

or from `doc/lang/demo/`: `koloq run -p crypto_cipher_demo`. koloq builds the demo (and what it depends on)
into `doc/lang/demo/target/debug/`, then runs it.

