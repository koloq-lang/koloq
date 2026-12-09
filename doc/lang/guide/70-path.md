# 70. `path`

`path` provides purely **lexical** path manipulation — no disk access at all (that's
[`fs`](69-fs.md)'s job). The immutable `Path` class parses, decomposes, and rebuilds
paths, and `fnmatch` matches strings against shell-style patterns.

A `Path` has one of two **flavors**, like Python's `PurePosixPath` / `PureWindowsPath`:

- **POSIX** — `/` is the only separator; a leading `/` makes a path absolute.
- **Windows** — `/` and `\` are both separators; a path may start with a drive (`C:`)
  or a UNC prefix (`\\server\share`); paths the module builds are written with `\`.

`Path.create` uses the flavor of the platform the program runs on (as Python's
`os.path` does); `Path.posix` and `Path.windows` force one, on any platform.

```koloq
import path

var p : path.Path = path.Path.create("/usr/local/bin/kqc")
io.println(p.name())      // "kqc"
io.println(p.ext())       // ""
io.println(p.parent().to_string())  // "/usr/local/bin"
```

## 70.1 `Path`

| Method | Description |
|---|---|
| `Path.create(s: string) -> Path` | Parse a path string, in the platform's flavor |
| `Path.posix(s: string) -> Path` / `Path.windows(s: string) -> Path` | Parse a path string in a given flavor, on any platform |
| `is_windows() -> bool` | `true` for a Windows-flavored path |
| `to_string() -> string` | The path as a string |
| `is_absolute()` / `is_relative()` -> bool | POSIX: a leading `/`. Windows: a drive *and* a root (`C:\x`), or a UNC path — a lone leading `\` is rooted on the current drive but not absolute, and `C:x` is relative to drive C's current directory |
| `name() -> string` | The final component (file or directory name) |
| `ext() -> string` | The extension, **with** its leading `.` (`".gz"` for `archive.tar.gz`); `""` if none, or for a hidden file such as `.bashrc` |
| `stem() -> string` | `name()` without its extension |
| `parent() -> Path` | The path one level up |
| `components() -> array<string, 0>` | The segments, the root first if there is one (`/`; on Windows the drive and root together, e.g. `C:\`) |
| `join(segment: string) -> Path` | Append a segment; an absolute segment replaces the path. The path is kept as written, as `ntpath.join` does: on Windows `/home/user` joined with `data.bin` is `/home/user\data.bin`. Windows: a segment rooted without a drive (`\x`) keeps the path's drive, one on another drive (`D:x`) replaces it |
| `with_extension(ext: string) -> Path` | Replace the extension |
| `with_name(name: string) -> Path` | Replace the final component |
| `normalize() -> Path` | Resolve `.`/`..` segments lexically (no symlink resolution — that needs the disk, see [`fs`](69-fs.md)) |

```koloq
var p : path.Path = path.Path.create("data/../logs/app.log")
io.println(p.normalize().to_string())         // "logs/app.log"
io.println(p.with_extension("bak").to_string())  // "data/../logs/app.bak"
```

```koloq
var w : path.Path = path.Path.windows("C:\\Users\\me\\..\\you\\notes.txt")
io.println(w.name())                                        // "notes.txt"
io.println(w.normalize().to_string())                       // C:\Users\you\notes.txt
io.println(path.Path.windows("C:\\a").join("\\y").to_string())  // C:\y
```

`PathException` (extends `Exception`, see [`root`](48-root.md)) signals an invalid
argument — an empty or invalid replacement name (one containing a separator: `/`, and
also `\` for a Windows path), or a NUL byte in a path.

`path.SEPARATOR` is `"/"`: the POSIX separator, which every platform accepts (Windows
included), so it is always safe for building a path. `path.separator()` returns the
separator the platform itself writes: `\` on Windows, `/` elsewhere.

A `Path` is `Printable`: `"{x}"` and `cast<string>(x)` write its text, as `to_string()` does,
and a generic `<T isfrom Printable>` takes it
([138.12](138-interfaces.md#13812-the-interfaces-of-the-kernel)).

## 70.2 Shell-Pattern Matching (`fnmatch`)

`path.fnmatch(name, pattern)` tests a string against a shell-style pattern.
It is also available as a `string` extension, `name.fnmatch(pattern)`.

| Metacharacter | Matches |
|---|---|
| `*` | any run of characters, **including `/`** |
| `?` | exactly one character |
| `[abc]` | one character from the set |
| `[a-z]` | one character in the range |
| `[!abc]` / `[!a-z]` | one character *not* in the set/range |

`fnmatch` compares names the way the platform does: case-sensitively on POSIX; on
Windows case-insensitively, with `/` and `\` equivalent (Python's `fnmatch.fnmatch`).
`path.fnmatch_case(name, pattern)` is case-sensitive on every platform. An unterminated
`[` is treated as a literal `[`.

```koloq
path.fnmatch("readme.txt", "*.txt")      // true
path.fnmatch("a.c", "?.c")               // true
path.fnmatch("file9", "file[0-9]")       // true
path.fnmatch("core", "[!abc]ore")        // false ('c' is excluded)
var name : string = "Makefile"
io.println("{name.fnmatch(\"M?kefile\")}")  // true
```

Because `*` spans `/`, `fnmatch` matches a whole path string, not a single
component. For directory-aware, per-component expansion against the real
filesystem, use [`fs.glob`](69-fs.md).

## 70.3 Limitations

- **Lexical only.** Nothing is resolved against the disk: not symlinks, not the current
  directory of a drive (`C:x`), not case (on Windows `C:\A` and `c:\a` are different
  `Path` strings although they name the same file).
- **`.` components are kept** by `components()` and `parent()`, in both flavors (as
  `os.path` does; `pathlib` drops them). `normalize()` removes them.
- **Windows device paths** (`\\?\C:\...`, `\\.\COM1`) are not recognized specially.
- **`fs`'s string extensions** (`dirname`, `join`, `is_absolute`, …) delegate to
  `Path.create`, so they follow the platform too: on Windows `"/home/user".is_absolute()`
  is `false`, exactly as Python's `os.path.isabs` (3.13+).


---

## Example Demonstrator

A complete, runnable demonstrator program is available in [`doc/lang/demo/path/`](../demo/path/):
- [`main.kq`](../demo/path/src/main.kq)
- [`README.md`](../demo/path/README.md)

---

Continue to [`config`](71-config.md).
