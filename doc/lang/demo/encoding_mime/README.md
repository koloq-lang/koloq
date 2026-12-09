# Koloq Standard Library Demo: `encoding.mime`

This demonstration highlights the **`encoding.mime`** standard library module in Koloq, providing a pure Koloq, deterministic MIME media-type registry for static web assets, content negotiation, and reverse extension mapping.

---

## Features Covered

1. **Path-Based MIME Resolution**:
   - Inferring media types from file paths using `encoding.mime.type_for_path(path)`.
   - Handling unknown extensions safely with `encoding.mime.type_for_path_or_default(path)` returning `OCTET_STREAM`.
2. **Text vs Binary Classification**:
   - Determining whether a content type denotes text (`is_text()`), enabling conditional appending of `; charset=utf-8` to HTTP headers.
3. **Extension Normalization**:
   - Case-insensitive lookups with optional leading dots (`.png` vs `PNG`).
4. **Reverse Lookup**:
   - Mapping MIME types back to canonical file extensions via `extension_for_type()`, automatically stripping parameter suffixes like `; charset=...`.

---

## Building and Running

This demo is a package of the demos workspace (see [the demos README](../README.md#running-the-demos)).
With the Koloq environment initialized, from this directory:

```bash
koloq run
```

or from `doc/lang/demo/`: `koloq run -p encoding_mime_demo`. koloq builds the demo (and what it depends on)
into `doc/lang/demo/target/debug/`, then runs it.

