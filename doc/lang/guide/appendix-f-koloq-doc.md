# Appendix F — koloq-doc Tooling

## Overview

**koloq-doc** is the official documentation tool for Koloq. It extracts structured documentation from `.kq` source files (see [§47 Documentation Comments](47-doc-comments.md)) and generates reference documentation in two formats:

- **Markdown** (`.md`) — suitable for static site generators like Hugo, Jekyll, or MkDocs
- **HTML** — a self-contained static site with per-symbol pages, search, and responsive styling

koloq-doc is a native tool of the toolchain. Its library, `kqtc.doc`, is shared with `kqc` (`--warn-doc`, `--embed-docs`) and with the language server `koloq-lsp`, which shows the same documentation in editors.

---

## How It Works

### 1. Extraction

koloq-doc parses your Koloq source files and extracts documentation from doc-comments (`/# ... #/`). It builds an intermediate representation (IR) called `DocFile` that contains:

- Symbol metadata (name, kind, signature, visibility, source location)
- Documentation sections (summary, description, parameters, returns, throws, examples, see also, since, deprecated)
- Inheritance information (parent symbols, overridden members)
- Cross-references (`@see` tags)

A class written in pieces (`partial class`, [§31.9](31-classes.md#319-a-class-in-several-files-partial-class)) in several files of a module is one
symbol, documented on one page: exported when one piece is, with the members of every piece,
and the signature (`extends`) and doc-comment of the piece that has them. Each member keeps
the file and line it is written at.

A `typedef` or a `typealias` is a symbol of kind `typedef`, on a page of its own, listed under
**Types**. A sum type's cases -- the `struct`s written in line in its `variant<...>` -- are its
members, of kind `case`, in a **Cases** table that gives each case's fields (`struct Circle {
r : float64 }`); a case without a doc-comment takes the text of the typedef's `@field` of its
name. An operator's page is named by a word: `operator_add` for `+`, `operator_neg` for the
unary `-` beside `operator_sub`, `operator_string`, `operator_index` and `operator_set_index`
for `[]` and `[]=`; a field's signature says whether it is a `val` or a `var`.

### 2. Rendering

The IR is then rendered to the chosen output format:

- **Markdown**: Each symbol becomes a `.md` file of CommonMark content, without frontmatter.
- **HTML**: Each symbol becomes a `.html` page with:
  - Breadcrumb navigation
  - The signature as code, with links to the types it names
  - Tables for parameters, type parameters, and throws
  - Code blocks for examples
  - Cross-package links (with `--link`)
  - Client-side search via `search-index.json` and `search.js`

### 3. LSP Integration

The LSP server (`koloq-lsp`) uses the same IR to provide:

- **Hover** — Markdown documentation for the symbol under the cursor
- **Completion** — Symbol list with documentation snippets
- **Signature Help** — Parameter documentation while typing function calls
- **Diagnostics** — Documentation warnings, the checks of `kqc --warn-doc basic` (e.g., a `@param` that names no parameter)

When `koloq.docs.baseUrl` is configured in the LSP client, hover responses include a clickable link to the hosted HTML documentation.

---

## Commands

### `koloq-doc build`

Generate documentation from one or more `.kq` files.

```bash
koloq-doc build <path> --format <md|html> -d <DIR> [--private] [--name <NAME>] [--version <VER>] [--doc-dir <DIR>]
            [--ancestor <NAME> <URL>]... [--link <PACKAGE> <URL>]... [--css <FILE>] [--source-root <DIR>]
```

`koloq-doc` is a native tool, installed with the others by `build/build.sh tools`
(`toolchain/tools/kqdoc/`, on the `kqtc.doc` library). An
option may be written `--name=value`, always in full: the beginning of a name (`--pri`)
is refused with the names it begins; a usage error exits with status 2.

#### Arguments

| Argument | Description |
|----------|-------------|
| `path` | A single `.kq` file or a directory (all top-level `.kq` files are processed together; each sub-directory holding `.kq` files is a sub-module, listed in the index and documented by a site of its own, built separately; `doc`, `assets`, `tests`, `target`, `build` and the names starting with `.` or `_` are not sub-modules) |
| `--format` | Output format: `md` (default) or `html` |
| `-d`, `--out-dir` | Output directory (default: `docs/`) |
| `--private` | Include non-exported symbols in the documentation |
| `--name` | Package name written into the index page (e.g., `std.math`) |
| `--version` | Version string written into the IR (e.g., `1.2.0`) |
| `--doc-dir` | HTML only: directory containing narrative Markdown articles (default: `doc/`, from the current directory) |
| `--ancestor <NAME> <URL>` | HTML only, repeatable: a leading breadcrumb crumb on every page, linking to an enclosing site at *URL* (relative to `--out-dir`), outermost first. |
| `--css <FILE>` | HTML only: a stylesheet written as `assets/koloq_doc.css` in place of the default theme (the theme when the file is missing or empty). |
| `--link <PACKAGE> <URL>` | HTML only, repeatable: link `PACKAGE.Type` in signatures and `@see PACKAGE.Symbol` references to that symbol's page in another package's koloq-doc site at *URL* (relative to `--out-dir`), found through that site's `search-index.json`. Used by `koloq doc` to link the packages of a project together. |
| `--source-root <DIR>` | The directory each symbol's source path is written relative to, `/`-separated (`src/math.kq:8`); without it, the path as found from `path`. `koloq doc` gives each package's directory, so that a reference names no directory of the machine that built it and the same sources give the same bytes wherever they are. |

#### Messages and exit status

- `koloq-doc: wrote <N> file(s) to <DIR>` on success, status 0.
- `koloq-doc: error: path not found: <path>`, or `koloq-doc: no .kq files found in <path>`:
  status 1.
- `koloq-doc: parse error in <file>: <line>:<column>: <code> <message>`: that file is left
  out, the others are documented, and the status is 1.
- `koloq-doc: no documented symbols found.`: nothing is written, status 0 (1 when a file did
  not parse).

#### Examples

Generate Markdown documentation for a single file:

```bash
koloq-doc build src/math.kq --format md -d docs/md
```

Generate HTML documentation for a whole package:

```bash
koloq-doc build src/ --format html -d docs/html --name std.math --version 1.0.0
```

Include private symbols:

```bash
koloq-doc build src/ --format html -d docs --private
```

### `koloq-doc markdown`

Pack the Markdown sources of the user guide and of the language specification into one
zip, the toolchain's **Markdown archive**, read by the MCP server `koloq-mcp`
(`doc/tools/spec/koloq-mcp/`, 2.21).

```bash
koloq-doc markdown -o <FILE> [--repo <DIR>]
```

| Argument | Description |
|----------|-------------|
| `-o`, `--output` | The zip to write; `build/build_doc.sh` writes `$KOLOQ_STD_DOC/koloq-doc-md.zip` |
| `--repo` | The Koloq repository (default: `.`) |

- The `.md` files directly in `doc/lang/guide/` and `doc/lang/spec/` are packed, sorted by
  name, as `lang/guide/<file>` and `lang/spec/<file>`; other files and sub-directories are
  not.
- Every entry of the zip has one fixed time, so the archive is the same bytes at every
  build: `SOURCE_DATE_EPOCH` (seconds) when it is set, else 1980-01-01 00:00 UTC.
- A missing `doc/lang/guide` or `doc/lang/spec` under `--repo` is an error (status 1), and
  nothing is written; a usage error exits with status 2. An option is written in full, as in `build` and
  `guides`.

### `koloq-doc guides`

Build the guides and portals of the documentation site (the root portal, the language
guide, the standard-library guide and its demos, the assembly guide, its tutorials and
the binary formats) from the sources of the repository; the API reference beside them
is `koloq-doc build`'s. `build/build_doc.sh` runs it.

```bash
koloq-doc guides -d <DIR> [--repo <DIR>] [--no-highlight]
```

| Argument | Description |
|----------|-------------|
| `-d`, `--out-dir` | The root directory of the documentation (required) |
| `--repo` | The Koloq repository (default: `.`) |
| `--no-highlight` | Escape the code blocks without highlighting them |

It prints `koloq-doc: wrote <N> page(s) of guides to <DIR>`; an error is
`koloq-doc: error: <message>`, status 1.
- The archive is an optional part of the toolchain, recommended with `koloq-mcp`, which
  works without it.

---

## Output Structure

A signature is written as the source writes it: type parameters, `var` arguments
and default values, a `var` method, the return type, `name : type` —
`fn find<T>(a : array<T, 0>, value : T, start : int32 = 0) -> int32`,
`class Derived<T> extends Base<T>`, `actor class Worker`, `const MIN : int32 = -1`,
`extension<s : S isfrom string>`. A default value is rebuilt from the parsed
expression, with the parentheses its precedence needs and no others, an integer in
decimal and a float without an exponent; a lambda is written `…`.

In both formats, the type names a signature mentions — classes, structs, enums and
actors of the package, and with `--link` those of other packages written qualified
(`shapes.Circle`) — link to their pages. In Markdown, a signature that holds such a
link is written as inline HTML `<code>`, since a code span can't contain links.

### Markdown Format

```
docs/md/
├── index.md           # Table of contents by kind (functions, classes, etc.)
├── add.md             # Per-symbol pages
├── sub.md
└── Point/
    ├── index.md       # The page of a class, struct, enum, interface, extension or actor
    └── distance.md    # Members nested under their class
```

Each `.md` file contains:

- A heading with the signature
- Summary and description
- Parameter and type-parameter tables
- Returns / throws sections
- Examples
- See also links
- The source location (`` **Source:** `src/math.kq:8` ``)

### HTML Format

```
docs/html/
├── index.html           # Index page grouped by kind
├── add.html             # Per-symbol pages
├── sub.html
├── Point/
│   ├── index.html       # The page of the class
│   └── distance.html    # Members in subdirectories
├── assets/              # The stylesheet (koloq_doc.css) and the logos
├── search-index.json    # Search index for client-side search
└── search.js            # JavaScript search worker
```

The HTML site includes:

- Responsive CSS with light/dark mode support
- Breadcrumb navigation
- Signatures whose types link to their pages, highlighted as the Koloq code blocks and
  the examples are
- An anchor on each heading of an article, made as GitHub makes it
  (`## 1.2 Set<T> -- Unique` is `#12-sett----unique`)
- Client-side search (no external dependencies)
- Cross-package links with `--link`

---

## Narrative Articles

koloq-doc can merge hand-written Markdown guides with the generated reference documentation (similar to DocC or ExDoc). Articles are read from a `doc/` folder and woven into the site navigation.

### Article Structure

Create a `doc/` directory alongside your source files:

```
doc/
├── index.md           # Optional landing page
├── getting-started.md
├── api-guide.md
└── tutorials/
    ├── hello-world.md
    └── actors.md
```

Each article can include optional **frontmatter**:

```yaml
---
title: Getting Started
order: 10
category: Guides
---
```

- `title` — The page's title (default: the file's name, `-` and `_` read as spaces, in title case: `getting-started` → `Getting Started`)
- `order` — Sort order within the category (default: 0; an integer)
- `category` — Navigation category (default: "Articles")

### Link Resolution

Articles can reference symbols using bare `[Name]` links. koloq-doc resolves these against the package's symbol IR and converts them to links to the symbols' pages. A relative link `[text](path)` is read from the site's root, whatever the article's directory: `[Square](Square/index.html)` leads to the page of `Square` from `doc/intro.md` as from `doc/tutorials/actors.md`. An anchor (`#…`), an absolute path (`/…`) or a URL with a scheme (`https:`, `mailto:` …) is left unchanged, and so is a link to one of the other files of `doc/` (see below), read from the article's own directory as in `doc/`.

### CLI Option

Use `--doc-dir` to specify the articles directory:

```bash
koloq-doc build src/ --format html -d docs --name std.math --doc-dir doc
```

If the directory does not exist, no articles are generated (no error).

### Output with Articles

When articles are included, the output structure gains an `articles/` subdirectory:

```
docs/
├── index.html
├── add.html
├── Point/
│   ├── index.html
│   └── distance.html
├── articles/
│   ├── getting-started.html
│   ├── api-guide.html
│   └── tutorials/
│       ├── hello-world.html
│       └── actors.html
├── search-index.json
└── search.js
```

Every page of a site with articles — the index, the symbols' pages and the articles —
opens with a navigation between the articles: the categories in alphabetical order,
the articles of each by `order`, then by `title`.

The other files of `doc/` (images, downloads…) are copied beside the articles, at the
same place (`doc/tutorials/img/fig.svg` → `articles/tutorials/img/fig.svg`); a
hidden file (`.DS_Store`) or one below a hidden directory is left out. An image or a
link written relative to its article, as in `doc/` (`![figure](img/fig.svg)`),
works in the site as it does in the sources.

---

## Cross-Package Documentation

For linking static HTML sites to each other, see `--link` above (and `koloq doc`,
which builds one site per package and links them). The rest of this section is about
editor integration.

### Embedding Doc IR in Modules

With `--embed-docs`, `kqc` embeds the documentation IR of the modules it compiles in the binary
artifact (`.kqs` or `.kqd`), so that it can be resolved without the source code (`koloq`
passes it by default, [§47.7.3](47-doc-comments.md#4773-at-compile-time-checks-and-embedded-documentation)): a
`docs_data` metadata entry (type ID 17), written by `kqtc.doc` with the module's other
metadata. The language server (hover, completion) and the documentation of a package
that imports the module read it from there.

### LSP Documentation Links

To enable clickable documentation links in the LSP hover, set `koloq.docs.baseUrl` (a setting of the VS Code extension; another client passes it in the server's `initializationOptions`):

```json
{
  "koloq": {
    "docs": {
      "baseUrl": "https://docs.koloq-lang.org"
    }
  }
}
```

When this is set, the LSP server appends a `[View documentation](url)` link to hover responses, the page `koloq-doc build` writes for the symbol in the site at that address:

```
{baseUrl}/{symbol_id_path}.html
```

For example, the function `add` becomes `https://docs.koloq-lang.org/add.html`, the method
`Point::distance` `https://docs.koloq-lang.org/Point/distance.html`, and the class `Point`
`https://docs.koloq-lang.org/Point/index.html`.

---

## CommonMark Rendering

koloq-doc renders Markdown to HTML with the standard library's `encoding.markdown` ([chapter 123](123-encoding.markdown.md)), its CommonMark defaults with raw HTML off: raw HTML in doc-comments and articles is always escaped (see [§47.7.1](47-doc-comments.md#4771-markdown-dialect)).

Link rewriting is performed before rendering: bare `[Name]` references to known symbols are converted to links to the symbols' pages (`[add]` on the page of `Point` becomes `[add](../add.html)`).

---

## Examples

### Minimal Example

Source file `math.kq`:

```koloq
/#
Add two integers.
@param a  First operand.
@param b  Second operand.
@returns  The sum.
#/
export fn add(a : int32, b : int32) -> int32 {
    return a + b
}
```

Generate HTML documentation:

```bash
koloq-doc build math.kq --format html -d docs
```

Output includes `docs/add.html` with:

- Signature: `fn add(a : int32, b : int32) -> int32`
- Summary: "Add two integers."
- Parameter table
- Returns section

### Package Documentation

Source directory `std/math/`:

```
std/math/
├── arithmetic.kq
├── geometry.kq
└── statistics.kq
```

Generate package documentation:

```bash
koloq-doc build std/math/ --format html -d docs/std.math --name std.math --version 1.0.0
```

The output `docs/std.math/` contains a complete reference site for the package.

### LSP Hover

With `koloq.docs.baseUrl` configured, hovering over `add` in an editor shows:

```
fn add(a : int32, b : int32) -> int32

Add two integers.

| Parameter | Description |
|-----------|-------------|
| `a`       | First operand. |
| `b`       | Second operand. |

**Returns:** The sum.

---
[View documentation](https://docs.koloq-lang.org/add.html)
```

---

## See Also

- [§47 Documentation Comments](47-doc-comments.md) — Doc-comment syntax and tags
- [§45 Modules & Imports](45-modules-imports.md) — Package structure

