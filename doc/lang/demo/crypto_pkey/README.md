# Asymmetric Public-Key Cryptography: RSA & ECDSA (`crypto.pkey`)

A comprehensive demonstration of enterprise asymmetric public-key cryptography in Koloq: RSA (2048-bit with PSS and PKCS#1 v1.5), NIST Elliptic Curves (P-256 and P-384), ECDSA digital signatures, and NIST ECDH key agreement.

## Features Covered

1. **RSA Key Infrastructure**:
   - Generating 2048-bit RSA keypairs (`crypto.pkey.generate_rsa()`).
   - Querying key algorithm (`key_algorithm()`), bit strength (`key_bits()`), and deriving public keys (`public_key_of()`).
2. **RSA Digital Signatures**:
   - Modern probabilistic RSA-PSS signing and verification with SHA-256 (`RsaScheme.PSS`).
   - Deterministic legacy RSA-PKCS#1 v1.5 signing with SHA-384 (`RsaScheme.PKCS1_V15`).
3. **NIST Elliptic Curves (FIPS 186-4)**:
   - Key generation on curves P-256 and P-384 (`crypto.pkey.generate_ec()`).
   - ECDSA digital signatures producing DER-encoded outputs and verifying public keys (`ecdsa_sign`, `ecdsa_verify`).
4. **NIST ECDH Key Agreement**:
   - Generating ephemeral P-256 keypairs for two parties.
   - Performing Diffie-Hellman scalar multiplication (`ecdh()`) to derive identical shared points.
   - Integrating with `crypto.kdf.hkdf` to expand the raw shared point into a symmetric session key.
5. **Cross-Algorithm Safety**:
   - Enforcing strict type checking (calling ECDSA on RSA keys or ECDH with curve mismatches throws `crypto.pkey.PkeyException`).

## Building and Running

This demo is a package of the demos workspace (see [the demos README](../README.md#running-the-demos)).
With the Koloq environment initialized, from this directory:

```bash
koloq run
```

or from `doc/lang/demo/`: `koloq run -p crypto_pkey_demo`. koloq builds the demo (and what it depends on)
into `doc/lang/demo/target/debug/`, then runs it.

