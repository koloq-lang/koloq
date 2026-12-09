# 103. `encoding.mime`

`encoding.mime` maps between filename extensions and MIME types — for
`Content-Type` headers, file dialogs, and upload validation.

```koloq
import encoding.mime
```

## 103.1 Lookup

```koloq no-check
encoding.mime.type_for_extension(ext_name: string) -> string   // "txt" or ".txt" -> "text/plain"; "" if unknown
encoding.mime.type_for_path(path: string) -> string            // by the path's extension; "" if none/unknown
encoding.mime.type_for_path_or_default(path: string) -> string // falls back to OCTET_STREAM
encoding.mime.extension_for_type(mime: string) -> string       // "image/png" -> "png"; "" if unknown
encoding.mime.is_text(mime: string) -> bool                    // text/*, plus JSON/XML/JS/... 
```

```koloq
io.println(encoding.mime.type_for_path("report.pdf"))          // application/pdf
io.println(encoding.mime.type_for_path_or_default("x.weird"))  // application/octet-stream
io.println("{encoding.mime.is_text("application/json")}")      // true
```

## 103.2 Constants

```koloq
encoding.mime.OCTET_STREAM   // "application/octet-stream"
encoding.mime.TEXT_PLAIN     // "text/plain"
```

## 103.3 Limitations

- A **built-in static table** of the common types (~80 entries) — not the
  system MIME database, not user-extensible at runtime.
- `type_for_path` uses only the lexical extension; it never inspects file
  contents (no "magic byte" sniffing).
- Lookups never throw — an unknown input yields `""` (or `OCTET_STREAM` for the
  `_or_default` form).


---

## Example Demonstrator

A complete, runnable demonstrator program is available in [`doc/lang/demo/encoding_mime/`](../demo/encoding_mime/):
- [`main.kq`](../demo/encoding_mime/src/main.kq)
- [`README.md`](../demo/encoding_mime/README.md)

---

Continue to [`net.tls`](104-net.tls.md).
