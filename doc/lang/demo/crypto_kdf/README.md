# Key Derivation Functions & Password Vault (`crypto.kdf`)

A comprehensive demonstration of standard and modern Key Derivation Functions (Argon2id, PBKDF2, Scrypt, and HKDF) in Koloq.

## Features Covered

1. **Memory-Hard Password Hashing with Argon2id (RFC 9106)**:
   - Configurable execution parameters: time cost (iterations), memory cost (KiB), and parallelism lanes.
   - Salt generation and constant-time verification preventing GPU and ASIC dictionary attacks.
2. **PBKDF2-HMAC-SHA256 (NIST SP 800-132)**:
   - High-iteration CPU-bound derivation for legacy cryptographic storage compatibility.
3. **Scrypt Memory-Hard Derivation (RFC 7914)**:
   - Derivation using $N$ (CPU/memory cost), $r$ (block size), and $p$ (parallelization) parameters.
4. **HKDF Subkey Extraction & Expansion (RFC 5869)**:
   - Extracting and expanding a single master secret into independent subkeys using contextual domain strings (`info`).
   - Generating dedicated keys for AES encryption, HMAC integrity, and initialization vector nonces.
5. **Parameter Validation & Exception Safety**:
   - Catching invalid derivation parameter inputs via `crypto.kdf.KdfException`.

## Building and Running

This demo is a package of the demos workspace (see [the demos README](../README.md#running-the-demos)).
With the Koloq environment initialized, from this directory:

```bash
koloq run
```

or from `doc/lang/demo/`: `koloq run -p crypto_kdf_demo`. koloq builds the demo (and what it depends on)
into `doc/lang/demo/target/debug/`, then runs it.

