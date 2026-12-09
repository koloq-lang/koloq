# 108. `crypto.cipher`

`crypto.cipher` is authenticated encryption (AEAD): `seal` produces ciphertext
that cannot be modified undetected, `open` verifies before decrypting. Extends
[`crypto`](86-crypto.md).

```koloq
import crypto.cipher
```

## 108.1 Seal & Open

```koloq no-check
export enum AeadAlgorithm { AES_256_GCM, CHACHA20_POLY1305, XCHACHA20_POLY1305 }
crypto.cipher.KEY_SIZE     // 32
crypto.cipher.NONCE_SIZE   // 12: AES-256-GCM, ChaCha20-Poly1305
crypto.cipher.XNONCE_SIZE  // 24: XChaCha20-Poly1305
crypto.cipher.TAG_SIZE     // 16

crypto.cipher.seal(algorithm: enum AeadAlgorithm, key: array<uint8>, nonce: array<uint8>,
                   plaintext: array<uint8>, aad: array<uint8>) -> array<uint8>

crypto.cipher.open(algorithm: enum AeadAlgorithm, key: array<uint8>, nonce: array<uint8>,
                   ciphertext: array<uint8>, aad: array<uint8>) -> array<uint8>

crypto.cipher.random_nonce() -> array<uint8>   // 12 fresh random bytes
crypto.cipher.nonce_size(algorithm: enum AeadAlgorithm) -> int32
crypto.cipher.random_nonce(algorithm: enum AeadAlgorithm) -> array<uint8>   // nonce_size(algorithm) bytes
```

```koloq
import crypto

var message   : string       = "attack at dawn"
var plaintext : array<uint8> = message.bytes()
var aad       : array<uint8> = []                // no additional data
var key       : array<uint8> = crypto.random_bytes(cast<uint64>(crypto.cipher.KEY_SIZE))
var nonce     : array<uint8> = crypto.cipher.random_nonce()

var ct : array<uint8> = crypto.cipher.seal(crypto.cipher.AeadAlgorithm.AES_256_GCM,
                                           key, nonce, plaintext, aad)
var pt : array<uint8> = crypto.cipher.open(crypto.cipher.AeadAlgorithm.AES_256_GCM,
                                           key, nonce, ct, aad)   // throws if tampered
```

`aad` (additional authenticated data) is authenticated but not encrypted — put
headers / context there. Pass an empty array if unused.

**XChaCha20-Poly1305** takes a 24-byte nonce (draft-irtf-cfrg-xchacha): random nonces of that
size never collide in practice, whatever the number of messages under one key. Ask
`random_nonce(algorithm)` for a nonce of the right size.

## 108.2 Envelope Encryption

```koloq no-check
export struct Envelope {
    algorithm : enum AeadAlgorithm,
    wrapped_key : array<uint8>,   // the data key, sealed under the KEK, its nonce first
    nonce : array<uint8>,
    ciphertext : array<uint8>     // the message, its tag appended
}
crypto.cipher.envelope_seal(kek: array<uint8>, plaintext: array<uint8>, aad: array<uint8> = [],
                            algorithm: enum AeadAlgorithm = AeadAlgorithm.XCHACHA20_POLY1305) -> struct Envelope
crypto.cipher.envelope_open(kek: array<uint8>, envelope: struct Envelope, aad: array<uint8> = []) -> array<uint8>
```

`envelope_seal` seals the message under a fresh random data key, and the data key under the
key-encryption key `kek` (32 bytes). The envelope is a value: store it, send it, serialize it;
`envelope_open` reads it with the same KEK. Changing the KEK only seals `wrapped_key` again:
the message is not touched.

```koloq
import crypto

var kek : array<uint8> = crypto.random_bytes(32)
var order : string = "the order 42"
var sealed : struct crypto.cipher.Envelope = crypto.cipher.envelope_seal(kek, order.bytes())
var back : array<uint8> = crypto.cipher.envelope_open(kek, sealed)
```

## 108.3 Rules

- **Never reuse a `(key, nonce)` pair.** Generate a fresh nonce per message
  (`random_nonce(algorithm)`), or use a counter.
- The authentication tag is appended to the ciphertext by `seal` and consumed by
  `open` — you do not handle it separately.

## 108.4 Errors

A wrong key, a wrong nonce, altered ciphertext or altered `aad` makes `open`
throw `CipherException` (extends `crypto.CryptoException`) — **decryption never
returns unauthenticated data**. Invalid key/nonce lengths throw too, and so does
`envelope_open` on an altered envelope or another KEK.

## 108.5 Limitations

- Three AEAD algorithms (AES-256-GCM, ChaCha20-Poly1305, XChaCha20-Poly1305) — no
  AES-128, no streaming/chunked API (the whole message is sealed at once).
- Backed by OpenSSL's libcrypto in the virtual machine.


---

## Example Demonstrator

A complete, runnable demonstrator program is available in [`doc/lang/demo/crypto_cipher/`](../demo/crypto_cipher/):
- [`main.kq`](../demo/crypto_cipher/src/main.kq)
- [`README.md`](../demo/crypto_cipher/README.md)

---

Continue to [`crypto.sign`](109-crypto.sign.md).
