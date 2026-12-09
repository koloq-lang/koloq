# Appendix H — koloq-lsp (Language Server)

**koloq-lsp** is Koloq server. An editor starts it and talks to it with the
[Language Server Protocol](https://microsoft.github.io/language-server-protocol/) on
its standard input and output. koloq-lsp analyses each document the way the compiler
does — the same lexer, parser, imports and semantic analysis as `kqc` — but it keeps
going past errors, so it can answer questions about code that is still being written.

It gives an editor:

- **diagnostics**: the compiler's errors and warnings, and the doc-comment checks of
  `koloq-doc`, as you type;
- **hover**: the declaration of the name under the cursor and its documentation;
- **go to definition**: in the document, in another file of the workspace, or in the
  source of a library;
- **find references**: every use of a declaration, in the workspace;
- **document symbols**: the outline of the file, the signals of an actor type included; a
  class written in pieces (`partial class`, [31.9](31-classes.md#319-a-class-in-several-files-partial-class)) shows in each file the piece written there,
  with its members;
- **rename**: a declaration and all its uses, refused with a reason when it is not safe;
- **completion**: by context — modules after `import`, members after a `.`, the names
  visible at the cursor, keywords and types;
- **signature help**: the parameters of the function being called;
- **formatting**: of the document or of a selection, without changing its tokens;
- **code actions**: the quick fixes that have one safe correction, and the completion of a
  function's doc-comment.

Contents:

- [H.1 Starting koloq-lsp](#h1-starting-koloq-lsp)
- [H.2 The workspace](#h2-the-workspace)
- [H.3 What each service does](#h3-what-each-service-does)
- [H.4 Settings](#h4-settings)
- [H.5 Limitations](#h5-limitations)

---

## H.1 Starting koloq-lsp

### In VS Code

The Koloq extension (`koloq-vscode`) starts koloq-lsp when a `.kq` file is opened:
`koloq.languageServer.nativePath` when it is set, else the `koloq-lsp` of the toolchain —
the directory of `koloq.cliPath`, else `$KOLOQ_STD_BIN`, else the `PATH`. A VS Code
started from the desktop has no `KOLOQ_STD_BIN`: set `koloq.cliPath` to the toolchain's
`bin/` directory.

The command **Koloq: Restart Language Server** restarts it after a setting changes.

### In another editor

Configure the editor to run:

```sh
koloq-lsp --stdio
```

for files of the language `koloq` (extension `.kq`). koloq-lsp reads the import directories
from the environment, like `kqc`: `KOLOQ_LIB_DIR`, then `KOLOQ_STD_LIB`; it finds the
toolchain (`kqc`, `kqa`, `kql`, `kqvm`) on the `PATH`, as `koloq` does, to know which
builds of the store are its own (H.2).

The editor watches `koloq.toml`, `koloq.lock`, the `.kqs` / `.kqd` files, the `target`
directories, `.koloq/context.toml`, the policy files (`*.policy.toml`) and `~/.koloq/config.toml`,
and sends their changes (`workspace/didChangeWatchedFiles`): koloq-lsp then analyses the open
documents again, so that an import a build has just made available is found without editing
the file. koloq-lsp asks for it itself (`client/registerCapability`, once initialized) when the
editor registers watchers dynamically (`workspace.didChangeWatchedFiles.dynamicRegistration`):
the files of the workspace's folders, not `~/.koloq/config.toml` -- a pattern under koloq's
home would make some editors watch the whole store; restart the server after changing it.
VS Code's extension watches them all on its own. `koloq` writes
`.koloq/context.toml` last, when a build ends: an editor's watcher may miss the libraries of
a target directory the build has just created (VS Code's does, after a *Clean*), not that.
An editor that watches nothing finds a new import when the file is edited, or after the
server is restarted.

koloq-lsp gives no highlighting (no semantic tokens): the colours come from the editor's own
grammar for the language. The TextMate grammar of VS Code's extension
(`syntaxes/koloq.tmLanguage.json` of the repository `vscode-koloq`) serves the editors that read one; the
others show Koloq without colours, with every service above.

The configurations below run `koloq-lsp` from the `PATH`: put the toolchain's `bin/` on it (or
give the full path), and set `KOLOQ_STD_LIB` when the editor is not started from a shell that
has it. Each says what has been tried.

#### Neovim

Neovim 0.11 or later, in `init.lua` (no plug-in):

```lua
vim.filetype.add({ extension = { kq = "koloq" } })
vim.lsp.config("koloq-lsp", {
  cmd = { "koloq-lsp", "--stdio" },
  filetypes = { "koloq" },
  root_markers = { "koloq.toml", ".git" },
  -- init_options = { koloq = { docs = { baseUrl = "https://..." } } },
})
vim.lsp.enable("koloq-lsp")
vim.api.nvim_create_autocmd("FileType", {
  pattern = "koloq",
  callback = function() vim.bo.commentstring = "// %s" end,
})
```

Neovim registers the watchers koloq-lsp asks for; under Linux it watches files only with
`inotifywait` (the `inotify-tools` package) installed. `:checkhealth vim.lsp` shows the
server attached. Tried with Neovim 0.12 under macOS: the diagnostics of a document when it
opens, the error of an import gone when a build in a terminal makes its library, hover.

#### Helix

In `~/.config/helix/languages.toml`:

```toml
[language-server.koloq-lsp]
command = "koloq-lsp"
args = ["--stdio"]

[[language]]
name = "koloq"
scope = "source.koloq"
file-types = ["kq"]
roots = ["koloq.toml"]
comment-token = "//"
block-comment-tokens = { start = "/*", end = "*/" }
indent = { tab-width = 4, unit = "    " }
language-servers = ["koloq-lsp"]
```

`hx --health koloq` checks that the server is found. Helix has no Koloq grammar (it needs a
tree-sitter one): no colours, no indentation from the grammar. Helix takes the watchers koloq-lsp
registers but does not report the files another program writes: when an import a build has
just made is not found, `:lsp-restart`. Tried with Helix 25.07 under macOS: the server
started, the diagnostics of a document when it opens.

#### Emacs (eglot)

Emacs 29 or later, in `init.el`:

```elisp
(define-derived-mode koloq-mode prog-mode "Koloq"
  "Major mode for Koloq, its services given by koloq-lsp."
  (setq-local comment-start "// ")
  (setq-local comment-end ""))
(add-to-list 'auto-mode-alist '("\\.kq\\'" . koloq-mode))
(with-eval-after-load 'eglot
  (add-to-list 'eglot-server-programs '(koloq-mode . ("koloq-lsp" "--stdio"))))
(add-hook 'koloq-mode-hook #'eglot-ensure)
(setq project-vc-extra-root-markers '("koloq.toml"))
```

`project-vc-extra-root-markers` makes a package outside a git repository a project of its
own. eglot registers the watchers koloq-lsp asks for, but watches only the directories that
already hold files of the project: not the `target/` a build writes its libraries in. After a
build, edit the file or `M-x eglot-reconnect`. Tried with Emacs 31 under macOS: the
diagnostics of a document when it opens, through flymake.

#### Sublime Text

With the `LSP` package (Package Control), in *Preferences > Package Settings > LSP >
Settings*:

```json
{
  "clients": {
    "koloq-lsp": {
      "enabled": true,
      "command": ["koloq-lsp", "--stdio"],
      "selector": "source.koloq"
    }
  }
}
```

The selector needs a syntax of that scope: Sublime Text does not read the extension's JSON
grammar, so save this one as `Packages/User/Koloq.sublime-syntax` (comments and strings
only):

```yaml
%YAML 1.2
---
name: Koloq
file_extensions: [kq]
scope: source.koloq
contexts:
  main:
    - match: '//.*$'
      scope: comment.line.double-slash.koloq
    - match: '/[#*]'
      push:
        - meta_scope: comment.block.koloq
        - match: '[#*]/'
          pop: true
    - match: '"'
      push:
        - meta_scope: string.quoted.double.koloq
        - match: '\\.'
        - match: '"'
          pop: true
```

LSP watches files with the `LSP-file-watcher-chokidar` package installed. Not tried: Sublime
Text has no way to be driven without its window.

#### Zed

Zed defines a language only in an extension, and every language of an extension names a
tree-sitter grammar (its `languages/<name>/config.toml`, `grammar`, required); a language
server of an extension is started by the extension's Rust code (`language_server_command`).
Koloq has no tree-sitter grammar yet, so Zed cannot start koloq-lsp for `.kq` files today;
its settings (`lsp.<id>.binary`, `languages.<name>.language_servers`) configure the servers of
languages it already knows. From Zed's documentation, not tried.

### Command-line options

| Option | Meaning |
|---|---|
| `--stdio` | talk on the standard input and output (the default; accepted for editors that pass it) |
| `--sync` | analyse each change before reading the next message: answers do not depend on timing (for tests) |
| `--log FILE` | append every message read and written to `FILE` |
| `--version` | print the version and exit |
| `-h`, `--help` | print the usage and exit |

Without `--sync`, each unit — the files `kqc` compiles together (H.2) — is analysed in
an actor of its own, while koloq-lsp goes on reading and answering. A unit starts at the
first request on one of its files: opening ten files starts no ten analyses, and the
diagnostics of a file come with the first request on it (an editor asks the outline of
the file it shows). At most `koloq.maxUnits` units are kept (4 by default): the least
recently used is dropped, and analysed again when one of its files is next asked about.
As many units analyse at once as there are processors but one, the others wait their
turn. An edit is analysed in a new version of its unit, while the previous one goes on
answering; the diagnostics arrive when the analysis of the latest text is done, and
while you type quickly, intermediate versions are skipped. A request the editor cancels
(`$/cancelRequest`) before its answer is answered `RequestCancelled` at once. A request
on a document whose first analysis has not finished yet waits for it rather than being
answered empty. A request that edits or moves by positions — go to definition, find
references, rename — waits for the analysis of the latest text: answered from an older
one, it would name the lines that text had (a rename right after typing a line above
would edit the wrong line). Hover, completion, signature help and the outline do not
wait for the latest text: they are answered at once from the last analysis.

---

## H.2 The workspace

**A file of a module or of a program spread over several files** is analysed together
with the other files of its unit: the `.kq` files of its directory that start with the
same `module <name>` or `program <name>` declaration — the files `kqc` compiles
together. A function declared in one file is known in the others, and the services work
across them: going to a definition opens the other file, renaming changes all of them.
Files open in the editor are read as they are in the editor, saved or not.

**A package** — a directory with a `koloq.toml` — is the workspace of the files under
it, together with the packages it depends on by `path`, and the members of the
`[workspace]` it belongs to. Within the workspace:

- going to the definition of a declaration imported from another package opens its
  source;
- finding the references of an exported declaration also searches the other units of the
  workspace that import its module. They see the module as it is in the editor, not as it
  was last built: koloq-lsp compiles it first, and analyses them against that compilation — a
  function not built yet, or just renamed, is found without `koloq build`. Without
  `--sync`, the units are searched at once, each in an actor: a unit kept analysed
  searches its own analysis, the others are analysed each by an actor of its own, within
  the bound of analyses at once; a unit that cannot be searched is left out, said in the
  log (`--log`). Renaming an exported declaration is refused (H.5): a rename is never
  partial.

**The libraries the project built, and its dependencies.** The imports of a document
of a package are also searched where `koloq` puts what the package may import — the
library files `koloq metadata` gives as its `libs` ([spec 6.21](../../tools/spec/koloq/06-commands.md#621-koloq-metadata)), for the `debug` then the
`release` profile:

- its own module, for the program of a package that is both (`src/main.kq` and the
  module it imports, in the same sources);
- the other packages of the project it declares (their library in the target directory
  of its project — the workspace root's for a member, `[build].target-dir` and
  `KOLOQ_TARGET_DIR` honoured);
- its `git`, `index` and `path` dependencies, and what they need, built in the store
  (`~/.koloq/build/`) by the toolchain on the `PATH`, as `koloq.lock` gives them.

**The policies.** A document of a package is checked against the compilation policies
`koloq` builds the package under ([spec 2.17](../../tools/spec/koloq/02-manifest.md#217-policy-the-compilation-policies-a-package-is-built-under)): the
machine's (`~/.koloq/config.toml`), the workspace root's and the package's `[policy]`. A
refusal (`KQC-E376`, chapter 142) is a diagnostic where the compiler would give it: at the
`import`, or at the use of what the policy refuses. A rule whose target names nothing in the
library it imports (a misspelt `log.FileSnk`) is a warning at that `import` (`KQC-W006`).
A policy file that does not read or is not valid is left out, and the others still apply: its
error (`KQC-E377`) is a diagnostic of that file, at its line, taken back once the file reads
again (the server reads the policies again when one changes).

A file of the package's tests (`tests/`) also gets its test dependencies, as its test
programs do. Only what the package declares is found, as with `koloq build`; and
only what was built: before the first `koloq build` such an import is not found, and the
error then says so for the package's own module: `… -- it is built from the sources of
this package: build it (koloq build) to import it here`. Going to the definition of a
declaration of a dependency in the store opens its source there.

**Installed libraries** (`KOLOQ_STD_LIB`, `KOLOQ_LIB_DIR`) are read through their
metadata and their embedded documentation. Going to the definition of one of their
declarations opens its source when you tell koloq-lsp where the sources are
(`koloq.librarySources`, or the environment variable `KOLOQ_LIB_SRC`: directories that
hold one sub-directory per module, like the standard library's `lib/std`). Without them,
it opens the library's API view, as for a dependency without its sources (below).

**A dependency without its sources** (a built package, `.kqp`: [appendix G, *Built
packages*](appendix-g-koloq.md#built-packages-kqp)), like an installed library whose sources koloq-lsp is not told, is read the same way, from its library and the documentation it embeds: the
hover and the completion work as for any other. Going to the definition of one of its
declarations opens its **API view**: a read-only `.kq` file koloq-lsp writes from that
documentation, each exported declaration with its doc comment and its signature, the
members of a type inside it, the line of the declaration selected (a constructor goes to
its class). It is kept under the store, `tmp/kqlsp-api/<16 hex digits of the library's
SHA-256>/<module>.kq`, and VS Code opens it read-only. A library that embeds no
documentation (`embed_docs = false`) has no view: the definition is not found.

---

## H.3 What each service does

**Diagnostics.** The errors and warnings are those `kqc` reports for the same text,
with the same codes and messages. Unlike `kqc`, which stops at the first syntax error,
koloq-lsp reports the errors of the rest of the file too. Doc-comment problems are
reported as warnings, with the source `koloq-doc`.

**Hover.** For a function, a class or any declaration with doc-comments: its signature,
summary, description, parameters, return value, exceptions, examples, links, and a
*View documentation* link when `koloq.docs.baseUrl` is set. For a declaration of a
library, the documentation the library embeds (`kqc --embed-docs`). For a variable or a
parameter without documentation: its type. On the path of an `import`, where the library
it names comes from, as `koloq` places it for the document's package: a module of the
package, a dependency with the version `koloq.lock` holds, the standard library, or a
*global library* with its file — and, when the package does not set `[resolution]
allow_global_libs = true`, that `koloq build` refuses it. On an import alias (`out` of
`import io as out`, in its import or in `out.println`), the same, with the name the file
gives the module said first. The signature says what the declaration is written with:
`exclusive class Handle`, `transient var reads : int32`, `fn show(track : string) handles
PlayerApi.trackChanged var`. On the symbol of an operator's declaration (`<` of `operator <
(other : T) -> bool`): that declaration. On a signal, wherever it is named (its `signal`
declaration, an `emit`, a `subscribe` or `unsubscribe`, a `handles` clause): its declaration
(`signal trackChanged(track : string)`).

```text
**geometry**: a global library (KOLOQ_LIB_DIR: `/home/u/koloq-libs/geometry.kqs`), not part of the standard library: refused, app does not set `[resolution] allow_global_libs = true`
```

**Go to definition.** Names of variables, parameters, functions, methods, attributes
(`point.x`, `self.count`, or `count` alone in a method), struct fields, enum values,
types (`typedef` included), classes called as constructors (`Counter()` goes to the
constructor), names inside formatted strings (`"{total}"`). An import alias (`out` of
`out.println`) goes to its `import io as out`. A signal named by `emit`, `subscribe`,
`unsubscribe` or `handles Type.signal` goes to its `signal` declaration, and the type before
it (`PlayerApi` of `handles PlayerApi.trackChanged`, of `subscribe PlayerApi.trackChanged
from …`) to that type; the method after `replyto` (`async a.m() replyto self.answered`) to
that method.

**Find references.** Every name of the declaration, in the order of the text, and the
declaration itself when the editor asks for it. A class is also referenced by the calls
of its constructors. An import alias: the names of its file that reach the module through
it (`out.println`, `out.Type`), and its import when the editor asks for the declaration.

**Document symbols.** The declarations of the file — functions, classes, structs,
enums, typedefs, extensions, constants, variables — with the members of each type, the
signals of an actor class or an actor interface among them (as events).
What a function declares in its body is not listed.

**Rename.** The declaration and all its uses in the unit. The new name must be a valid
name, not a keyword, and not already declared or used in the document. Renaming is
refused, with the reason, for:

- a declaration of a library, or of a file outside the unit;
- an exported declaration, or a member of an exported type (code outside the
  workspace may use it);
- a constructor (always `init`), an operator, a type parameter, a generic class or
  struct, a method that is virtual or overrides one, the entry point `main`;
- a document with errors (every name must be resolved to rename safely).

An import alias (`import io as out`) is renamed in its import and in the uses of its file,
the only place it is a name.

**Completion.** What is offered depends on what is written before the cursor:

| Before the cursor | Offered |
|---|---|
| `import ` | the installed libraries |
| `import io.` | the modules of the library `io` |
| `import encoding.json ` | `as`, to give the module another name in the file |
| `emit ` | the signals of the enclosing class and of the types it extends or implements |
| `subscribe value.`, `unsubscribe value.`, `emit Type.` | the signals of its type only |
| `value.` | the members of its type: attributes and methods of a class and its bases, fields of a struct, values of an enum, the extension methods of its type (`text.upper()`); private members only inside their class |
| `module.` | the declarations of the module |
| anything else | the parameters and variables declared before the cursor, the members of the enclosing class, the declarations of the file, the imported modules, then keywords and types |

Only names that start with the word being typed are offered.

**Signature help.** Inside the parentheses of a call: every overload of the called
function (for a class, its constructors), with the parameter the cursor is at
highlighted and the `@param` documentation of each parameter.

**Formatting.** Of the document, or of the lines of a selection. Conservative: the
tokens after it are the tokens before, and it changes only the spaces.

- The lines of a block are indented by the depth of its braces, with the editor's
  indentation (its tab size, spaces or tabs).
- A line that continues a statement (inside parentheses, after an operator) keeps its
  alignment, moved as the statement's first line is.
- The spaces that are missing are added: around `=`, `==`, `!=`, `<=`, `>=`, `->`, `await`,
  `+=`, `-=`, `and`, `or`, around the `:` of a declaration (`name : type`), after a
  comma. Those before a comma are removed.
- Spaces between two tokens are never narrowed (they may align a column), and nothing
  is changed inside a string, in an attribute (`#extern(key="…")`), or around `<`, `>`,
  `+`, `-`, `*` (a comparison or a type argument, a sign or a product: the tokens do not
  tell).
- The spaces at the end of the lines are removed (not the two of a Markdown line break
  in a doc-comment), and so are the blank lines beyond `koloq.format.keepConsecutiveBlankLines`
  (H.4) and those at the end of the file. Comments move with their line.

A document with a syntax error is not formatted.

**Code actions.** The quick fixes, each offered on its diagnostic:

| Diagnostic | Fix |
|---|---|
| `KQC-E204` on `io.` (a name that is a library, used without its import), `KQC-E205` | `import io`, after the last import |
| `KQC-E263` (a return value left unused) | `_ = ` before the call |
| `KQC-E105` (a `;` that separates nothing) | the `;` removed |
| `KQC-E276` (a method that redefines a virtual one) | `override` added |
| `KQC-E272` (`override` with nothing to override) | `override` removed |
| koloq-doc `param_mismatch` (a `@param` that names no parameter) | the `@param` removed, or renamed to the one parameter left undocumented |
| koloq-doc `returns_on_void` (`@returns` on a function that returns nothing) | the `@returns` removed |

On the line of a function, a method or a constructor: **Document** it (the comment's
skeleton above it: an empty summary to write, a `@param` per parameter, `@returns` when it
returns a value), or **Add the missing @param / @returns** to its doc-comment.

---

## H.4 Settings

The editor passes these in the `initializationOptions` of `initialize`, under `koloq`
(VS Code reads them from its settings of the same names, but for
`koloq.languageServer.librarySources` and `koloq.languageServer.maxUnits`):

| Option | Meaning |
|---|---|
| `koloq.docs.baseUrl` | the address of the documentation site generated by `koloq-doc`: hovers link to the page of the declaration |
| `koloq.librarySources` | the directories of the sources of the installed libraries (default: `KOLOQ_LIB_SRC`, a `:`-separated list, `;` under Windows) |
| `koloq.format.keepConsecutiveBlankLines` | the most consecutive blank lines formatting keeps (default 1) |
| `koloq.maxUnits` | the most units kept analysed at once without `--sync` (default 4, at least 1) |

koloq-lsp counts the columns of positions in UTF-16 code units, as the protocol does by
default; an editor that offers UTF-8 first gets UTF-8.

---

## H.5 Limitations

- The documentation of the document's own declarations is shown only when the file has
  no syntax error.
- References in other units of the workspace need the document's module to compile; when
  it does not (an error in it), they are searched through its library as last built.
  A declaration imported from another module of the workspace is searched through that
  module's library as last built.
- An import of the project's libraries and its dependencies sees them as of the last
  `koloq build` (`koloq fetch` fetches the sources, not the libraries); an editor that
  does not send `workspace/didChangeWatchedFiles` shows the change once the document is
  edited.
- An import of a global library ([appendix G](appendix-g-koloq.md)) is resolved like
  `kqc` resolves it, whether the package allows global libraries or not: refused by
  `koloq build`, it is no error in the editor — its hover says it is refused, the build
  reports the error.
- Renaming an exported declaration is refused even inside a workspace.
- Without `--sync`, a request sent right after a change may be answered from the
  previous version of the document.
