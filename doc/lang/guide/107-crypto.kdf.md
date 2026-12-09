# 107. `crypto.kdf`

`crypto.kdf` derives keys: password hashing (Argon2id, scrypt, PBKDF2) and key
expansion (HKDF). Extends [`crypto`](86-crypto.md).

```koloq
import crypto.kdf
```

## 107.1 Password Hashing

```koloq no-check
crypto.kdf.argon2id(password: array<uint8,0>, salt: array<uint8,0>,
                    time_cost: int32, memory_kib: int32, parallelism: int32,
                    out_len: int32) -> array<uint8, 0>

crypto.kdf.scrypt(password, salt, n: int32, r: int32, p: int32, out_len: int32) -> array<uint8, 0>

crypto.kdf.pbkdf2(hash: enum KdfHash, password, salt, iterations: int32, out_len: int32) -> array<uint8, 0>
```

```koloq no-check
export enum KdfHash { SHA256, SHA512 }
```

Use **Argon2id** for new password storage. OWASP (2024) starting points:
`time_cost = 2`, `memory_kib = 19456`, `parallelism = 1`.

```koloq
import crypto

var password : string = "correct horse battery staple"
var password_bytes : array<uint8, 0> = password.bytes()
var salt : array<uint8, 0> = crypto.random_bytes(cast<uint64>(16))
var hash : array<uint8, 0> = crypto.kdf.argon2id(password_bytes, salt, 2, 19456, 1, 32)
// store salt + hash; verify by re-deriving with the same salt and parameters
var again : array<uint8, 0> = crypto.kdf.argon2id(password_bytes, salt, 2, 19456, 1, 32)
io.println("{crypto.constant_time_equals(hash, again)}")   // true
```

## 107.2 Key Expansion

```koloq no-check
crypto.kdf.hkdf(hash: enum KdfHash, ikm: array<uint8,0>, salt: array<uint8,0>,
                info: array<uint8,0>, out_len: int32) -> array<uint8, 0>
```

`info` binds the derived key to a context (`"encryption"` vs `"authentication"`
from the same input keying material). `salt` may be empty.

## 107.3 Errors

An invalid parameter (zero cost, `n` not a power of two, oversized output) or a
backend failure throws `KdfException` (extends `crypto.CryptoException`).

## 107.4 Limitations

- Backed by OpenSSL, inside the VM: no package to install.
- No built-in "encoded hash string" format (`$argon2id$...`) — you store and
  compare the salt and raw bytes yourself.


---

## Example Demonstrator

A complete, runnable demonstrator program is available in [`doc/lang/demo/crypto_kdf/`](../demo/crypto_kdf/):
- [`main.kq`](../demo/crypto_kdf/src/main.kq)
- [`README.md`](../demo/crypto_kdf/README.md)

---

Continue to [`crypto.cipher`](108-crypto.cipher.md).
