# Koloq Standard Library Demo: `encoding.toml`

This demonstration highlights the **`encoding.toml`** standard library module in Koloq, implementing TOML v1.0.0 parsing, AST tree inspection, programmatic manipulation, and round-trip serialization.

---

## Features Covered

1. **TOML v1.0.0 Parsing (`encoding.toml.parse`)**:
   - Parsing standard TOML documents with comments, header sections (`[section]`), key-value bindings, arrays, and nested tables.
2. **AST Tree Navigation (`TomlValue`)**:
   - Querying sub-tables via `v[section_name]` (or `.get(section_name)`).
   - Accessing typed scalars: `.as_string()`, `.as_int()`, `.as_float()`, `.as_bool()`.
   - Iterating over array elements with `v[index]` (or `.at(index)`) and table keys via `.keys()`.
3. **AST Tree Mutation & Construction**:
   - Overwriting existing values with `.set(key, val)`.
   - Creating new tables with `encoding.toml.toml_table()` and primitive node factories (`toml_string`, `toml_int`, `toml_bool`, etc.).
4. **Serialization (`encoding.toml.stringify`)**:
   - Re-serializing the modified tree back to valid TOML text with automatic `[section]` headers.
5. **Positions**:
   - Where a key is written (`key_line`, `key_column`) and where a value starts (`line`, `column`).
6. **Date-Time Forms**:
   - A local date, a local date-time, an offset date-time and a local time written back as they were read (an offset date-time's `Z` comes back as `+00:00`).
7. **Validation & Error Handling**:
   - Catching a `TomlException` and reading where the error is (`line`, `column`, and its message).

---

## Building and Running

This demo is a package of the demos workspace (see [the demos README](../README.md#running-the-demos)).
With the Koloq environment initialized, from this directory:

```bash
koloq run
```

or from `doc/lang/demo/`: `koloq run -p encoding_toml_demo`. koloq builds the demo (and what it depends on)
into `doc/lang/demo/target/debug/`, then runs it.

