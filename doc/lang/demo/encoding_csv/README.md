# Koloq Standard Library Demo: `encoding.csv`

This demonstration highlights the **`encoding.csv`** standard library module in Koloq, providing RFC 4180 CSV parsing, custom dialects, column lookups, and formatted serialization.

---

## Features Covered

1. **Configurable Dialect (`Dialect`)**:
   - Setting custom delimiters (comma `,`, semicolon `;`).
   - Enabling header row binding (`has_header = true`).
   - Automatic whitespace trimming (`trim = true`).
2. **Parsing & Records (`Record`)**:
   - One-shot parsing from string content via `encoding.csv.parse()`.
   - Handling embedded commas in quoted fields.
   - Querying named columns with `.get(column_name)`.
3. **Formatted Serialization**:
   - Re-exporting filtered record sets using `encoding.csv.format()`.
   - Changing dialects dynamically (e.g. converting US comma-separated CSV into EU semicolon-separated CSV).
4. **Validation & Error Handling**:
   - Raising and catching `CsvException` for unclosed quoted fields or syntax corruptions.

---

## Building and Running

This demo is a package of the demos workspace (see [the demos README](../README.md#running-the-demos)).
With the Koloq environment initialized, from this directory:

```bash
koloq run
```

or from `doc/lang/demo/`: `koloq run -p encoding_csv_demo`. koloq builds the demo (and what it depends on)
into `doc/lang/demo/target/debug/`, then runs it.

