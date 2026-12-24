# `koloq-lsp`: the language server

**Status: written in part (beta).** This document defines the methods that are the
server's own. The services it gives through the standard methods of the
[Language Server Protocol](https://microsoft.github.io/language-server-protocol/), its
command line and its settings are described in the guide
([appendix H](../../lang/guide/appendix-h-koloq-lsp.md)).

Conventions: [those of the tool specifications](README.md). Tests: the LSP sessions of
`toolchain/tests/lsp/sessions` (the native suite's stage `lsp`).

## 1. The server's own methods

1. A method the protocol does not define, and that `koloq-lsp` answers, is named under the
   prefix **`koloq/`**. *(tested by the sessions below)*
2. There are four, all requests from the client. Three show the server's state **for its
   tests**: an editor does not need them, and what they answer may change with the server.
   The fourth, `koloq/actorClasses`, is for editors: its form is stable.

| Method | Answers |
|---|---|
| [`koloq/text`](#11-koloqtext) | the text of an open document, as the server has it |
| [`koloq/analysis`](#12-koloqanalysis) | what the last analysis of a document holds |
| [`koloq/nodeAt`](#13-koloqnodeat) | the name at a position, and its declaration |
| [`koloq/actorClasses`](#14-koloqactorclasses) | the classes and functions of a package |

The first three take the document as the protocol's requests do, `textDocument.uri`.

### 1.1 `koloq/text`

Parameters:

```json
{"textDocument": {"uri": "file:///tmp/a.kq"}}
```

Result: a string, the whole text of the document with the changes received so far; `null`
when the document is not open. *(tested by `documents_utf8.jsonl`,
`documents_utf16.jsonl`)*

### 1.2 `koloq/analysis`

Parameters: as `koloq/text`.

Result: `null` when the document is not open, else an object:

| Field | Type | Meaning |
|---|---|---|
| `version` | integer | the version of the document the analysis was made from |
| `complete` | boolean | whether the analysis is complete |
| `failure` | string | why the analysis failed; `""` when it did not |
| `errors` | integer | how many of the diagnostics are errors |
| `diagnostics` | integer | how many diagnostics there are |
| `declarations` | integer | how many functions, classes, structs and enums the document's text declares |

```json
{"version": 1, "complete": true, "failure": "", "errors": 0, "diagnostics": 0, "declarations": 2}
```

*(tested by `analysis.jsonl`)*

### 1.3 `koloq/nodeAt`

Parameters: a document and a position, as `textDocument/hover` takes them.

```json
{"textDocument": {"uri": "file:///tmp/a.kq"}, "position": {"line": 5, "character": 25}}
```

Result: `null` when there is no name at the position (the cursor on it, or just past it),
or when the document is not open; else an object:

| Field | Type | Meaning |
|---|---|---|
| `name` | string | the name |
| `line` | integer | its line, from 0 |
| `character` | integer | the column it starts at, from 0 |
| `declaration` | string | the name of its declaration; absent when the analysis gives none |
| `declarationLine` | integer | the line of the declaration, from 0; absent with `declaration` |

The lines are those of the text that was analysed: the document's own when it is analysed
alone. *(tested by `positions.jsonl`; a document of a unit of several files is untested)*

```json
{"name": "total", "line": 6, "character": 11, "declaration": "total", "declarationLine": 5}
```

### 1.4 `koloq/actorClasses`

What the checks of a package's manifests read of its code
([koloq spec 2.19](koloq/02-manifest.md#219-configuration-schemas-tables-koloq-checks-without-knowing-them) rule 8), from its sources as they are now: an editor
completes the `class`, `factory` and `expose` values of an Actor Mesh manifest from it.

Parameters: a file or a directory of the package (its `koloq.toml`, one of its sources, its
directory), not necessarily open.

```json
{"uri": "file:///home/me/shop/koloq.toml"}
```

Result: `null` outside a package (no `koloq.toml` at or above it) or for a virtual
workspace; else an object:

| Field | Type | Meaning |
|---|---|---|
| `package` | string | the package's name |
| `modules` | array of strings | the modules its sources declare, sorted |
| `classes` | array of objects | its classes and interfaces, sorted by name (below) |
| `functions` | array of objects | its functions, sorted by name: `name`, `signature` |

A class:

| Field | Type | Meaning |
|---|---|---|
| `name` | string | its name, qualified by its module (`shop.store.Store`) |
| `actor` | boolean | an actor class or an actor interface |
| `interface` | boolean | an interface |
| `parents` | array of strings | what it extends and implements, qualified, in the order written |
| `interfaces` | array of strings | the actor interfaces it is or derives from, through the libraries it links too, sorted |
| `members` | array of strings | its public methods: an interface's messages |

A function's `signature` is written as the metadata writes it, the types qualified:
`fn (string) -> shop.Cart`, `fn () -> shop.Cart` (no `-> ...` when it returns nothing).

```json
{"package": "shop", "modules": ["shop", "shop.store"],
 "classes": [{"name": "shop.Cart", "actor": true, "interface": false,
              "parents": ["root.Actor", "shop.CartApi"], "interfaces": ["shop.CartApi"],
              "members": ["add", "total"]}],
 "functions": [{"name": "shop.open", "signature": "fn (string) -> shop.Cart"}]}
```

1. Only what the modules export is given, as a build's library holds it.
2. The texts are the open documents' when they are open, else the files' (`[build].source-dir`):
   nothing needs to be built. Each unit is analysed as the compiler analyses it, and its
   metadata read as a library's: the names and signatures are those a build gives.
3. A unit whose imports are not found gives nothing: a module of the package that imports
   another one of it, while the package has never been built. An error in a body does not
   stop it.
4. The answer is kept and given again while what it was read from is the same: the texts of
   the package's open sources, the dates of modification and sizes of the others, of its
   `koloq.toml` and of the libraries it links and of the standard library. An edit of an open
   source, a file saved, added or removed: it is read again. A library built again in the
   directories the server found for the package is read again too; the directories themselves
   are found again only after `workspace/didChangeWatchedFiles` (a library built elsewhere, a
   new lock), as for the analyses. An edit of the open `koloq.toml` that is not saved does not
   count. With `"counts": true` in its params, the answer also holds `cache`: how many answers
   were read (`reads`) and given again (`hits`) since the server started, for the tests.
   *(tested by `actor_classes_cache.jsonl`)*
5. Without `--sync` it is read outside the server's handling of the messages: the requests
   after it are answered meanwhile. It can be cancelled (`$/cancelRequest`): it is answered
   `RequestCancelled` at once, and the reading already started goes on to its end -- its answer
   is dropped, and kept for the next request (rule 4). *(tested by `async/actor_classes_cancel.jsonl`)*

*(tested by `actor_classes.jsonl`, `actor_classes_cache.jsonl`, `async/actor_classes_cancel.jsonl`)*

## 2. Identifiers the server sends

*Note.* When the editor registers file watchers dynamically, the server sends
`client/registerCapability` once initialized, as a request whose `id` is the string
`"koloq/watch"`, for the registration `koloq-imports`. `koloq/watch` is that identifier,
not a method. *(tested by `watch_registration.jsonl`)*
