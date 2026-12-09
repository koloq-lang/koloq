# Koloq Standard Library Demo: `text`

This demonstration highlights the **`text`** standard library module in Koloq, providing high-performance string accumulation via `StringBuilder`, native UTF-8 encoding and validation, Unicode-aware string measurements, and paragraph layout extensions (`wrap`, `fill`, `indent`, `dedent`, `shorten`).

---

## Features Covered

1. **Incremental String Assembly (`StringBuilder`)**:
   - Constructing text without quadratic string concatenation overhead.
   - Appending substrings and lines (`append()`, `append_line()`).
   - Querying accumulated code-point length with `.len()`.
2. **String Measurement & Casing**:
   - Distinct byte vs code-point measurements: `.byte_len()` (UTF-8 bytes) vs `.rune_len()` (Unicode characters).
   - Case transformations: `.title_case()`, `.capitalize()`, `.swap_case()`.
3. **UTF-8 Codec & Validation**:
   - Encoding strings to raw byte arrays: `str.encode_utf8()`.
   - Decoding byte arrays to strings: `bytes.from_utf8()`.
   - Validating byte stream integrity: `bytes.is_valid_utf8()`.
   - Raising and catching `TextException` on malformed UTF-8 byte sequences.
4. **Paragraph Layout Engine**:
   - Word wrapping to target column widths: `str.wrap(width)` and `str.fill(width)`.
   - Adding uniform line indentation: `str.indent(prefix)`.
   - Truncating text at word boundaries with custom ellipsis: `str.shorten(width, placeholder)`.

---

## Building and Running

This demo is a package of the demos workspace (see [the demos README](../README.md#running-the-demos)).
With the Koloq environment initialized, from this directory:

```bash
koloq run
```

or from `doc/lang/demo/`: `koloq run -p text_demo`. koloq builds the demo (and what it depends on)
into `doc/lang/demo/target/debug/`, then runs it.

