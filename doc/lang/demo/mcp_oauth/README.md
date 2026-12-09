# An MCP server protected by OAuth 2.1, and an assistant that signs in (`mcp`, `net.oauth`)

A files server over HTTP answers only the people its identity provider has signed in,
as the MCP authorization specification (revision 2026-07-28) asks. An assistant finds
the identity provider from the server itself, signs its user in with the browser, and
calls the tools.

## What it shows

1. **The protected server**: `Server.bind_http` with a `net.oauth.TokenVerifier` and the
   server's metadata document (RFC 9728, served at
   `/.well-known/oauth-protected-resource/mcp`):
   - every request needs `files:read`;
   - `write_file` needs `files:write` (`require_scopes`);
   - a tool reads who calls with `mcp.access_grant(args)`.
2. **The assistant signs in**:
   - a request without a token gets `401` and its challenge
     (`WWW-Authenticate: Bearer resource_metadata="…", scope="files:read"`);
   - `mcp.discover_auth` reads the server's metadata, then the identity provider's,
     and takes the scopes of the challenge;
   - `mcp.authorize` signs the user in with the browser: PKCE, the provider's answer
     checked (`iss`), the token asked for this server only (`resource`);
   - `HttpTransport` with the `TokenSource` sends the token with every message.
3. **A tool that needs more**: the server answers `403 insufficient_scope`; the
   transport signs the user in again for both scopes (`TokenSource.step_up`), sends the
   call again, and the application is told of the new token (`on_refresh`), to keep it.
4. **A token meant for another server is refused** (`invalid_token`, unexpected
   audience): a server never accepts, nor passes on, a token that was not issued for it.

## Building and Running

This demo is a package of the demos workspace (see [the demos README](../README.md#running-the-demos)).
With the Koloq environment initialized, from this directory:

```bash
koloq run
```

or from `doc/lang/demo/`: `koloq run -p mcp_oauth_demo`. koloq builds the demo (and what it depends on)
into `doc/lang/demo/target/debug/`, then runs it.

Run as it is, the demo plays every part in one process, on `127.0.0.1`: a small
identity provider that signs everyone in as alice, the files server, the assistant,
and the browser alice signs in with. The ports change from run to run; the output
does not.

**With a real identity provider** (Keycloak, Entra ID, Auth0…), serve the files server.
`OAUTH_ISSUER` is the provider's issuer URL; `MCP_RESOURCE` is the audience the
provider puts in the tokens for this server (by default `http://127.0.0.1:<port>/mcp`):

```bash
OAUTH_ISSUER=https://id.example.com/realms/demo koloq run -- --serve 8765
```

and sign in to it, or to any protected MCP server, with a client registered at its
provider (a public client: the browser comes back to `http://127.0.0.1:<port>/callback`;
a confidential one also sets `OAUTH_CLIENT_SECRET`):

```bash
koloq run -- --connect http://127.0.0.1:8765/mcp my-assistant
```

A provider must announce PKCE (`code_challenge_methods_supported` with `S256`), or the
client refuses to sign in.
