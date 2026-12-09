# Koloq Standard Library Demo: `bytes`

This demonstration highlights the **`bytes`** standard library module in Koloq, implementing growable FIFO byte buffers (`bytes.Buffer`), sub-sequence search, replacement, splitting, and a canonical two-column binary hexdump viewer.

---

## Features Covered

1. **Growable FIFO Buffer (`bytes.Buffer`)**:
   - Appending single bytes (`write_byte`), byte arrays (`write_bytes`), and Latin-1 strings (`write_latin1`).
   - Draining bytes from the head (`read()`, `read_byte()`) with automatic FIFO compaction.
   - Compatibility with `io.stream.Writer`.
2. **Sub-sequence Operations**:
   - Matching prefixes and suffixes: `bytes.starts_with()`, `bytes.ends_with()`.
   - Counting occurrences of sub-sequences: `bytes.count()`.
   - Replacing byte patterns without regex overhead: `bytes.replace()`.
   - Streaming tokenization using `bytes.split()` returning a forward `Splitter` iterator.
3. **Trimming & Comparison**:
   - Stripping custom delimiter byte sets with `bytes.trim()`.
   - Lexicographic ordering with `bytes.compare()` returning `enum root.Ordering`.
   - Element-wise slice equality testing with `bytes.equal()`.
4. **Binary Hexdump Inspector**:
   - Printing 16-byte aligned binary rows with hexadecimal offsets, byte representations, and printable ASCII text.

---

## Building and Running

This demo is a package of the demos workspace (see [the demos README](../README.md#running-the-demos)).
With the Koloq environment initialized, from this directory:

```bash
koloq run
```

or from `doc/lang/demo/`: `koloq run -p bytes_demo`. koloq builds the demo (and what it depends on)
into `doc/lang/demo/target/debug/`, then runs it.

