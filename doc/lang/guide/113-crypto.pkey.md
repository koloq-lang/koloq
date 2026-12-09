# 113. `crypto.pkey`

`crypto.pkey` provides the classic public-key algorithms — **RSA** signatures
(PKCS#1 v1.5 and PSS), **ECDSA** on the NIST P-curves, and **ECDH** key
agreement. It is the counterpart of [`crypto.sign`](109-crypto.sign.md)
(Ed25519 / X25519): what the deployed PKI actually uses — JWT `RS256` / `PS256`
/ `ES256`, X.509 certificate keys, SSH keys. Extends [`crypto`](86-crypto.md).

```koloq
import crypto.pkey
```

## 113.1 Key Representation

Keys cross the API as **DER bytes**, opaque here:

- **private key** — unencrypted PKCS#8 DER
- **public key** — SubjectPublicKeyInfo (SPKI) DER

```koloq no-check
export struct KeyPair { private_key : array<uint8, 0>, public_key : array<uint8, 0> }

crypto.pkey.RSA_2048 / RSA_3072 / RSA_4096   // allowed RSA sizes (int32)

crypto.pkey.generate_rsa(bits: int32) -> struct KeyPair
crypto.pkey.generate_ec(curve: enum EcCurve) -> struct KeyPair   // P256 / P384 / P521
crypto.pkey.public_key_of(private_key: array<uint8,0>) -> array<uint8, 0>

crypto.pkey.key_algorithm(key: array<uint8,0>) -> enum PkeyAlgorithm   // RSA | EC
crypto.pkey.key_bits(key: array<uint8,0>) -> int32                     // modulus / field size
```

`key_algorithm` and `key_bits` accept a private *or* a public DER key. PEM text
and X.509 certificate handling are a separate layer (`encoding.pem` /
`crypto.x509`).

## 113.2 RSA Signatures

```koloq no-check
crypto.pkey.rsa_sign(private_key, message, hash: enum PkeyHash, scheme: enum RsaScheme) -> array<uint8, 0>
crypto.pkey.rsa_verify(public_key, message, signature, hash: enum PkeyHash, scheme: enum RsaScheme) -> bool
```

`PkeyHash` is `SHA256` / `SHA384` / `SHA512`. `RsaScheme` is `PSS` (randomised,
MGF1 over the same hash, salt length = digest length — the modern default, JWT
`PS*`) or `PKCS1_V15` (deterministic, for systems that require it, JWT `RS*`).

```koloq
var order : string = "pay 100 to bob"
var msg : array<uint8, 0> = order.bytes()
var kp  : struct crypto.pkey.KeyPair = crypto.pkey.generate_rsa(crypto.pkey.RSA_2048)
var sig : array<uint8, 0> = crypto.pkey.rsa_sign(kp.private_key, msg,
                                                 crypto.pkey.PkeyHash.SHA256,
                                                 crypto.pkey.RsaScheme.PSS)
if crypto.pkey.rsa_verify(kp.public_key, msg, sig,
                          crypto.pkey.PkeyHash.SHA256, crypto.pkey.RsaScheme.PSS) {
    io.println("authentic")
}
```

`hash` and `scheme` at verification must match those used to sign, or the result
is `false`.

## 113.3 ECDSA Signatures

```koloq no-check
crypto.pkey.ecdsa_sign(private_key, message, hash: enum PkeyHash) -> array<uint8, 0>   // DER SEQUENCE { r, s }
crypto.pkey.ecdsa_verify(public_key, message, signature, hash: enum PkeyHash) -> bool
```

Pair the hash with the curve: SHA-256 / P-256, SHA-384 / P-384, SHA-512 / P-521.
The signature is DER-encoded (variable length), the same encoding X.509 and JWS
(`ES*` after the JOSE R‖S repacking) expect.

```koloq
var ec   : struct crypto.pkey.KeyPair = crypto.pkey.generate_ec(crypto.pkey.EcCurve.P256)
var esig : array<uint8, 0> = crypto.pkey.ecdsa_sign(ec.private_key, msg, crypto.pkey.PkeyHash.SHA256)
io.println("{crypto.pkey.ecdsa_verify(ec.public_key, msg, esig, crypto.pkey.PkeyHash.SHA256)}")   // true

var family : string = match (crypto.pkey.key_algorithm(ec.public_key)) {
    crypto.pkey.PkeyAlgorithm.RSA: "RSA"
    crypto.pkey.PkeyAlgorithm.EC: "EC"
}
io.println("{family} {crypto.pkey.key_bits(ec.public_key)}")   // EC 256
```

## 113.4 ECDH Key Agreement

```koloq no-check
crypto.pkey.ecdh(my_private_key, their_public_key) -> array<uint8, 0>   // raw shared secret
```

Both keys must be on the same curve. The raw secret (the X coordinate) **must
not be used as a key directly** — run it through [`crypto.kdf`](107-crypto.kdf.md):

```koloq
import crypto.kdf
import bytes

var my        : struct crypto.pkey.KeyPair = crypto.pkey.generate_ec(crypto.pkey.EcCurve.P256)
var their     : struct crypto.pkey.KeyPair = crypto.pkey.generate_ec(crypto.pkey.EcCurve.P256)
var their_pub : array<uint8, 0> = their.public_key
var salt      : array<uint8, 0> = bytes.from_latin1("app salt")
var info      : array<uint8, 0> = bytes.from_latin1("session key")

var shared : array<uint8, 0> = crypto.pkey.ecdh(my.private_key, their_pub)
var key    : array<uint8, 0> = crypto.kdf.hkdf(crypto.kdf.KdfHash.SHA256, shared, salt, info, 32)
```

## 113.5 Errors

`rsa_verify` / `ecdsa_verify` return `false` for a bad signature. They throw
`PkeyException` (extends `crypto.CryptoException`) only on a usage error: an
unsupported parameter (RSA size not in {2048, 3072, 4096}), a malformed key, or
an algorithm mismatch — an RSA op on an EC key, an EC op on an RSA key, or an
ECDH curve mismatch.

## 113.6 Limitations

- **DER only** — PEM text and X.509 certificates are handled by
  [`encoding.pem`](114-encoding.pem.md) and [`crypto.x509`](115-crypto.x509.md). Load
  an existing key by passing its DER bytes.
- **NIST P-curves only** for EC (P-256 / P-384 / P-521). Curve 25519 lives in
  [`crypto.sign`](109-crypto.sign.md); no secp256k1, no Ed448.
- RSA key generation is CPU-intensive — a 4096-bit key can take seconds.
- Backed by OpenSSL, through the VM's native functions.


---

## Example Demonstrator

A complete, runnable demonstrator program is available in [`doc/lang/demo/crypto_pkey/`](../demo/crypto_pkey/):
- [`main.kq`](../demo/crypto_pkey/src/main.kq)
- [`README.md`](../demo/crypto_pkey/README.md)

---

Continue to [`encoding.pem`](114-encoding.pem.md).
