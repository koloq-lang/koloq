# 86. `crypto`

`crypto` provides cryptographic hashing (SHA-2, SHA-3, BLAKE3), HMAC, and a
cryptographically secure random generator (CSPRNG). For fast, **non**-secure hashing
(checksums, hash tables), use [`hash`](85-hash.md) instead — never this module, and
never the reverse.

```koloq
import crypto
```

## 86.1 Hashing

```koloq no-check
export enum Algorithm { SHA256, SHA512, SHA3_256, BLAKE3 }

crypto.sha256(data: array<uint8,0>) -> array<uint8, 0>   // and sha512, sha3_256, blake3
crypto.digest(algo: enum Algorithm, data: array<uint8,0>) -> array<uint8, 0>
```

```koloq
import encoding.codecs

var greeting : string = "hello"
var d : array<uint8, 0> = crypto.sha256(greeting.bytes())
io.println(encoding.codecs.hex_encode(d))   // 2cf24dba5fb0a30e26e83b2ac5b9e29e1b161e5c1fa7425e73043362938b9824
```

For incremental hashing of data that arrives in pieces:

```koloq
var chunk1 : string = "hel"
var chunk2 : string = "lo"
var h : crypto.Hasher = crypto.Hasher(crypto.Algorithm.SHA256)
h.update(chunk1.bytes())
h.update(chunk2.bytes())
var d2 : array<uint8, 0> = h.finish()   // the same digest as sha256("hello")
h.reset()   // reuse the same Hasher for a new digest
```

`finish()` does not consume the hasher: `update` can go on, and `finish()` again gives the
digest of everything absorbed. `algorithm()` gives the `Algorithm` it was built with.

`crypto.sha1(data) -> array<uint8, 0>` exists **outside** the `Algorithm` enum,
deliberately: SHA-1 is not offered as "a safe choice among others" — it's kept only
because [`uuid`](87-uuid.md)'s v5 UUIDs are defined in terms of it.

## 86.2 HMAC

```koloq no-check
crypto.hmac(algo: enum Algorithm, key: array<uint8,0>, data: array<uint8,0>) -> array<uint8, 0>
crypto.hmac_sha256(key, data) -> array<uint8, 0>   // and hmac_sha512
```

```koloq
var secret_key : array<uint8, 0> = crypto.random_bytes(32)
var message : string = "amount=100"
var mac : array<uint8, 0> = crypto.hmac_sha256(secret_key, message.bytes())
```

## 86.3 Comparing Digests Safely

```koloq no-check
crypto.constant_time_equals(a: array<uint8,0>, b: array<uint8,0>) -> bool
```

Use this instead of `==` to compare a computed MAC/digest against an expected one —
`==` short-circuits on the first differing byte, which leaks timing information an
attacker can exploit to forge a valid MAC one byte at a time.

## 86.4 Cryptographically Secure Randomness

```koloq no-check
crypto.random_bytes(n: uint64) -> array<uint8, 0>
crypto.random_int(min: int64, max: int64) -> int64   // in [min, max), max excluded; unbiased
```

Backed by the operating system's entropy source — unlike
[`random`](54-random.md), which is explicitly **not** suitable for security-sensitive
use (tokens, keys, nonces). Use this module, not `random`, whenever unpredictability
actually matters.

Every failure — an unsupported algorithm, an invalid parameter (an empty HMAC key,
inconsistent `random_int` bounds), or unavailable system entropy — throws
`CryptoException` (extends `Exception`, see [`root`](48-root.md)).

## 86.5 Sub-modules

Applied cryptography beyond hashing lives in sub-modules, each imported
explicitly (see Part XXII):

- [`crypto.kdf`](107-crypto.kdf.md) — key derivation: Argon2id, scrypt, PBKDF2, HKDF.
- [`crypto.cipher`](108-crypto.cipher.md) — authenticated encryption: AES-256-GCM, ChaCha20-Poly1305.
- [`crypto.sign`](109-crypto.sign.md) — Ed25519 signatures and X25519 key exchange.
- [`crypto.pkey`](113-crypto.pkey.md) — RSA (PKCS#1 v1.5 / PSS), ECDSA on the NIST P-curves, ECDH.
- [`crypto.x509`](115-crypto.x509.md) — X.509 certificates.
- [`crypto.jwt`](136-crypto.jwt.md) — JSON Web Tokens.


---

## Example Demonstrator

A complete, runnable demonstrator program is available in [`doc/lang/demo/crypto/`](../demo/crypto/):
- [`main.kq`](../demo/crypto/src/main.kq)
- [`README.md`](../demo/crypto/README.md)

---

Continue to [`uuid`](87-uuid.md).
