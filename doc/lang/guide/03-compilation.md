# 3. Compilation

Koloq source files are compiled with the **`kqc`** compiler. `kqc` compiles one or
more `.kq` files into a single target: an executable (`.kqx`) or a module library
(`.kqs` static, `.kqd` dynamic).

## 3.1 The Compilation Pipeline

```
   .kq        kqc          KQA         assemble       .kqo        link        .kqx / .kqs / .kqd
 (source) ─────────▶  (assembly) ───────────────▶  (object) ──────────▶  (executable / library)
```

The link is the linker's, `kql`, which `kqc` runs in its own process; `kql` can also be run
alone on object files. Its command line, what it checks and refuses, and its diagnostic
codes (`KQL-…`) are in [its specification](../../tools/spec/kql.md).

`kqc` also caches intermediate artifacts (`.kqo` files and cache metadata) in a hidden
cache directory (default: `.koloq-cache` in the current working directory). On
subsequent builds, sources that have not changed are not recompiled, and if no
dependency changed and the target already exists, `kqc` prints `No change detected.` and
exits without doing work. A library is cached as a whole: its objects are reused only
when none of its sub-modules changed, otherwise the whole library is compiled again, so
that a build from the cache gives exactly the bytes of a build with `-f`.

## 3.2 Targets

| Target | Option | Description |
|--------|--------|-------------|
| Executable | `--kqx <name>` | Produces a runnable `.kqx` |
| Static library | `--kqs <name>` | Produces a static module `.kqs` |
| Dynamic library | `--kqd <name>` | Produces a dynamic module `.kqd` |

When providing multiple input files, they must all be part of the same `program` or
`module` (consistent top-level declaration), because `kqc` produces a single target.

## 3.3 Common Usage

```bash
# Compile a single file into an executable
kqc file.kq --kqx file.kqx

# Compile multiple files into one executable
kqc file1.kq file2.kq --kqx file.kqx

# Glob patterns are supported
kqc *.kq --kqx file.kqx

# Compile every .kq file in a directory
kqc src/ --kqx file.kqx

# Compile a directory and output artifacts to build/
kqc src/ -d build/ --kqx file.kqx

# Build a static module library
kqc module/ --kqs test_module.kqs
```

## 3.4 Compiler Options

| Option | Description |
|--------|-------------|
| `-h`, `--help` | Display help |
| `--version` | Print the toolchain version (`kqc <version>`) and exit |
| `-s`, `--source-dir <dir>` | Source directory (default: current directory) |
| `-d`, `--out-dir <dir>` | Output directory for generated files |
| `-c`, `--cache-dir <dir>` | Cache directory (default: `.koloq-cache`) |
| `-l`, `--lib-dir <dir>` | Library directory used to resolve imported modules and static libraries (default: `./lib`) |
| `--std-dir <dir>` | Standard library directory (default: `KOLOQ_STD_LIB`) |
| `-f`, `--force` | Force recompilation, bypassing the cache |
| `--kqx <name>` | Output executable name |
| `--kqs <name>` | Output static library (module) name |
| `--kqd <name>` | Output dynamic library (module) name |
| `--link <lib>` | Link with a library (looks for `.kqs` first, then `.kqd`) |
| `--link-static <lib>` | Link with a static library (`.kqs` only) |
| `--link-dynamic <lib>` | Link with a dynamic library (`.kqd`) |
| `--disable-debug` | Do not embed debug information in output files |
| `--strip-generic-comments` | Export the source of the generics without its comments, keeping the debug information |
| `--heap-size <size>` | Heap the program needs (`64M`, `512k`, `1G`), written into the `.kqx` (`--kqx` only): the VM keeps it as a minimum, so `kqvm app.kqx` needs no option ([chapter 72](72-os.md)). `koloq` passes `[package] heap-size` for you |
| `--stack-size <size>` | Stack the program needs, written into the `.kqx` like `--heap-size` |
| `-e`, `--entry <fn>` | The function the program starts with (`--kqx` only; default `main`): the modules are initialised first, as for `main` |
| `--lazy` / `--bind-now` | A dynamic library's symbols resolved on first use (the default), or all when it is loaded (`--kqd` only) |
| `--init <fn>`, `--fini <fn>` | The functions a dynamic library runs when it is loaded and unloaded (`--kqd` only), named as the module writes them (`on_load`) or by their symbol; by default the module's own initialisation, and no `fini`. The same options as `kql`'s; `koloq` passes its `[link]` table |
| `--warn-doc <level>` | Check the doc-comments: `off` (default), `basic`, `strict`; each finding is a warning ([§47.7.3](47-doc-comments.md)) |
| `--warn-unused` | Warn about the declarations nothing names (`KQC-W003`, [Appendix I](appendix-i-error-codes.md#kqc-w003--unused-symbol)) |
| `--embed-docs` | Embed the documentation of what the library exports into the `.kqs`/`.kqd` |
| `--policy <file>` | Check the sources against a compilation policy (`KQC-E376`); repeatable ([chapter 142](142-compilation-policies.md)) |
| `--policy-profile <name>` | Check the sources against a policy of the standard library, `<std>/policy/<name>.policy.toml` |
| `--check-policy` | Check that each target of the policies given names a module or a declaration of the libraries on the library path (`KQC-E377` otherwise), and compile nothing |
| `--doc-package <name>` | Package name recorded with the embedded documentation |
| `--doc-version <version>` | Version recorded with the embedded documentation |
| `--clean-objects` | Delete `.kqo` files after compilation |
| `--clean-cache` | Clean the cache directory before compiling |
| `-j`, `--jobs <n>` | Compile at most `n` units of a module side by side (`1`: one after the other). By default, a module of 12 units or more has all its units compiled side by side, as many at once as the VM has threads; the objects are the same either way |
| `--package-name <name>` | Package name recorded in the library as its identity (`koloq` passes it for you) |
| `--package-version <x.y.z>` | Package version (SemVer) recorded with `--package-name` |
| `--package-checksum <sum>` | Package checksum recorded with `--package-name` |

## 3.5 Module Resolution

When a file does `import some_module`, `kqc` resolves the module library as follows:

1. Look for a Koloq library named like the imported module in the library directory
   (`-l`/`KOLOQ_LIB_DIR`), then in the standard library directory
   (`--std-dir`/`KOLOQ_STD_LIB`) if it isn't found there.
2. Otherwise, look in the provided source directories for a directory with the same
   name as the imported module.
3. If still not found, compilation stops with an error.
4. If found as source, `kqc` launches a sub-compilation of the module's sources and
   stores the result in the cache.

The **standard library** is what the toolchain installs in `KOLOQ_STD_LIB`: each of its
libraries carries the package identity `std` at the toolchain's version (and `kqtc`, the
compiler as a library, its own). `kqc` itself takes any library it finds there; `koloq`
does not: under it, a library of `KOLOQ_LIB_DIR`, or one put by hand in
`KOLOQ_STD_LIB`, is a *global library*, refused unless the project declares
`[resolution] allow_global_libs = true` ([appendix G](appendix-g-koloq.md#global-libraries-what-a-project-takes-from-the-machine)).

By default, when linking modules, `kqc` prefers a static library (`.kqs`) over a dynamic
one (`.kqd`) when both are available. Use `--link-dynamic` to force linking with the dynamic
library.

A name stands for one library in a program: the first one found on the library path
is used, for your imports and for those of the libraries you import. A library built
with a package version (`--package-name`/`--package-version`, or by `koloq`) records
the version of every versioned library it was compiled against. If the library found
first is the same package with another **major** version, compilation stops:

```
a.kqs was built against greet 1.0.0, greet 2.0.0 found first on the library path
(lib2/greet.kqs): another major version
```

Put the right directory first on the library path, or rebuild the dependent against
the version you use. Another minor or patch version is accepted.

## 3.6 Environment Variables

| Variable | Purpose |
|----------|---------|
| `KOLOQ_SRC_DIR` | List of source directories (overridden by `-s`) |
| `KOLOQ_LIB_DIR` | List of library directories (overridden by `-l`) |
| `KOLOQ_POLICY` | Policy files the sources are checked against, separated like `KOLOQ_LIB_DIR`; added to those of `--policy` |
| `KOLOQ_CACHE_DIR` | Default cache directory (overridden by `-c`) |
| `KOLOQ_STD_LIB` | Default standard library directory (overridden by `--std-dir`); the VM of an installed toolchain sets it to its `lib/` when it is not set |

An installed toolchain needs none of these variables. It is one directory (`bin/`, `lib/`,
`doc/`) wherever it was put, and its VM finds it from its own path: at start-up, `kqvm` sets
`KOLOQ_STD_LIB`, `KOLOQ_STD_BIN` and `KOLOQ_STD_DOC` to the toolchain's `lib/`, `bin/` and
`doc/` when they are not set, and `kqc`, `koloq` and the other tools run on that VM. A
variable that is set wins. `kqc` with neither `--std-dir` nor `KOLOQ_STD_LIB` stops and says so.
