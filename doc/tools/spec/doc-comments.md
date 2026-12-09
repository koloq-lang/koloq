# Documentation comments

**Status: written.**

A documentation comment `/# … #/` documents the declaration that follows it (language
specification 1.2 and 12.5). This document defines what it contains — a summary, a
description, tags — and how the tools read it: `koloq-doc` (the documentation site), `kqc`
(checks and embedded documentation), the language server (hovers).

The implementation is `toolchain/kqtc/doc/` (`comment` parses a comment, `inherit`,
`verify`, `render`), shared by `koloq-doc`, `kqc` and `koloq-lsp`. Tests: the native suite's doc
stages and `toolchain/tests/doc`.

## 1. Placement

1. A documentation comment documents the declaration that **immediately follows** it:
   a function, a class and its members, a struct and its fields, an enum and its values,
   a typedef, an extension, an operator, an actor and its handlers. Annotations of the
   declaration (`#native`, `#extern`) come before the comment.
2. The comment that **immediately precedes** the `program` or `module` header documents
   the module itself (a comment after the header documents the declaration that follows
   it).
3. A documentation comment inside a function body documents nothing; use `//` or `/* */`
   there.

## 2. Structure

The text between `/#` and `#/` is dedented (the common indentation of its lines is
removed), then read as three parts, each optional:

1. **The summary**: the first paragraph, one sentence. Indexes, search results,
   completion lists and hovers show it alone.
2. **The description**: the text after the summary, up to the first tag; Markdown (§4).
3. **The tags**: from the first line that begins with a tag (§3) to the end. A tag
   written inside a line begins a line of its own. Each tag takes the lines that follow
   it, up to the next tag; continuation lines are indented under it. A blank line ends
   every tag but `@example` (whose blank lines are part of the example): the text after
   it, up to the next tag, goes back to the description.

## 3. Tags

| Tag | Applies to | Content |
|---|---|---|
| `@param <name> <text>` | functions, methods, operators, lambdas | one per parameter; `<name>` is a parameter of the signature |
| `@typeparam <T> <text>` | generic functions, classes, structs, extensions | a type parameter |
| `@returns <text>` (`@return`) | what has a result type | the result |
| `@throws <Type> <text>` (`@throw`) | what may throw | one exception and when it is thrown |
| `@field <name> <text>` | structs, classes | a field, instead of a comment on the field |
| `@example` | anything | an example: the indented lines, or a fenced block, that follow |
| `@see <ref>` | anything | a related symbol (§4.2) |
| `@since <version>` | anything | the version that introduced the symbol |
| `@deprecated [<text>]` | anything | the symbol is obsolete; the text says what to use instead |
| `@inheritdoc` | redefinitions (`override`) | inserts the documentation of the redefined symbol here (§5) |
| `@effect <word>...` | a method of an `actor interface` (or anything) | what a call does: `read-only` (it changes nothing), `destructive` (it may change or delete what it reaches), `may-repeat` (doing it again is safe: a call replayed after a failure has the effect of one call, so a caller may retry it; with `destructive`, an effect that is safe to repeat); a method of an actor interface without it is destructive, and is not retried. `koloq-doc` refuses another word; the language server shows the words written in its hover (**Effect:**) and after the signature of a completion item |

Recommended order: `@param`, `@typeparam`, `@returns`, `@throws`, `@example`, `@see`,
`@since`, `@deprecated`, `@effect`. Tag names are case-insensitive (`@Param` is `@param`). A word
or a line that begins with `@` but is not a tag of this table is ordinary text.

## 4. Markdown

1. The summary, the description and the text of the tags are **CommonMark**, with these
   extensions: tables (the GitHub subset); fenced code blocks, whose language tag is
   required (` ```koloq ` highlights Koloq); symbol links (§4.2).
2. **Symbol links.** `[Name]`, written without a URL, links to the symbol `Name` of the
   documented package when it exists: a type, a function, a member (`[Type.member]`).
   `[pkg::Name]` (or `[pkg.Name]`) links to a symbol of another package of the same
   documentation set (koloq specification, 6.14). Otherwise the text stays as written.
   `[text](url)` and `<https://…>` are external links.
3. **Raw HTML is escaped**, never passed through: what a comment contains is shown as
   text in every renderer, the editor's hover included. The HTML renderer escapes it; the
   Markdown renderer writes it as text: outside code (a fenced block, an indented line, a
   code span), `<` as `&lt;` and an `&` that starts no entity as `&amp;`; an autolink
   (`<https://…>`, `<mailto:…>`) is kept.

## 5. Inheritance

1. A redefinition (`override`) **without** a documentation comment takes the
   documentation of the symbol it redefines.
2. With a comment, it is documented by that comment alone, unless the comment holds
   `@inheritdoc`: the inherited documentation is inserted where the tag stands, and the
   rest of the comment extends it.

## 6. What the tools do with it

1. **`koloq-doc build`** generates the documentation of a module: a site (`--format html`)
   or Markdown files (`--format md`), with the exported symbols only unless `--private`
   is given, and an index; `--format html` alone also writes a search index. The guide's
   appendix F describes its options.
2. **`kqc --warn-doc basic`** checks comments against the code — a `@param` that names no
   parameter, an `@effect` word other than `read-only`, `destructive` and `may-repeat`, or both
   `read-only` and `destructive`, a `@returns` on a function without result, an `@inheritdoc` with nothing
   to inherit; **`--warn-doc strict`** also reports a missing summary, an undocumented
   parameter, a missing `@returns`, a summary that does not end with `.`, `!` or `?`. They
   concern the exported declarations; each finding is a warning `KQC-W100` on the
   declaration's line, and none stops the build (kqc specification, 6).
3. **`kqc --embed-docs`** stores the documentation of what a library exports inside the
   `.kqs` or `.kqd`, with the package name and version given, so that the documentation
   of a dependency shipped without its sources stays available to `koloq-doc` and the editor.
   `koloq` passes it by default (`embed_docs`, koloq specification 2.2).
4. **Examples** are compiled and run as tests by `koloq test` (`--doc`: those alone; koloq
   specification 6.13): each example of indented lines, or in a ` ```koloq ` block (or a
   block naming no language), of a module of a package that builds a library. The
   example is the body of a program that imports the documented module, `test` and
   `io`: it calls the module by its name (the language imports qualified names only),
   asserts with the `test` module (`test.assert_eq(a, b)`, …), and may end a line with
   `// => <value>`, compared with `test.assert_eq`. ` ```koloq,no_test ` marks an example
   shown but not run, and the generated site labels it *not tested*. The example's own
   `import` lines are moved to the program's head, beside those three. An example that
   declares `program <name>` is a whole program instead: it is compiled and run as
   written, with nothing added (its imports and `main` are its own; `// =>` is not
   read).
