# 114. `encoding.pem`

`encoding.pem` reads and writes the **PEM container** — the
`-----BEGIN X-----` / base64 / `-----END X-----` armor used for keys,
certificates, CSRs and CRLs (RFC 7468). It only moves bytes in and out of the
armor; it does not interpret the DER payload. Extends `encoding`.

```koloq
import encoding.pem
```

Pure Koloq over [`encoding.codecs`](62-encoding.codecs.md) base64 — no natives.

## 114.1 `PemBlock`

```koloq no-check
export struct PemBlock {
    label : string,          // "CERTIFICATE", "PRIVATE KEY", "PUBLIC KEY", "RSA PRIVATE KEY", ...
    der   : array<uint8, 0>  // the decoded payload
}
```

## 114.2 Encoding

```koloq no-check
encoding.pem.encode(label: string, data: array<uint8,0>) -> string
encoding.pem.encode_block(block: struct PemBlock) -> string
```

The body is wrapped at 64 columns; the result ends with a newline.

```koloq
import crypto.pkey

var kp       : struct crypto.pkey.KeyPair = crypto.pkey.generate_ec(crypto.pkey.EcCurve.P256)
var spki_der : array<uint8, 0> = kp.public_key
var pem      : string = encoding.pem.encode("PUBLIC KEY", spki_der)
```

## 114.3 Decoding

```koloq no-check
encoding.pem.decode(text: string) -> struct PemBlock                  // first block
encoding.pem.decode_label(text: string, label: string) -> struct PemBlock  // first block of that type
encoding.pem.labels(text: string) -> array<string, 0>                 // every label, in order
```

```koloq
var key_text : string = encoding.pem.encode("PRIVATE KEY", kp.private_key)
var block : struct encoding.pem.PemBlock = encoding.pem.decode(key_text)
var priv  : array<uint8, 0> = encoding.pem.decode_label(key_text, "PRIVATE KEY").der
// priv goes to crypto.pkey.ecdsa_sign(priv, ...); a CERTIFICATE block to crypto.x509.Certificate.from_der
```

`decode` and `decode_label` throw `PemException` (extends `Exception`) if no matching, well-formed block is
found; `labels` skips a malformed block.

## 114.4 Walking a Bundle

`PemReader` is a forward cursor — the way to read a certificate chain or a
key-plus-cert file.

```koloq no-check
encoding.pem.reader(text: string) -> PemReader
fn has_next() -> bool
fn next() var -> struct PemBlock     // PemException if there is none or it is malformed
```

```koloq
var bundle_text : string = key_text + pem
var r : encoding.pem.PemReader = encoding.pem.reader(bundle_text)
while r.has_next() {
    var b : struct encoding.pem.PemBlock = r.next()
    io.println(b.label)        // PRIVATE KEY, then PUBLIC KEY
}
```

## 114.5 Limitations

- **No payload interpretation** — `der` is handed to
  [`crypto.pkey`](113-crypto.pkey.md) or [`crypto.x509`](115-crypto.x509.md).
- **No encrypted PEM** (`Proc-Type: 4,ENCRYPTED` / PBES2 headers) — decrypt
  those elsewhere first.
- Explanatory text around the armor is ignored; a malformed block (missing
  `END`, a body that is not base64) throws `PemException`.


---

## Example Demonstrator

A complete, runnable demonstrator program is available in [`doc/lang/demo/encoding_pem/`](../demo/encoding_pem/):
- [`main.kq`](../demo/encoding_pem/src/main.kq)
- [`README.md`](../demo/encoding_pem/README.md)

---

Continue to [`crypto.x509`](115-crypto.x509.md).
