# TLS Security, Context Configuration & Certificate Analysis (`net.tls`)

A comprehensive demonstration of Transport Layer Security (TLS) configuration, X.509 certificate parsing, hostname verification semantics, and exception hierarchies in Koloq.

## Features Covered

1. **Protocol Versions & Verification Enums**: `net.tls.TlsVersion` (`ANY`, `TLS_1_2`, `TLS_1_3`) and `net.tls.VerifyMode` (`NONE`, `OPTIONAL`, `REQUIRED`).
2. **TLS Context Customization**:
   - Initializing secure or testing contexts via `TlsContext.client_insecure()`.
   - Application-Layer Protocol Negotiation (`set_alpn_protocols`) for HTTP/2 (`h2`) and HTTP/1.1.
   - Enforcing minimum protocol version boundaries (`set_min_version`).
   - Selecting cryptographic cipher profiles (`set_ciphers`).
3. **X.509 Certificate Modeling**:
   - Inspecting Subject, Issuer, Common Name (CN), validity windows (`not_before`, `not_after`), serial numbers, and SHA-256 fingerprints.
   - Managing Subject Alternative Name (SAN) lists with `dns:` and `ip:` prefixes.
4. **RFC 6125 Hostname Verification**:
   - Exact CN and SAN matching.
   - Single-label wildcard matching (`*.services.koloq-cloud.net`).
   - Rejecting invalid multi-label wildcard expansions (`a.b.services...`) and bare domain matches.
   - Immediate rejection of domain impostors.
5. **TLS Exception Hierarchy**: Polymorphic error handling with `TlsVerificationException` and `TlsHandshakeException` caught through base `TlsException`.

## Building and Running

This demo is a package of the demos workspace (see [the demos README](../README.md#running-the-demos)).
With the Koloq environment initialized, from this directory:

```bash
koloq run
```

or from `doc/lang/demo/`: `koloq run -p net_tls_demo`. koloq builds the demo (and what it depends on)
into `doc/lang/demo/target/debug/`, then runs it.

