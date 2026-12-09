# Koloq Standard Library Demo: `encoding.yaml`

This demonstration highlights the **`encoding.yaml`** standard library module in Koloq, implementing a safe, deterministic YAML subset parser with multi-document streams (`---`), AST inspection, programmatic document generation, and serialization.

---

## Features Covered

1. **Safe YAML Subset Parsing (`encoding.yaml.parse`, `encoding.yaml.parse_all`)**:
   - Parsing single or multi-document streams (such as Kubernetes manifests).
   - Rejecting unsafe constructs (custom tags, code execution vectors) by design.
2. **AST Representation (`YamlValue`)**:
   - Node kind discrimination: `is_table()`, `is_array()`, `is_string()`, `is_int()`, `is_float()`, `is_bool()`, `is_null()`.
   - Accessing mappings via `v[key]` (or `.get(key)`) and checking key presence via `.has(key)`.
3. **Programmatic Document Construction**:
   - Instantiating nodes using factories: `yaml_table()`, `yaml_array()`, `yaml_string()`, `yaml_int()`, `yaml_bool()`.
   - Attaching structured fields and appending to document streams.
4. **Multi-Document Serialization**:
   - Serializing individual documents with `encoding.yaml.stringify(doc)`.
   - Exporting multi-document streams delimited by `---` with `encoding.yaml.stringify_all(docs)`.
5. **Syntax Validation & Error Handling**:
   - Raising and catching `YamlException` on invalid indentation (e.g. prohibited tab characters).

---

## Building and Running

This demo is a package of the demos workspace (see [the demos README](../README.md#running-the-demos)).
With the Koloq environment initialized, from this directory:

```bash
koloq run
```

or from `doc/lang/demo/`: `koloq run -p encoding_yaml_demo`. koloq builds the demo (and what it depends on)
into `doc/lang/demo/target/debug/`, then runs it.

