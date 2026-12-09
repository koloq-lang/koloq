# 109. `crypto.sign`

`crypto.sign` provides digital signatures (Ed25519) and key exchange (X25519).
Extends [`crypto`](86-crypto.md).

```koloq
import crypto.sign
```

## 109.1 Keys

```koloq no-check
export struct KeyPair { private_key : array<uint8>, public_key : array<uint8> }   // 32 bytes each
crypto.sign.KEY_SIZE        // 32
crypto.sign.SIGNATURE_SIZE  // 64

crypto.sign.ed25519_keypair() -> struct KeyPair
crypto.sign.ed25519_public_key(private_key: array<uint8>) -> array<uint8>   // recover the public key
```

## 109.2 Sign & Verify (Ed25519)

```koloq no-check
crypto.sign.ed25519_sign(private_key: array<uint8>, message: array<uint8>) -> array<uint8>   // 64-byte signature
crypto.sign.ed25519_verify(public_key: array<uint8>, message: array<uint8>, signature: array<uint8>) -> bool
```

```koloq
var order   : string = "pay 10 to bob"
var message : array<uint8> = order.bytes()
var kp      : struct crypto.sign.KeyPair = crypto.sign.ed25519_keypair()
var sig     : array<uint8> = crypto.sign.ed25519_sign(kp.private_key, message)

if crypto.sign.ed25519_verify(kp.public_key, message, sig) {
    io.println("authentic")
}
```

`ed25519_verify` returns `false` for a bad signature; it throws `SignException`
only on a malformed key/signature length.

## 109.3 Key Exchange (X25519)

```koloq no-check
crypto.sign.x25519_keypair() -> struct KeyPair
crypto.sign.x25519_public_key(private_key: array<uint8>) -> array<uint8>
crypto.sign.x25519_exchange(my_private_key: array<uint8>, their_public_key: array<uint8>) -> array<uint8>
```

The raw shared secret from `x25519_exchange` **must not be used as a key
directly** — run it through [`crypto.kdf`](107-crypto.kdf.md)'s `hkdf`:

```koloq
import crypto.kdf

var my        : struct crypto.sign.KeyPair = crypto.sign.x25519_keypair()
var their     : struct crypto.sign.KeyPair = crypto.sign.x25519_keypair()   // the peer's pair
var their_pub : array<uint8> = their.public_key                               // what the peer sent
var label     : string = "chat v1"
var salt      : array<uint8> = []                                             // none
var info      : array<uint8> = label.bytes()

var shared : array<uint8> = crypto.sign.x25519_exchange(my.private_key, their_pub)
var key    : array<uint8> = crypto.kdf.hkdf(crypto.kdf.KdfHash.SHA256, shared, salt, info, 32)
// the peer computes the same secret from its private key and our public key
io.println("{shared == crypto.sign.x25519_exchange(their.private_key, my.public_key)}")   // true
```

## 109.4 Errors

Malformed key or signature lengths throw `SignException` (extends
`crypto.CryptoException`).

## 109.5 Limitations

- **Curve 25519 only** — Ed25519 + X25519, keys and signatures as raw bytes.
  RSA, ECDSA on the NIST P-curves, and ECDH are in
  [`crypto.pkey`](113-crypto.pkey.md).
- No PEM/DER serialization here (raw bytes only).
- Backed by OpenSSL 3.


---

## Example Demonstrator

A complete, runnable demonstrator program is available in [`doc/lang/demo/crypto_sign/`](../demo/crypto_sign/):
- [`main.kq`](../demo/crypto_sign/src/main.kq)
- [`README.md`](../demo/crypto_sign/README.md)

---

Continue to [`bytes`](110-bytes.md).
