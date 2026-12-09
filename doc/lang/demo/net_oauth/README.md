# An API protected by OAuth 2.1 access tokens, and a client that signs in (`net.oauth`)

The orders API of a shop accepts the access tokens its identity provider issues,
as OAuth 2.1 asks of a *resource server*.

## What it shows

1. **The resource's metadata** (RFC 9728): the API serves, at its well-known
   address (`metadata_url`), the document that names the authorization server
   whose tokens it accepts and the scopes it understands
   (`protected_resource_metadata`).
2. **A `TokenVerifier` kept in an actor**: it holds the provider's keys between
   requests; the HTTP server runs its handlers concurrently, so they ask the
   actor (`await gate.check(...)`), which checks one token at a time.
3. **Each route with its scope**: `GET /api/orders` needs `orders:read`,
   `POST /api/orders` needs `orders:write`.
4. **The answers of RFC 6750** (`error_response`): `401` with
   `WWW-Authenticate: Bearer resource_metadata="…"` without a token; `401
   invalid_token` for an expired token or one meant for another API; `403
   insufficient_scope` with the scope missing; `400 invalid_request` for
   credentials that are not a bearer token.

## Building and Running

This demo is a package of the demos workspace (see [the demos README](../README.md#running-the-demos)).
With the Koloq environment initialized, from this directory:

```bash
koloq run
```

or from `doc/lang/demo/`: `koloq run -p net_oauth_demo`. koloq builds the demo (and what it depends on)
into `doc/lang/demo/target/debug/`, then runs it.

Run as it is, the demo sends its own requests to its handlers, with the
provider's key given to the verifier and a fixed clock: no network, the same
output every run. To serve the routes over HTTP:

```bash
koloq run -- --serve 8080
curl -i http://127.0.0.1:8080/api/orders
```

With `OAUTH_ISSUER` set to your provider's issuer URL (Keycloak, Auth0, Entra
ID…), the verifier finds the provider's keys through its metadata instead; set
`RESOURCE` in the source to the audience your provider puts in its tokens.

**The client side**: `--sign-in <issuer> <client id>` signs a user in with a device
code (RFC 8628), as a command-line tool would: it prints the address and the code to
type there, waits until the user has signed in, then prints the token as JSON (the
application's to keep; `net.oauth` stores nothing).

```bash
koloq run -- --sign-in https://id.example.com my-cli-client
```
