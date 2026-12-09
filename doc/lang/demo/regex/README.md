# Koloq Standard Library Demo: `regex`

This demonstration highlights the **`regex`** standard library module in Koloq, implementing pattern compilation, named and numbered capture groups, pattern substitutions (`replace_all`), tokenizing (`split`), and error handling.

---

## Features Covered

1. **Pattern Compilation & Quantifiers**:
   - Compiling reusable regular expressions with `regex.compile(pattern)`.
   - Handling curly brace quantifiers in Koloq string literals via doubled braces (`"\\d{{1,3}}"`).
2. **Named & Numbered Capture Groups (`Match`)**:
   - Querying named groups: `match.group_name("ip")`.
   - Querying numbered capture groups: `match.group(1)`.
   - Inspecting match boundaries: `.start()`, `.end()`, `.text()`, and existence via `.found()`.
3. **Sensitive Data Masking**:
   - Replacing email addresses using group references (`***@\\g<domain>`).
   - Redacting credit card numbers while preserving the last 4 digits via numbered backreferences (`XXXX-XXXX-XXXX-\\1`).
4. **Pattern-Based Tokenization**:
   - Splitting strings across multi-character regex delimiters using `regex.split()`.
5. **Validation & Error Handling**:
   - Raising and catching `RegexException` on malformed regular expression syntax (e.g. unclosed parenthesis).

---

## Building and Running

This demo is a package of the demos workspace (see [the demos README](../README.md#running-the-demos)).
With the Koloq environment initialized, from this directory:

```bash
koloq run
```

or from `doc/lang/demo/`: `koloq run -p regex_demo`. koloq builds the demo (and what it depends on)
into `doc/lang/demo/target/debug/`, then runs it.

