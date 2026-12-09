# Modern Asymmetric Signatures & ECDH Key Agreement (`crypto.sign`)

A comprehensive demonstration of Curve25519 asymmetric cryptography in Koloq: Ed25519 digital signatures (RFC 8032) and X25519 Elliptic Curve Diffie-Hellman (ECDH) key exchange (RFC 7748).

## Features Covered

1. **Ed25519 Digital Signatures**:
   - Asymmetric keypair generation (`crypto.sign.ed25519_keypair()`).
   - Signing software release manifests and binary payloads (`ed25519_sign()`).
   - Independent signature verification using public keys (`ed25519_verify()`).
2. **Cryptographic Tamper Resistance**:
   - Rejection of modified manifests and manipulated payload bytes.
   - Rejection of corrupted signature bits.
3. **X25519 Elliptic Curve Key Exchange**:
   - Independent keypair generation for communicating parties (`x25519_keypair()`).
   - Computing shared 256-bit symmetric secrets from a private key and the peer's public key (`x25519_exchange()`).
   - Mathematical convergence verification (`Alice(priv_A, pub_B) == Bob(priv_B, pub_A)`).
4. **RFC 7748 Known-Answer Tests**:
   - Validating implementation against standard test vectors published in RFC 7748 §6.1.

## Building and Running

This demo is a package of the demos workspace (see [the demos README](../README.md#running-the-demos)).
With the Koloq environment initialized, from this directory:

```bash
koloq run
```

or from `doc/lang/demo/`: `koloq run -p crypto_sign_demo`. koloq builds the demo (and what it depends on)
into `doc/lang/demo/target/debug/`, then runs it.

