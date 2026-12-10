# 5. Clients

**Status: draft.**

## 5.1 Declaring `koloq-mcp`

`koloq-mcp` is started by the client, with the project as current directory. The client
must find `koloq-mcp` and the toolchain: either the activated environment is on its `PATH`, or
the declaration gives the full path of `$KOLOQ_STD_BIN/koloq-mcp` (5.2).

**Claude Code**, for a project, in `.mcp.json` at its root:

```json
{ "mcpServers": { "koloq-mcp": { "command": "koloq-mcp", "args": [] } } }
```

or by command: `claude mcp add koloq-mcp -- koloq-mcp`.

**Antigravity**: `agy mcp add koloq-mcp koloq-mcp`, with `--read-only` or `--no-run` after `--` if
wanted (`agy mcp add koloq-mcp -- koloq-mcp --no-run`). Antigravity reads its MCP servers from its
configuration files only: one declaration serves every conversation.

**Per conversation.** A hub that drives several assistants gives each conversation its
own server, started in that conversation's folder or git worktree (1.2 rules 6 and 7):
- Claude Code: `claude --mcp-config <file>`, a file of the `.mcp.json` form above, with
  `"args": ["--project", "<dir>"]` and, outside a task, `"--read-only", "--no-run"`;
- Gemini CLI: in its ACP mode (`gemini --acp`), the `mcpServers` of `session/new`, with
  the same command and arguments.

1. A declaration that the client keeps for every project (user scope) starts `koloq-mcp` in
   whatever directory the client runs; the project is then found from there (1.2 rule 2),
   or there is none.
2. `koloq skills install --project` writes this `.mcp.json` at the project's root (for
   the target `claude`, or all targets, the default) when there is none; an existing
   `.mcp.json` that does not name `koloq-mcp` is kept, and the command says to declare the
   server in it.

## 5.2 Environment

| Variable | Meaning |
|---|---|
| `KOLOQ_STD_LIB` | the standard library: compiled against, and read for `koloq_doc` and `koloq_search_stdlib`; without it, or without the directory it names, `koloq-mcp` stops at start (1.5): `koloq-mcp: error: KOLOQ_STD_LIB is not set (the standard library): set it, or run the koloq-mcp of an installed toolchain, whose VM sets it` |
| `KOLOQ_STD_DOC` | the toolchain's documentation; `koloq-mcp` reads its Markdown archive, `koloq-doc-md.zip` (the user guide and the language specification), for `koloq_search_guide` (2.21) and the diagnostics' `guide` (3.2), and its `skills/` for the prompts; the archive is optional in the toolchain, and without the variable there is none: without it, `koloq_search_guide` answers that the guide is not installed, `guide` is empty, and nothing else changes (2.21 rule 2) — not an error at start |
| `KOLOQ_STD_BIN` | where `kqvm`, `kqc` and the debug adapter `koloq-vm-c99-dap` (4.7) are; without it, `koloq-mcp` stops at start, as for `KOLOQ_STD_LIB` |
| `KOLOQ_HOME`, `KOLOQ_INDEX_URL`, `KOLOQ_TARGET_DIR` | read by the project tools, as `koloq` reads them (koloq specification, 7.1) |
| `KOLOQ_RESOURCE_PATH`, `KOLOQ_DATA_HOME` | set for the program that `koloq_run`, and `koloq_debug` with `project`, run, as `koloq run` sets them (4.4); not for a snippet run by `koloq_run_snippet` (4.2) |

`koloq-mcp` does not look for the toolchain next to itself: the VM of an installed toolchain sets
`KOLOQ_STD_LIB`, `KOLOQ_STD_BIN` and `KOLOQ_STD_DOC` when they are not set (`kqvm`
specification), so a client that runs the toolchain's `koloq-mcp` by its full path needs no other
set-up; an activated development environment sets them too.
