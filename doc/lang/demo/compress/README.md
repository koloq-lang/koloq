# Data Compression & Archive Packaging (`compress`)

A comprehensive demonstration of stream and buffer data compression (Gzip, Zlib, Deflate) and archive manipulation (Zip and Unix Tar) in Koloq.

## Features Covered

1. **Buffer Codecs**:
   - Compressing byte buffers with `compress.gzip_compress()`, `compress.zlib_compress()`, and `compress.deflate_compress()`.
   - Lossless decompression with `gzip_decompress()`, `zlib_decompress()`, and `deflate_decompress()`.
2. **Tuning Compression Levels**: Using `compress.Level` (`NONE`, `FAST`, `DEFAULT`, `BEST`) and measuring payload size reduction ratios.
3. **Zip Archive Management (`ZipWriter` & `ZipReader`)**:
   - Programmatically adding files with nested paths (`etc/config.json`, `bin/magic.bin`).
   - Controlling per-file compression levels (Deflate vs Stored mode).
   - Reading archives, iterating on `ArchiveEntry` metadata (`name`, `size`, `is_dir`), and extracting entry bytes.
4. **Batch Archive Shortcuts**: Generating archives from file arrays with `compress.zip_create()` and unpacking entire trees with `compress.zip_extract_all()`.
5. **Unix Tar Packaging (`TarWriter` & `TarReader`)**: Creating POSIX tarballs and extracting archived files.

## Building and Running

This demo is a package of the demos workspace (see [the demos README](../README.md#running-the-demos)).
With the Koloq environment initialized, from this directory:

```bash
koloq run
```

or from `doc/lang/demo/`: `koloq run -p compress_demo`. koloq builds the demo (and what it depends on)
into `doc/lang/demo/target/debug/`, then runs it.

