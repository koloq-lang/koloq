# 3. Results and diagnostics

**Status: draft.**

## 3.1 How a result is carried

1. A tool's result is one JSON object (chapter 2), written as the text of the single
   `text` item of the MCP result's `content`, with `isError` false.
2. The object is compact JSON, on one line, its keys in the order chapter 2 gives them.
   Every key chapter 2 names is present, empty (`""`, `[]`) or `null` when it has no
   value.
3. The same object is also sent as the result's `structuredContent` (the `mcp` module's
   structured output); the text stays, for the clients that read only the
   text. An error of the call (3.3) has no `structuredContent`. **Deviation:** the tools
   do not declare an `outputSchema` (chapter 2 describes each result).

## 3.2 The diagnostic object

The compiler's diagnostic as `kqc --diagnostics=json` writes it (kqc specification, 6.4),
with one key more, `guide`:

| Key | Type | Meaning |
|---|---|---|
| `file` | string | the file, as the result's tool names it (2.2 rule 4, 2.7 rule 2); empty when the diagnostic has no place |
| `line`, `column` | integers | where the span starts, from 1; columns count characters; `0` without a place |
| `end_line`, `end_column` | integers | the position just after the span's last character; equal to the start for an empty span |
| `severity` | string | `error`, `warning` or `note` |
| `code` | string | the stable code (`KQC-E204`, `KQC-W100`): the guide's appendix I explains it |
| `message` | string | the message, as `kqc` prints it after the code |
| `notes` | array | each `{ "file", "line", "column", "message" }`: the `note:` lines |
| `suggestion` | string | the `help:` line, without `help: `; empty when there is none (rule 4) |
| `guide` | string | where the guide explains the code: its entry of appendix I (`lang/guide/appendix-i-error-codes.md#kqc-e264--mutating-method-on-an-immutable-receiver`: the file, then the anchor of its heading as GitHub makes it), its path in the Markdown archive (2.21 rule 1); empty for a code without one (rule 5) |

1. The object holds what `kqc` prints, nothing less: the same diagnostics, the same order,
   the same messages. A client may rebuild `kqc`'s text from it, the source line and the
   caret excepted. `guide`, and a `suggestion` of rule 4, are what `koloq-mcp` adds.
2. A unit's `(<n> more not shown)` line (kqc specification, 6.3) becomes a last
   diagnostic of severity `note`, code `""`, with that message.
3. `kqc --diagnostics=json` writes the same object, `guide` excepted, one a line (kqc
   specification, 6.4): the kqc specification holds the keys, this section
   only what `koloq-mcp` adds.
4. **Close names.** For a name the compiler does not know — an identifier (`KQC-E204`), a
   member, a module — whose diagnostic has no `suggestion`, `koloq-mcp` gives one: up to five
   names that exist, from the index `koloq_doc` uses (2.5 rule 7), first the members of the
   same type or the names of the same module, by edit distance (`remove_at` → `did you
   mean remove?`, `fs.create_dir_all` → `fs.mkdir_all`). The compiler gives one itself for a
   name within a few edits of a declared one: `koloq-mcp` keeps that message,
   and adds its own only when the compiler gave none.
5. `guide` is read from the guide's appendix I, in the Markdown archive (2.21
   rule 1): a code it has an entry for gets the entry's file and anchor. Without the
   archive, `guide` is empty.

## 3.3 Errors

There are three kinds of failure, and each is told one way:

1. **What the tool reports is not an error.** A snippet that does not compile, a program
   that fails, a test that fails, a search without result: the call succeeds, and the
   result says so (`ok`, `compiled`, `exit_code`, `failed`). An assistant reads them as
   answers, not as a broken tool.
2. **An error of the call** — arguments that do not match the schema, a rule of chapter 2
   broken (`source` and `files` together, a path with `..`, a snippet too large), a symbol
   not found, an `koloq` error, the project gone — is a result with `isError` true, whose
   text is the message alone: one sentence, saying what is wrong and, when it is known,
   what to do (`did you mean …`, `run koloq lock`).
3. **An error of the protocol** — an unknown tool, a request that is not one — is a
   JSON-RPC error, as the `mcp` module answers it (`-32602` for an unknown tool,
   guide chapter 134).
4. An internal error of `koloq-mcp` (an exception that a tool did not expect) is an error of
   the call: `koloq-mcp internal error: <message>`, logged with the tool's name (1.4). The
   server keeps running.
