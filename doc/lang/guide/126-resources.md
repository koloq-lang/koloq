# 126. `resources`

`resources` reads the **resources** of packages — the files a package ships that are
not code: translation catalogs, data tables, templates, a default document. A program
names the package and the resource's path in it; it never needs to know where the
resources were deployed, nor where it was started from.

```koloq
import resources
```

---

## 126.1 Shipping Resources

A package keeps its resources in `resources/`, beside `src/`:

```text
hello/
├── koloq.toml
├── resources/
│   ├── greetings/
│   │   ├── en.txt
│   │   └── fr.txt
│   └── templates/banner.txt
└── src/main.kq
```

`koloq build` deploys them — and those of every package it depends on — into
`target/<profile>/resources/<package>/`, beside the program. `[resources]` in
`koloq.toml` chooses the directory and filters it
([Appendix G](appendix-g-koloq.md#resources-the-packages-non-code-files)):

```toml
[resources]
exclude = ["drafts/"]
```

---

## 126.2 Reading Them

```koloq no-check
resources.read_text(package: string, rel: string) -> string          // UTF-8 text
resources.read_bytes(package: string, rel: string) -> array<uint8>
resources.read_range(package: string, rel: string, offset: int64, length: int32) -> array<uint8>
resources.exists(package: string, rel: string) -> bool
resources.list(package: string, rel: string) -> array<string>       // "" : the package's root
resources.path(package: string, rel: string) -> string               // the file's path
resources.package_dir(package: string) -> string
resources.roots() -> array<string>
```

```koloq no-check
var hello : string = resources.read_text("hello", "greetings/fr.txt")
var catalogs : array<string> = resources.list("hello", "greetings")   // ["en.txt", "fr.txt"]
if resources.exists("hello", "greetings/de.txt") {
    io.println(resources.read_text("hello", "greetings/de.txt"))
}
```

`rel` is relative to the package and separated by `/`, on every platform. `list`
returns the entries of a directory sorted, a sub-directory followed by `/`, hidden
entries left out. A package reads its dependencies' resources the same way, by their
name: `resources.read_bytes("locale", "cldr.ncdat")`.

`read_range` reads `length` bytes from the byte `offset`, without reading the rest of
the file -- an index at the start of a large file, then the record it points to. A range
that ends past the end of the file is refused (`ResourceException`), and so is a
negative offset or length; `length` 0 gives no bytes.

```koloq no-check
val header : array<uint8> = resources.read_range("atlas", "tiles.bin", 0, 16)
val tile : array<uint8> = resources.read_range("atlas", "tiles.bin", 4096, 512)
```

(These two blocks need the packages `hello` and `atlas` deployed with their resources: they
are not run here.)

Two standard modules take their data from resources: `locale` reads its CLDR dataset as
its own resource, and an application gives it more with
`locale.load_data(resources.read_bytes("myapp", "cldr.ncdat"))`
([chapter 124](124-locale.md)); `i18n.load_resource(loc, "myapp", "i18n/fr.json")` loads a
translation catalog shipped in `resources/` ([chapter 125](125-i18n.md)).

---

## 126.3 Where They Are Found

`resources.roots()` lists, in order:

1. each entry of `KOLOQ_RESOURCE_PATH` (separated by `:`, `;` on Windows) —
   `koloq run` and `koloq test` put `target/<profile>/resources` there;
2. `resources/` beside the running executable (`os.args()[0]`) — what makes
   `kqvm target/debug/hello.kqx` work from any directory, and a deployed copy too;
3. `$KOLOQ_STD_LIB/resources`, for the resources of the standard modules.

The first root with a directory for the package provides it **whole**: to replace a
package's resources without rebuilding, put a directory holding a `<package>/`
directory first in `KOLOQ_RESOURCE_PATH`. The environment is read at each call.

**Served by a host.** A program run by a host -- the runtime of a cluster, a program that
embeds the VM -- may have its resources served by that host, from the package's version
it runs. The program reads them by the same functions, unchanged; what differs:

- `path`, `package_dir` and `roots` raise `ResourceException`: a resource then has no
  path of the machine. A program that only reads (`read_text`, `read_bytes`,
  `read_range`, `exists`, `list`) runs the same with or without a host.
- The modules that read their data as resources are served too: `locale`, `i18n`,
  `appdata`, and `datetime`, whose time zones then come from the `tzdata.dat` the host
  serves, never from the system's database -- every machine answers from the same
  release.

`KQVM_RESOURCE_HOST=<dir>` makes the VM itself such a host, serving `<dir>/<package>/<rel>`:
a way to try a program as a cluster would run it.

---

## 126.4 Errors

`ResourceException` (extends `Exception`) reports a resource that is not in its
package's directory, a path that is empty, absolute or goes up (`..`), an invalid
package name, a package no root has — with the roots tried —, and a range that
`read_range` cannot read. Under a host, it also reports a call of `path`, `package_dir`
or `roots`. A missing resource is never replaced by another file.

```koloq
try {
    var text : string = resources.read_text("hello", "greetings/de.txt")
} catch (e : resources.ResourceException) {
    io.println(e.message)   // no resources for package 'hello' (…), or, once it is deployed,
                            // resource 'greetings/de.txt' not found in package 'hello' (…)
}
```

---

## 126.5 Limitations

- Resources are read-only, the same for every user of a version. A file the program
  writes — a user's document, a cache — is **data**, not a resource: it goes in the
  user's directories through [`appdata`](127-appdata.md) (Appendix G,
  [Resources and user data](appendix-g-koloq.md#resources-and-user-data-what-a-program-reads-what-it-writes)).
- Resources are deployed beside the program, not embedded in it.
- Replacing a dependency's resources is done through `KOLOQ_RESOURCE_PATH`; the
  manifest has no declaration for it.
- Under a host, `read_bytes` and `read_text` read a file of 2 GiB at most; a larger one
  is read by ranges.

---

## Example Demonstrator

A complete, runnable demonstrator program is available in [`doc/lang/demo/resources/`](../demo/resources/):
- [`main.kq`](../demo/resources/src/main.kq)
- [`README.md`](../demo/resources/README.md)

---

Continue to [`appdata`](127-appdata.md).
