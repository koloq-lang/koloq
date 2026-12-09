# Access tokens between an identity service and an API (`crypto.jwt`)

An identity service signs access tokens; an API checks them on every request. The
two halves of what OAuth 2.1 asks of a resource server, without the network: the
key set and the tokens are passed in memory here, where a real system sends the
set over HTTPS (the issuer's `jwks_uri`) and the token in an `Authorization` header.

## What it shows

1. **Publishing keys**: the service holds an Ed25519 private key with a `kid`, and
   publishes its public half as a JWK set (`JwkSet.to_json(false)`, no private
   member), with the key's RFC 7638 thumbprint.
2. **Issuing an access token** (RFC 9068): issuer, subject, audience, issue and
   expiry times, scopes, signed `EdDSA` with header `typ: at+jwt`
   (`sign_with_header`); its claims read without checking, as a log would
   (`decode_unverified`).
3. **Checking each request** with `JwtRules` (issuer, audience, accepted
   algorithms, the `at+jwt` type) and `decode_and_verify`, then the scope the
   route needs (`Jwt.has_scope`), answering as RFC 6750 asks:
   - `200` for a valid token with the scope;
   - `403 insufficient_scope` for a valid token without it;
   - `401` with no token, an expired token, a token for another service, claims
     changed under a valid signature, and a token signed with a secret of the
     attacker's own (`HS256`, not an algorithm the API accepts).
4. **Key rotation**: the service adds a key; the API refuses the new tokens
   until it reloads the set, then accepts both the new and the old key's tokens.

The keys are fixed and the API's clock is set to a fixed instant
(`JwtRules.set_time`), so the output is the same on every run; a real API leaves
the clock alone.

## Building and Running

This demo is a package of the demos workspace (see [the demos README](../README.md#running-the-demos)).
With the Koloq environment initialized, from this directory:

```bash
koloq run
```

or from `doc/lang/demo/`: `koloq run -p crypto_jwt_demo`. koloq builds the demo (and what it depends on)
into `doc/lang/demo/target/debug/`, then runs it.
