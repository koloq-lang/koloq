# Koloq Standard Library Demo: `encoding.ini`

This demonstration highlights the **`encoding.ini`** standard library module in Koloq, providing parsing and stringification for INI configurations using a unified `TomlValue` AST table representation.

---

## Features Covered

1. **INI Parsing (`encoding.ini.parse`)**:
   - Parsing comments (`#` and `;`), sections (`[section]`), and `key = value` pairs.
   - Stripping surrounding quotes automatically with the default dialect.
2. **AST Representation**:
   - Sharing representation with `encoding.toml.TomlValue` for zero-conversion interop with TOML configuration loaders.
   - Accessing section sub-tables and retrieving string values (`as_string()`).
3. **AST Mutation**:
   - Modifying existing settings dynamically.
   - Creating and attaching new sections (`root.set("cache", cache_table)`).
4. **Serialization (`encoding.ini.stringify`)**:
   - Exporting the AST back into clean, formatted INI text.
5. **Error Handling**:
   - Raising and catching `IniException` on syntax errors (unclosed brackets, invalid lines).

---

## Building and Running

This demo is a package of the demos workspace (see [the demos README](../README.md#running-the-demos)).
With the Koloq environment initialized, from this directory:

```bash
koloq run
```

or from `doc/lang/demo/`: `koloq run -p encoding_ini_demo`. koloq builds the demo (and what it depends on)
into `doc/lang/demo/target/debug/`, then runs it.

