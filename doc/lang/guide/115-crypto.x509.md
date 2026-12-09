# 115. `crypto.x509`

`crypto.x509` reads, makes and checks **X.509 certificates outside a TLS handshake** —
checking a JWT's `x5c` certificate, walking a bundle, verifying a pinned certificate, reading a
certificate's public key; running a small authority that certifies its own servers and
clients, and checking a whole chain. Extends [`crypto`](86-crypto.md).

```koloq
import crypto.x509
```

The examples below also use [`encoding.pem`](114-encoding.pem.md), [`crypto.pkey`](113-crypto.pkey.md)
and [`crypto.sign`](109-crypto.sign.md):

```koloq
import encoding.pem
import crypto.pkey
import crypto.sign
```

Backed by OpenSSL (`CRYPTO_X509_*` natives). The certificate a TLS peer presents is
the same `Certificate`: [`net.tls`](104-net.tls.md) returns it from
`TlsSocket.peer_certificate`.

## 115.1 Parsing

```koloq no-check
crypto.x509.Certificate.from_der(der: array<uint8,0>) -> Certificate
crypto.x509.Certificate.from_pem(text: string) -> Certificate
cert.der() -> array<uint8,0>
cert.to_pem() -> string           // a CERTIFICATE block: what net.tls and openssl read
```

Both throw `X509Exception` (extends `crypto.CryptoException`) if the bytes are
not a valid certificate.

A certificate is usually read from a file (`io.file.read_file("server.crt")`); the
examples of this chapter use a small self-signed P-256 test certificate written inline:

```koloq
var pem : string = ("-----BEGIN CERTIFICATE-----\n" +
    "MIIBFjCBvaADAgECAgEHMAoGCCqGSM49BAMCMBUxEzARBgNVBAMMCm90aGVyLnRl\n" +
    "c3QwHhcNMjUwMTAxMDAwMDAwWhcNMzUwMTAxMDAwMDAwWjAVMRMwEQYDVQQDDApv\n" +
    "dGhlci50ZXN0MFkwEwYHKoZIzj0CAQYIKoZIzj0DAQcDQgAESEbFhZgyAaynPbIx\n" +
    "e0bHIfZ4X/uVl9RJsO3qYcpJf762kws/sPCie/QTNLTMaBnDoOpbb0DhivK8x9bH\n" +
    "5sGZRDAKBggqhkjOPQQDAgNIADBFAiB0TgOBTz0a8rDyzYjTwfv1MgizE5VT3qbw\n" +
    "jPTNpXz0tgIhALkKBMeBRy7HdGyoRvxHFe4UNQdnkFDUV5gcREdQ0CO4\n" +
    "-----END CERTIFICATE-----\n")
var cert : crypto.x509.Certificate = crypto.x509.Certificate.from_pem(pem)
io.println(cert.common_name)     // other.test
io.println(cert.not_after)       // 2035-01-01T00:00:00+00:00
```

## 115.2 Fields

| Field | |
|---|---|
| `subject` / `issuer` | Distinguished names (RFC 4514) |
| `common_name` | Subject CN, or `""` |
| `san` | `array<string, 0>`, each entry prefixed `dns:` / `ip:` / `uri:` / `email:` |
| `not_before` / `not_after` | Validity window, ISO-8601 UTC |
| `serial_number` | Lowercase hex |
| `fingerprint_sha256` | SHA-256 of the DER, lowercase hex |
| `version` | `3` for a normal certificate |
| `is_ca` | Basic Constraints CA flag |

```koloq no-check
fn der() -> array<uint8, 0>
fn public_key() -> array<uint8, 0>   // SPKI DER — feeds crypto.pkey directly
```

## 115.3 Hostname Matching

```koloq no-check
fn matches_hostname(hostname: string) -> bool
```

Matches the CN or a DNS SAN, honouring one leftmost `*.` wildcard (so
`*.example.com` matches `api.example.com` but not `a.b.example.com`). Name
matching only — it does **not** check validity dates or trust.

## 115.4 Issuer Relationship

```koloq no-check
fn issued_by(issuer: Certificate) -> bool    // issuer's key signed this cert AND names line up
fn is_self_signed() -> bool
```

This is **one link** of a chain — it does not check validity windows, key
usage, path length or revocation; `verify_chain` (115.8) checks a whole chain.

A bundle holds a leaf followed by its CA; here, the self-signed test certificate twice:

```koloq
var bundle : string = pem + pem
var chain : encoding.pem.PemReader = encoding.pem.reader(bundle)
var leaf  : crypto.x509.Certificate = crypto.x509.Certificate.from_der(chain.next().der)
var ca    : crypto.x509.Certificate = crypto.x509.Certificate.from_der(chain.next().der)
if leaf.issued_by(ca) { io.println("leaf chains to ca") }
```

## 115.5 Verifying a Signature with a Certificate's Key

```koloq
fn signed_by(cert : crypto.x509.Certificate, message : array<uint8, 0>,
             signature : array<uint8, 0>) -> bool {
    var pub : array<uint8, 0> = cert.public_key()
    // or crypto.pkey.rsa_verify(pub, ...) — dispatch on crypto.pkey.key_algorithm(pub)
    return crypto.pkey.ecdsa_verify(pub, message, signature, crypto.pkey.PkeyHash.SHA256)
}
```

## 115.6 Making Certificates

```koloq no-check
struct CertificateSpec {
    subject : string,                      // "CN=node-1,O=Acme" (no comma inside a value)
    san : array<string, 0>,                // "dns:host", "ip:10.0.0.1", "uri:…", "email:…"
    not_before : string,                   // ISO-8601 UTC: "2026-11-17T00:00:00Z" or "2026-11-17"
    not_after : string,
    is_ca : bool,                          // an authority: it may sign certificates
    path_length : int32,                   // authorities allowed below this one; -1: no bound
    key_usage : array<string, 0>,          // digital_signature, content_commitment, key_encipherment,
                                           // data_encipherment, key_agreement, key_cert_sign, crl_sign
    extended_key_usage : array<string, 0>, // server_auth, client_auth, code_signing,
                                           // email_protection, time_stamping
    permitted_dns : array<string, 0>       // an authority's name constraints; empty: none
}

crypto.x509.self_signed(spec, private_key) -> Certificate
crypto.x509.issue(spec, subject_public_key, issuer : Certificate, issuer_private_key) -> Certificate
```

Keys are DER: a private key is unencrypted PKCS#8, a public key SubjectPublicKeyInfo — what
[`crypto.pkey`](113-crypto.pkey.md) generates (RSA, ECDSA P-256/384/521), or an Ed25519 key of
[`crypto.sign`](109-crypto.sign.md) after the conversion of 115.9. The issuer signs with
SHA-256 (an Ed25519 key with its own scheme). Each certificate gets a random 127-bit serial
number, a subject key identifier and, when it has an issuer, an authority key identifier. The
subject reads back exactly as it was given.

An authority, then a server certificate it signs:

```koloq
fn spec(subject : string, ca : bool, san : array<string, 0>, purposes : array<string, 0>) -> struct crypto.x509.CertificateSpec {
    var usage : array<string, 0> = ["digital_signature"]
    if ca {
        usage = ["key_cert_sign", "crl_sign"]
    }
    return {
        subject: subject, san: san, not_before: "2026-01-01", not_after: "2036-01-01",
        is_ca: ca, path_length: -1, key_usage: usage, extended_key_usage: purposes, permitted_dns: []
    }
}

var ca_keys : struct crypto.pkey.KeyPair = crypto.pkey.generate_ec(enum crypto.pkey.EcCurve.P256)
var ca_cert : crypto.x509.Certificate = crypto.x509.self_signed(spec("CN=Acme Root,O=Acme", true, [], []), ca_keys.private_key)
io.println(ca_cert.subject)     // CN=Acme Root,O=Acme

var web_keys : struct crypto.pkey.KeyPair = crypto.pkey.generate_ec(enum crypto.pkey.EcCurve.P256)
var web_spec : struct crypto.x509.CertificateSpec = spec("CN=web", false, ["dns:web.acme.test"], ["server_auth"])
var web : crypto.x509.Certificate = crypto.x509.issue(web_spec, web_keys.public_key, ca_cert, ca_keys.private_key)
io.println("{web.issuer} {web.san[0]} {web.issued_by(ca_cert)}")   // CN=Acme Root,O=Acme dns:web.acme.test true
```

What a spec cannot say is refused with an `X509Exception` whose message says why: a subject
that is not `K=V` pairs, an unknown usage or name kind, a missing time. `issue` does not check
that the issuer is an authority: a certificate signed by one that is not fails `verify_chain`
(`not_a_ca`). `issued_by` checks one link only (the names, the key identifiers and the key
usage): it says `false` when the issuer's key usage lacks `key_cert_sign`, not because the
issuer is not an authority.

`net.tls` reads PEM: `cert.to_pem()` and `crypto.x509.private_key_pem(private_key)` (a
`PRIVATE KEY` block, not encrypted) are what `TlsContext.server` and `load_cert_chain` take,
and a root's PEM is what `load_verify_locations` trusts — for a connection where both sides
present a certificate of the same authority. The same PEM texts,
as bytes, go to `use_certificate` and `add_anchors` when they must not touch the disk
([104.2](104-net.tls.md#1042-tlscontext)).

## 115.7 Certificate Requests

```koloq no-check
crypto.x509.request(subject : string, san : array<string, 0>, private_key) -> array<uint8>   // PKCS#10 DER
crypto.x509.request_pem(subject : string, san : array<string, 0>, private_key) -> string     // the same, PEM
crypto.x509.issue_from_request(csr, spec, issuer : Certificate, issuer_private_key) -> Certificate
crypto.x509.private_key_pem(private_key) -> string                                           // PKCS#8, PEM
```

A node keeps its private key and sends the authority a request, which its key signs. The
authority checks that signature, then certifies the request's key: the subject is the spec's,
or the request's when the spec's is empty; the spec gives the rest (its `san` replaces the
request's when it is not empty).

```koloq
var node_keys : struct crypto.pkey.KeyPair = crypto.pkey.generate_ec(enum crypto.pkey.EcCurve.P256)
var csr : array<uint8> = crypto.x509.request("CN=node-7", ["dns:node-7.acme.test"], node_keys.private_key)
var node_spec : struct crypto.x509.CertificateSpec = spec("", false, [], ["client_auth"])
var node : crypto.x509.Certificate = crypto.x509.issue_from_request(csr, node_spec, ca_cert, ca_keys.private_key)
io.println("{node.subject} {node.san[0]}")   // CN=node-7 dns:node-7.acme.test
```

A request whose signature does not check throws `X509Exception`.

`issue_from_request` takes the request as DER or as PEM text (its bytes): `request_pem` writes
it as a `CERTIFICATE REQUEST` block, the form an authority outside the program — `openssl`, a
company's PKI — reads, and the one it sends back is read by `from_pem`. A PEM text without a
`CERTIFICATE REQUEST` block throws `X509Exception`.

```koloq
var node8_csr : string = crypto.x509.request_pem("CN=node-8", ["dns:node-8.acme.test"], node_keys.private_key)
io.println(node8_csr.split("\n")[0])   // -----BEGIN CERTIFICATE REQUEST-----
var node8 : crypto.x509.Certificate = crypto.x509.issue_from_request(node8_csr.encode_utf8(), node_spec, ca_cert, ca_keys.private_key)
io.println(node8.subject)              // CN=node-8
io.println(node8.to_pem().split("\n")[0])                                   // -----BEGIN CERTIFICATE-----
io.println(crypto.x509.private_key_pem(node_keys.private_key).split("\n")[0])   // -----BEGIN PRIVATE KEY-----
```

## 115.8 Verifying a Chain

```koloq no-check
enum Purpose { ANY, SERVER, CLIENT }
struct ChainResult { valid : bool, reason : string, chain : array<Certificate, 0> }

crypto.x509.verify_chain(leaf, intermediates : array<Certificate, 0>, roots : array<Certificate, 0>,
                         purpose = Purpose.ANY, hostname = "", at = "") -> struct ChainResult
```

`verify_chain` builds the path from `leaf` through `intermediates` (in any order) to one of
`roots`, and checks every link strictly: each signature, each validity window (at the time
`at`, ISO-8601 UTC, or now), that each signer is an authority, its path length, its name
constraints, the extended key usage the purpose asks for, and the host name when one is given.
Only `roots` are trusted, not the system's store. When the chain holds, `chain` is the leaf
first and the root last; when it does not, `reason` is one of:

| `reason` | |
|---|---|
| `expired` / `not_yet_valid` | a certificate is outside its validity window at `at` |
| `unknown_issuer` | no path reaches a root given |
| `bad_signature` | a signature does not check against its issuer's key |
| `not_a_ca` | a signer is not an authority |
| `path_too_long` | more authorities than a `path_length` allows |
| `name_constraints` | a name outside an authority's `permitted_dns` |
| `purpose` | the extended key usage does not allow the purpose |
| `hostname` | the leaf does not hold `hostname` |
| `invalid` | any other refusal |

```koloq
var roots : array<crypto.x509.Certificate, 0> = [ca_cert]
var none : array<crypto.x509.Certificate, 0> = []
var ok : struct crypto.x509.ChainResult = crypto.x509.verify_chain(web, none, roots, enum crypto.x509.Purpose.SERVER, "web.acme.test", "2027-01-01T00:00:00Z")
io.println("{ok.valid} {ok.chain.len()}")            // true 2
var late : struct crypto.x509.ChainResult = crypto.x509.verify_chain(web, none, roots, enum crypto.x509.Purpose.SERVER, "", "2040-01-01T00:00:00Z")
io.println("{late.valid} {late.reason}")             // false expired
var other : struct crypto.x509.ChainResult = crypto.x509.verify_chain(web, none, roots, enum crypto.x509.Purpose.SERVER, "mail.acme.test", "2027-01-01T00:00:00Z")
io.println(other.reason)                             // hostname
var as_client : struct crypto.x509.ChainResult = crypto.x509.verify_chain(web, none, roots, enum crypto.x509.Purpose.CLIENT, "", "2027-01-01T00:00:00Z")
io.println(as_client.reason)                         // purpose
```

Revocation is not checked (see 115.10).

## 115.9 Ed25519 Keys

```koloq no-check
crypto.x509.ed25519_private_key(raw : array<uint8>) -> array<uint8>   // 32 bytes -> PKCS#8 DER
crypto.x509.ed25519_public_key(raw : array<uint8>) -> array<uint8>    // 32 bytes -> SPKI DER
```

[`crypto.sign`](109-crypto.sign.md) keeps Ed25519 keys as their raw 32 bytes; the issuing
functions take DER. The two conversions bridge them, so an authority's key may be Ed25519:

```koloq
var raw : struct crypto.sign.KeyPair = crypto.sign.ed25519_keypair()
var ed_key : array<uint8> = crypto.x509.ed25519_private_key(raw.private_key)
var ed_root : crypto.x509.Certificate = crypto.x509.self_signed(spec("CN=Ed Root", true, [], []), ed_key)
var spki : array<uint8> = crypto.x509.ed25519_public_key(raw.public_key)
io.println("{ed_root.is_self_signed()} {ed_root.public_key().len() == spki.len()}")   // true true
```

A key that does not have 32 bytes throws `X509Exception`.

## 115.10 Limitations

- **Revocation**: `revocation_list` makes a CRL (115.11), which [`net.tls`](104-net.tls.md#1049-revocation)
  checks; `verify_chain` checks none, and OCSP is not covered.
- **No certificate policies** (the policies extension, policy constraints, policy mapping).
- **No encrypted private keys**: every key is unencrypted PKCS#8 DER; protect the file.
- A subject is a list of `K=V` with no comma inside a value; the alternative names are
  `dns:`, `ip:`, `uri:` and `email:`.
- NIST P-curve and RSA certificate keys are understood by
  [`crypto.pkey`](113-crypto.pkey.md); an Ed25519 certificate key has no `crypto.pkey`
  verify path (verify with `crypto.sign` and the raw key).
- Backed by OpenSSL.

## 115.11 Revocation Lists

```koloq no-check
crypto.x509.revocation_list(issuer : Certificate, issuer_private_key, revoked : array<string, 0>,
                            this_update : string, next_update : string) -> array<uint8>   // CRL, DER
```

An authority revokes a certificate -- a machine lost, a key leaked -- by listing its serial
number (as `serial_number` gives it) in a revocation list it signs. The list holds from
`this_update` until `next_update` (ISO-8601 UTC), when a new one replaces it; its CRL number
grows with `this_update`. A key that is not the issuer's, a time or a serial number that is not
one throws `X509Exception`. `net.tls` checks the list at each handshake
([104.9](104-net.tls.md#1049-revocation)); in PEM, it is an `X509 CRL` block.

```koloq
var crl : array<uint8> = crypto.x509.revocation_list(ca_cert, ca_keys.private_key, [node.serial_number], "2026-06-01", "2027-06-01")
io.println(encoding.pem.encode("X509 CRL", crl).split("\n")[0])   // -----BEGIN X509 CRL-----
```


---

## Example Demonstrator

A complete, runnable demonstrator program is available in [`doc/lang/demo/crypto_x509/`](../demo/crypto_x509/):
- [`main.kq`](../demo/crypto_x509/src/main.kq)
- [`README.md`](../demo/crypto_x509/README.md)

---

Continue to [`test.bench`](116-test.bench.md).
