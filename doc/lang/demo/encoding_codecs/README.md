# Koloq Standard Library Demo: `encoding.codecs`

This demonstration highlights the **`encoding.codecs`** standard library module in Koloq, providing pure Koloq binary-to-text transcoding for Base64, Base32, and Hexadecimal formats.

---

## Features Covered

1. **Base64 (RFC 4648)**:
   - Standard Base64 encoding with padding (`base64_encode()`).
   - URL-safe Base64 encoding without padding (`base64_encode_url()`).
   - Reversible decoding to byte arrays (`base64_decode()`).
2. **Hexadecimal Encoding**:
   - Lowercase hex representation (`hex_encode()`).
   - Uppercase hex representation (`hex_encode_upper()`).
   - Strict decoding (`hex_decode()`).
3. **Base32 & Base32-Hex**:
   - Standard RFC 4648 §6 alphabet (`base32_encode()`, `base32_decode()`).
   - Extended-hex alphabet (`base32hex_encode()`, `base32hex_decode()`) preserving byte sort order (as used in DNSSEC NSEC3).
4. **Error Handling**:
   - Catching `EncodingException` on malformed Base64 inputs and odd-length or invalid hex strings.

---

## Building and Running

This demo is a package of the demos workspace (see [the demos README](../README.md#running-the-demos)).
With the Koloq environment initialized, from this directory:

```bash
koloq run
```

or from `doc/lang/demo/`: `koloq run -p encoding_codecs_demo`. koloq builds the demo (and what it depends on)
into `doc/lang/demo/target/debug/`, then runs it.

