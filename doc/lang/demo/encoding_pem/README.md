# Koloq Standard Library Demo: `encoding.pem`

This demonstration highlights the **`encoding.pem`** standard library module in Koloq, providing RFC 7468 PEM container encoding, block decoding, multi-certificate bundle traversal, and header inventory.

---

## Features Covered

1. **PEM Armor Encoding (`encode`, `encode_block`)**:
   - Wrapping raw binary payloads (DER bytes) with custom type labels (`BEGIN ...` / `END ...`).
   - Automatically splitting Base64 bodies to standard 64-character line widths.
2. **Fast Label Inventory (`labels`)**:
   - Inspecting all block labels within a bundle without decoding the Base64 bodies.
3. **Sequential Bundle Traversal (`PemReader`)**:
   - Iterating over multi-block PEM containers (certificate chains, private key + cert pairs) via `has_next()` and `next()`.
   - Accessing decoded DER byte buffers in each `PemBlock`.
4. **Targeted Block Retrieval (`decode_label`)**:
   - Finding and decoding the first block matching an explicit label (e.g. `"CERTIFICATE"`).
5. **Strict Validation & Error Handling**:
   - Raising and catching `PemException` on malformed blocks, unclosed headers, or mismatched `END` markers.

---

## Building and Running

This demo is a package of the demos workspace (see [the demos README](../README.md#running-the-demos)).
With the Koloq environment initialized, from this directory:

```bash
koloq run
```

or from `doc/lang/demo/`: `koloq run -p encoding_pem_demo`. koloq builds the demo (and what it depends on)
into `doc/lang/demo/target/debug/`, then runs it.

