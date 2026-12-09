# 136. `crypto.jwt`

`crypto.jwt` signs and checks **JSON Web Tokens** and the JOSE pieces they are made
of: JWS signatures in the compact form (RFC 7515), JSON Web Keys and key sets
(RFC 7517, 7518, 8037, thumbprints of RFC 7638) and JWTs with their claims checked
(RFC 7519). It is what an API needs to accept the access tokens of an identity
provider (Keycloak, Auth0, Entra ID, Google…), and what a service needs to issue
its own. Extends [`crypto`](86-crypto.md).

```koloq
import crypto.jwt
import crypto.pkey
import encoding.json
```

The keys are those of [`crypto.pkey`](113-crypto.pkey.md) (RSA and ECDSA, DER) and
[`crypto.sign`](109-crypto.sign.md) (Ed25519, raw bytes), or HMAC secrets. Every
error is a `JwtException` (extends `crypto.CryptoException`), whose message says
what was refused and never contains the token or the key.

## 136.1 Algorithms

```koloq no-check
enum JwsAlgorithm { HS256, HS512, RS256, RS384, RS512, PS256, PS384, PS512,
                    ES256, ES384, ES512, EdDSA }
crypto.jwt.algorithm_name(alg: enum JwsAlgorithm) -> string     // "ES256"
crypto.jwt.algorithm_from_name(name: string) -> enum JwsAlgorithm // throws JwtException
```

| algorithm | key | |
|---|---|---|
| `HS256`, `HS512` | `oct` secret | HMAC; at least 32 bytes for `HS256`, 64 for `HS512` |
| `RS256`, `RS384`, `RS512` | RSA, 2048 bits or more | PKCS#1 v1.5 |
| `PS256`, `PS384`, `PS512` | RSA, 2048 bits or more | PSS |
| `ES256`, `ES384`, `ES512` | EC on P-256, P-384, P-521 | ECDSA |
| `EdDSA` | `OKP` Ed25519 | RFC 8037 |

There is no `none`: an unsigned token is never accepted.

`JwsAlgorithm` is `Equatable` ([138.12](138-interfaces.md#13812-the-interfaces-of-the-kernel)):
a list of algorithms is searched with `contains` and `index_of`.

## 136.2 Keys

A `Jwk` is built from a key of the other crypto modules, from a secret, or from its
JSON form; `to_json` writes it back, its private members only when asked.

```koloq no-check
Jwk.from_public_der(der: array<uint8>, kid: string) -> Jwk    // SPKI DER (crypto.pkey)
Jwk.from_private_der(der: array<uint8>, kid: string) -> Jwk   // PKCS#8 DER (crypto.pkey)
Jwk.from_ed25519(private_key: array<uint8>, kid: string) -> Jwk
Jwk.from_ed25519_public(public_key: array<uint8>, kid: string) -> Jwk
Jwk.from_secret(secret: array<uint8>, kid: string) -> Jwk
Jwk.from_json(value: encoding.json.JsonValue) -> Jwk
Jwk.parse(json: string) -> Jwk

fn kty() -> string            // "RSA", "EC", "OKP", "oct"
fn curve() -> string          // "P-256", "Ed25519"… or ""
fn kid() -> string
fn algorithm() -> string      // its "alg", or ""
fn key_use() -> string        // its "use", or ""
fn restrict_to(alg: enum JwsAlgorithm) var
fn set_use(key_use: string) var
fn is_private() -> bool
fn public_der() -> array<uint8>     // for crypto.pkey
fn private_der() -> array<uint8>
fn to_json(include_private: bool) -> encoding.json.JsonValue
fn thumbprint() -> string     // RFC 7638
```

The key of RFC 8037's examples, an Ed25519 key in its JSON form:

```koloq
var key : crypto.jwt.Jwk = crypto.jwt.Jwk.parse(
    "{{\"kty\":\"OKP\",\"crv\":\"Ed25519\",\"kid\":\"key-1\"," +
    "\"d\":\"nWGxne_9WmC6hEr0kuwsxERJxWl7MmkZcDusAxyuf2A\"," +
    "\"x\":\"11qYAYKxCrfVS_7TyWQHOg7hcvPapiMlrwIaaPcHURo\"}}")
io.println(key.kty() + " " + key.curve() + " " + key.kid())   // OKP Ed25519 key-1
io.println(key.thumbprint())   // kPrK_qmxVWaYVA9wwBF6Iuo3vVzz7TxHCTwXBygrS4k
io.println(encoding.json.stringify(key.to_json(false)))
// {"kty":"OKP","kid":"key-1","crv":"Ed25519","x":"11qYAYKxCrfVS_7TyWQHOg7hcvPapiMlrwIaaPcHURo"}
```

A fresh key from [`crypto.pkey`](113-crypto.pkey.md) works the same way; the
thumbprint makes a good `kid`:

```koloq
var pair : struct crypto.pkey.KeyPair = crypto.pkey.generate_ec(crypto.pkey.EcCurve.P256)
var ec : crypto.jwt.Jwk = crypto.jwt.Jwk.from_private_der(pair.private_key, "")
io.println(ec.kty() + " " + ec.curve() + ", private {ec.is_private()}")   // EC P-256, private true
```

The thumbprint is the same for a key and its public half, whatever their `kid`.

## 136.3 Key Sets

A `JwkSet` holds the keys a verifier trusts: what an issuer publishes at its
`jwks_uri`, read once and kept.

```koloq no-check
JwkSet()                                  // empty
JwkSet.parse(json: string) -> JwkSet      // {"keys": [...]}
JwkSet.from_json(value: encoding.json.JsonValue) -> JwkSet
fn add(key: Jwk) var
fn len() -> int32
fn keys() -> array<Jwk>
fn find(kid: string) -> array<Jwk>
fn to_json(include_private: bool) -> encoding.json.JsonValue
```

```koloq
var keys : crypto.jwt.JwkSet = crypto.jwt.JwkSet()
keys.add(key)
var published : string = encoding.json.stringify(keys.to_json(false))
var trusted : crypto.jwt.JwkSet = crypto.jwt.JwkSet.parse(published)
var first : crypto.jwt.Jwk = trusted.keys()[0]
io.println("{trusted.len()} key, private {first.is_private()}")   // 1 key, private false
```

A key of a type or curve the module does not support (X25519, X448, `P-192`…), or a
malformed one, is left out of a parsed set, as RFC 7517 asks: one key the module
cannot read does not hide the others.

## 136.4 Signing and Verifying (JWS)

```koloq no-check
crypto.jwt.sign(payload: array<uint8>, key: Jwk, alg: enum JwsAlgorithm) -> string
crypto.jwt.sign_with_header(payload: array<uint8>, key: Jwk, alg: enum JwsAlgorithm,
                            header: encoding.json.JsonValue) -> string
crypto.jwt.verify(token: string, keys: JwkSet, allowed: array<enum JwsAlgorithm>) -> Jws

class Jws {
    fn header() -> encoding.json.JsonValue
    fn payload() -> array<uint8>
    fn payload_text() -> string
    fn algorithm() -> enum JwsAlgorithm
    fn key_id() -> string
}
```

`sign` writes the header `alg`, and `kid` when the key has one. `verify` takes the
algorithms the caller accepts: there is no default.

```koloq
var message : string = "Example of Ed25519 signing"
var token : string = crypto.jwt.sign(message.bytes(), key, crypto.jwt.JwsAlgorithm.EdDSA)
var jws : crypto.jwt.Jws = crypto.jwt.verify(token, trusted, [crypto.jwt.JwsAlgorithm.EdDSA])
io.println(jws.payload_text() + ", key " + jws.key_id())   // Example of Ed25519 signing, key key-1
```

What `verify` checks:

- the token has three parts in base64url without padding, and a JSON header;
- the header's `alg` is one of `allowed`;
- a key of the set **suits** it: the right type (an `HS256` token is never checked
  with an RSA public key used as a secret, the classic algorithm confusion), the
  right curve, the key's own `alg` if it has one. With a `kid` in the header, only
  the keys with that `kid` are tried;
- the header has no `crit`: no extension is supported, so a token that declares one
  critical is refused;
- the signature verifies.

`jku`, `x5u`, `jwk` and `x5c` in the header are **ignored**: the key always comes
from the caller's set, never from the token.

```koloq
try {
    _ = crypto.jwt.verify(token, trusted, [crypto.jwt.JwsAlgorithm.ES256])
} catch (e : crypto.jwt.JwtException) {
    io.println(e.message)   // algorithm EdDSA not accepted
}
```

## 136.5 JSON Web Tokens

```koloq no-check
crypto.jwt.encode(claims: encoding.json.JsonValue, key: Jwk, alg: enum JwsAlgorithm) -> string
crypto.jwt.decode_and_verify(token: string, keys: JwkSet, rules: JwtRules) -> Jwt
crypto.jwt.decode_unverified(token: string) -> encoding.json.JsonValue   // debugging only

class JwtRules {
    fn init(issuer: string, audience: string, algorithms: array<enum JwsAlgorithm>)
    fn set_leeway(seconds: int64) var         // 60 by default
    fn require_claim(name: string) var
    fn require_type(typ: string) var          // "at+jwt" (RFC 9068)
    fn set_time(unix_seconds: int64) var      // a fixed instant; 0 = the clock
}

class Jwt {
    fn claims() -> encoding.json.JsonValue
    fn header() -> encoding.json.JsonValue
    fn algorithm() -> enum JwsAlgorithm
    fn key_id() -> string
    fn subject() -> string
    fn issuer() -> string
    fn token_id() -> string
    fn audiences() -> array<string>
    fn expires_at() -> int64          // seconds since the Unix epoch
    fn issued_at() -> int64
    fn not_before() -> int64
    fn scopes() -> array<string>      // "scope" (space-separated) or "scp"
    fn has_scope(scope: string) -> bool
}
```

`encode` signs a set of claims with the header `typ: JWT`. `decode_and_verify`
verifies the signature with `rules`' algorithms, then the claims:

- `exp` is required and must not be past;
- `nbf` and `iat`, when present, must not be in the future;
- `iss` must be the rules' issuer, and `aud` (a string or an array) must hold the
  rules' audience;
- the required claims are present, and the header's `typ` is the required type.

The times are compared with a tolerance of 60 seconds (`set_leeway`). The issuer
and the audience are parameters of `JwtRules`' constructor: a verifier cannot
forget them.

```koloq
var now : int64 = 1800000000
var claims : encoding.json.JsonValue = encoding.json.json_object()
claims.set("iss", encoding.json.json_string("https://id.example.com"))
claims.set("sub", encoding.json.json_string("alice"))
claims.set("aud", encoding.json.json_string("https://api.example.com"))
claims.set("exp", encoding.json.json_int(now + 900))
claims.set("scope", encoding.json.json_string("orders:read profile"))
var jwt_token : string = crypto.jwt.encode(claims, key, crypto.jwt.JwsAlgorithm.EdDSA)

var rules : crypto.jwt.JwtRules = crypto.jwt.JwtRules("https://id.example.com",
    "https://api.example.com", [crypto.jwt.JwsAlgorithm.EdDSA, crypto.jwt.JwsAlgorithm.ES256])
rules.set_time(now)
var jwt : crypto.jwt.Jwt = crypto.jwt.decode_and_verify(jwt_token, trusted, rules)
io.println(jwt.subject() + " " + jwt.scopes().join(","))   // alice orders:read,profile
io.println("{jwt.has_scope(\"orders:write\")}")   // false
```

`set_time` fixes the instant the times are checked against: for tests, and to
replay a token as it was. A server leaves it alone, so the clock is read for each
token.

```koloq
rules.set_time(now + 3600)
try {
    _ = crypto.jwt.decode_and_verify(jwt_token, trusted, rules)
} catch (e : crypto.jwt.JwtException) {
    io.println(e.message)   // the token has expired
}
```

`decode_unverified` reads the claims without checking anything, for a log or a
debugger, never to decide what a caller may do.

## 136.6 An API's Check, Step by Step

What an API does with the `Authorization` header of each request, answering as
RFC 6750 asks (`401` without a valid token, `403` when a scope is missing):

```koloq
fn answer(authorization : string, scope : string, keys : crypto.jwt.JwkSet,
          rules : crypto.jwt.JwtRules) -> string {
    if not authorization.starts_with("Bearer ") {
        return "401"
    }
    try {
        var jwt : crypto.jwt.Jwt = crypto.jwt.decode_and_verify(
            authorization.substring(7, authorization.len()), keys, rules)
        if not jwt.has_scope(scope) {
            return "403"
        }
        return "200 " + jwt.subject()
    } catch (e : crypto.jwt.JwtException) {
        return "401"
    }
}
rules.set_time(now)
io.println(answer("Bearer " + jwt_token, "orders:read", trusted, rules))    // 200 alice
io.println(answer("Bearer " + jwt_token, "orders:write", trusted, rules))   // 403
```

The keys are read once (at start-up, or from the issuer's `jwks_uri`, see
[`net.http`](80-net.http.md)) and kept; when a token arrives with a `kid` the set
does not know, the issuer has rotated its keys: read the set again.

## 136.7 Limitations

- **No JWE** (encrypted tokens), no JSON form of JWS, no `HS384`.
- RSA keys under 2048 bits and HMAC secrets shorter than their hash are refused,
  for signing and for verifying.
- An EC key is on P-256, P-384 or P-521, uncompressed; an `OKP` key is Ed25519.
- A private RSA key in JSON needs all its members (`d`, `p`, `q`, `dp`, `dq`, `qi`):
  one with `d` alone is refused.
- No `crit` extension is supported (`b64: false` among them).
- The time claims are whole seconds; a fraction is dropped.
- Fetching a key set over the network is the caller's (`net.http`); the OAuth flows
  that obtain tokens are not here.

---

## Example Demonstrator

A complete, runnable demonstrator program is available in [`doc/lang/demo/crypto_jwt/`](../demo/crypto_jwt/):
- [`main.kq`](../demo/crypto_jwt/src/main.kq)
- [`README.md`](../demo/crypto_jwt/README.md)

---

Continue to [`net.oauth`](137-net.oauth.md).
