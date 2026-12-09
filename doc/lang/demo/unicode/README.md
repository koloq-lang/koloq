# Koloq Standard Library Demo: `unicode`

This demonstration highlights the **`unicode`** standard library module in Koloq, providing Unicode Standard Annex 15 normalization, UAX 29 extended grapheme cluster segmentation, general category lookups, official name resolution, and terminal display width calculations.

---

## Features Covered

1. **Unicode Normalization (UAX 15)**:
   - Comparing precomposed characters with decomposed combining sequences.
   - Normalizing to canonical forms (`NFC`, `NFD`, `NFKC`, `NFKD`).
   - String extension methods: `str.to_nfc()`, `str.to_nfd()`, `str.is_nfc()`.
2. **Character Properties & General Categories**:
   - Decomposing text into code points (`unicode.code_points()`).
   - Querying categories: `unicode.category(cp)` returning `"Lu"`, `"Ll"`, `"Nd"`, `"Zs"`, `"Sc"`, etc.
   - Predicates: `is_letter()`, `is_decimal()`, `is_whitespace()`.
3. **Official Unicode Name Resolution**:
   - Querying character names via `unicode.name_of(code_point)`.
   - Reverse lookups by name with `unicode.code_point_of(name)` (e.g. `"ROCKET"` -> `U+1F680`).
   - Catching `UnicodeException` on unassigned or invalid character names.
4. **Grapheme Clusters & Terminal Display Width (UAX 29)**:
   - Segmenting text into user-perceived characters via `unicode.graphemes(str)`.
   - Querying cluster count via `unicode.grapheme_len(str)`.
   - Calculating terminal column width with `unicode.grapheme_width(cluster)` (handling width 2 for CJK ideographs and emoji sequences, width 1 for Latin characters).

---

## Building and Running

This demo is a package of the demos workspace (see [the demos README](../README.md#running-the-demos)).
With the Koloq environment initialized, from this directory:

```bash
koloq run
```

or from `doc/lang/demo/`: `koloq run -p unicode_demo`. koloq builds the demo (and what it depends on)
into `doc/lang/demo/target/debug/`, then runs it.

