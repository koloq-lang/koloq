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
2. There are three, all requests from the client. They show the server's state **for its
   tests**: an editor does not need them, and what they answer may change with the server.

| Method | Answers |
|---|---|
| [`koloq/text`](#11-koloqtext) | the text of an open document, as the server has it |
| [`koloq/analysis`](#12-koloqanalysis) | what the last analysis of a document holds |
| [`koloq/nodeAt`](#13-koloqnodeat) | the name at a position, and its declaration |

Each takes the document as the protocol's requests do, `textDocument.uri`.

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

## 2. Identifiers the server sends

*Note.* When the editor registers file watchers dynamically, the server sends
`client/registerCapability` once initialized, as a request whose `id` is the string
`"koloq/watch"`, for the registration `koloq-imports`. `koloq/watch` is that identifier,
not a method. *(tested by `watch_registration.jsonl`)*
