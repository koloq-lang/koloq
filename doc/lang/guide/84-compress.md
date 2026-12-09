# 84. `compress`

`compress` provides one-shot gzip/zlib/deflate compression (native) and zip/tar archive
reading and writing (pure Koloq, over the same natives).

```koloq
import compress
```

## 84.1 One-Shot Compression

```koloq no-check
export enum Level { NONE = 0, FAST = 1, DEFAULT = 6, BEST = 9 }

compress.gzip_compress(data: array<uint8,0>, level: int32 = 6) -> array<uint8, 0>
compress.gzip_decompress(data: array<uint8,0>) -> array<uint8, 0>
compress.zlib_compress(data, level = 6) -> array<uint8, 0> / zlib_decompress(data)
compress.deflate_compress(data, level = 6) -> array<uint8, 0> / deflate_decompress(data)
```

```koloq
var original : array<uint8, 0> = [104, 101, 108, 108, 111, 104, 101, 108, 108, 111]
var packed : array<uint8, 0> = compress.gzip_compress(original, cast<int32>(compress.Level.BEST))
var back : array<uint8, 0> = compress.gzip_decompress(packed)
```

`CompressException` (extends `Exception`, see [`root`](48-root.md)) signals an
out-of-range `level`, or a decompression failure (corrupt/truncated input — see §84.4).

## 84.2 Zip Archives

```koloq
import io
import io.file
import fs.temp

var dir : string = fs.temp.create_dir_path("zip_")
var body : string = "content"

using (zw = compress.ZipWriter.create(dir + "/out.zip")) {
    zw.add("hello.txt", body.bytes())
    // zw.add_file("data.bin", "/path/to/data.bin") adds a file from disk
}                                   // closed here: the archive is complete
```

The readers and writers of zip and tar archives, `TarStream`, `Inflater` and `InflateReader`
are `Closeable`: `using` closes them when its block is left, however it is left
([37.12](37-exceptions.md#3712-closing-a-resource-with-using)).

```koloq
var zr : compress.ZipReader = compress.ZipReader.open(dir + "/out.zip")
// or: compress.ZipReader.from_bytes(data)
for var e in zr.entries() {
    io.println("{e.name} {e.size} dir={e.is_dir}")      // hello.txt 7 dir=false
}
var content : array<uint8, 0> = zr.read("hello.txt")
zr.close()
```

`ArchiveEntry` (shared with `TarReader`): `name`, `size`, `is_dir`, `modified` (a
`time.WallTime`, always UTC — see §84.4).

An entry is dated with the current time, so two writes of the same files give two
archives that differ. To get the same bytes at every build (a release, a documentation
archive), give the entries a fixed time, in seconds since the Unix epoch (UTC):

```koloq
var fixed : compress.ZipWriter = compress.ZipWriter.create(dir + "/fixed.zip")
fixed.add("hello.txt", body.bytes(), modified=1700000000)
// fixed.add_file("data.bin", "/path/to/data.bin", modified=1700000000)
fixed.close()
```

`TarWriter.add` and `add_file` take the same `modified`. The default, `-1`, is the
current time. `ZipWriter.add(name, data, level = 6, modified = -1)` also takes the
compression level of the entry (0 to 9, as in 84.1).

Convenience one-shots: `compress.zip_extract_all(path, dest_dir)`,
`compress.zip_create(dest_path, files: array<string, 0>)`.

## 84.3 Tar Archives

Same shape as zip, `TarReader`/`TarWriter`:

```koloq
var tw : compress.TarWriter = compress.TarWriter.create(dir + "/out.tar")
tw.add("file.txt", body.bytes())
// tw.add_file("big.bin", "/path/to/big.bin") adds a file from disk
tw.close()
```

```koloq
var tr : compress.TarReader = compress.TarReader.open(dir + "/out.tar")
for var t in tr.entries() { io.println(t.name) }      // file.txt
var tar_content : array<uint8, 0> = tr.read("file.txt")
tr.close()
```

A large archive, or one that comes from elsewhere, is read **as a stream** with
`TarStream`: one entry after the other, its content by pieces, a `.tar.gz` decompressed
as it is read, within a limit:

```koloq
// a .tar.gz to read: the tar above, gzipped
io.file.write_bytes(dir + "/big.tar.gz", compress.gzip_compress(io.file.read_bytes(dir + "/out.tar")))
```

```koloq
var ts : compress.TarStream = compress.TarStream.open_gzip(dir + "/big.tar.gz", 4294967296)
while ts.next() {
    var entry : struct compress.ArchiveEntry = ts.entry()
    var piece : array<uint8> = ts.read_bytes(65536)
    while piece.len() > 0 {
        // ... write piece somewhere ...
        piece = ts.read_bytes(65536)
    }
}
ts.close()
```

`TarStream.open(path)` reads a plain `.tar` the same way. `next()` skips what is left of
the current entry. A name longer than 100 bytes is read
through the USTAR prefix, or whole from a pax `path` record; an entry that is neither a file nor a directory (a link, a
device) throws `CompressException`, as an archive cut short does.

## 84.4 Decompressing by Pieces, with a Limit

The one-shot functions hold the whole input and the whole output in memory, and nothing
bounds the output: a file of a few hundred KB can decompress to gigabytes. For a large
file, or one that comes from elsewhere, read it decompressed **by pieces**, with a
**limit**:

```koloq
var r : compress.InflateReader = compress.InflateReader.open(dir + "/big.tar.gz", compress.Format.GZIP, 1073741824)
var piece : array<uint8> = r.read_bytes(65536)
while piece.len() > 0 {
    // ... use piece ...
    piece = r.read_bytes(65536)
}
r.close()
```

The memory held is one piece of input, at most `max` bytes of output and zlib's window.
Past the limit (`-1`: none), `read_bytes` throws `CompressException` — "decompresses to
more than … bytes" — before the stream has been decompressed whole; a file cut short or
an invalid stream throw too. `produced()` gives the bytes returned so far. The format is
one of `compress.Format`: `GZIP`, `ZLIB`, `DEFLATE` (raw). `compress.Inflater(format)` is the layer beneath, for bytes
that do not come from a file: `inflate(input, max)` adds `input` to what it holds and
gives at most `max` bytes (an empty `input` drains it), `finished()` says the stream
ended. Both hold a native handle: `close()` them. Once closed, they refuse to be read
(`CompressException`: `the decompressor is closed`, `the reader is closed`; a
`TarStream`, `the tar stream is closed`); closing them again does nothing.

## 84.5 Limitations

- **A stream that decompresses to zero bytes is indistinguishable from a
  corrupt/truncated one**, for `gzip_decompress`/`zlib_decompress`/`deflate_decompress`
  — both throw `CompressException`. (`ZipReader.read` does not have this problem: it
  trusts the central directory's own recorded size instead of inferring success from
  the output.)
- **Entry names are UTF-8**, in zip and tar, as the system's `zip`, `unzip` and `tar`
  write and read them: a zip entry sets general-purpose flag bit 11 (0x0800); a tar
  name outside ASCII, or longer than 100 bytes, is also written whole in a pax `path`
  record (typeflag `x`) before its entry, so that every tar reads it as UTF-8 -- the
  `tar` of Windows reads a bare ustar name in its own code page; the name field keeps it
  cut to 100 bytes on a character boundary (`TarWriter` writes no USTAR prefix). Read back, a name whose bytes are not valid UTF-8 is Latin-1.
- **Zip: minimal header subset.** `version needed = 20`, made by Unix (regular files,
  mode 0644), no extra field, no file comment, no split archives — enough to
  round-trip STORED/DEFLATE entries with this module and common zip tools, not the
  full zip format. `ZipWriter` has no explicit directory-entry method (matching its
  spec); `ZipReader.entries()` still reports `is_dir = true` for any name ending in
  `/`, in case an archive came from another tool.
- **No compression by pieces** (no `GzipWriter`): compress in one block.
- **Tar: USTAR, and the pax `path` record.** Regular files and directories only — no
  symlinks, device files, or GNU long-name (`@LongLink`) / sparse extensions; a global pax
  header is skipped.
- **Archive timestamps are always treated as UTC**, not local time (the conventional
  interpretation of a zip DOS timestamp) — deterministic across machines/CI, at the
  cost of not matching what some other zip tools might display for the same bytes.


---

## Example Demonstrator

A complete, runnable demonstrator program is available in [`doc/lang/demo/compress/`](../demo/compress/):
- [`main.kq`](../demo/compress/src/main.kq)
- [`README.md`](../demo/compress/README.md)

---

Continue to [`hash`](85-hash.md).
