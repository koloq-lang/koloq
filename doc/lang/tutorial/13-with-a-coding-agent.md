# 13. With a coding agent

A coding agent (Claude Code, Codex, Gemini CLI…) writes code from what it knows. Koloq
is new to it: left alone, it guesses. The toolchain gives it two things so that it does
not have to: **skills**, which teach it the language and the tools, and **`koloq-mcp`**, a
server through which it checks, runs and looks up code for real.

## The skills

The toolchain ships skills for coding agents: `koloq-project` (start here), `koloq-syntax`,
`koloq-pitfalls`, `koloq-build`, `koloq-test`, `koloq-debug`… Each is a short document an agent reads
when its task calls for it. Make them visible to the agents of your user account:

```sh
koloq skills install --user
```

It links each skill into `~/.claude/skills/` (Claude Code) and `~/.agents/skills/` (the
Agent Skills format that other agents read). `koloq skills list` shows them, `koloq skills
check` says which no longer match the installed toolchain, after an upgrade.

For one project only, `koloq skills install --project`, in the project, puts them in the
project, with a `CLAUDE.md`, an `AGENTS.md` and a `.mcp.json` when they do not exist.

## The MCP server

`koloq-mcp` speaks the Model Context Protocol on its standard input and output; an agent starts
it and calls its tools. With it, an agent checks a piece of code and gets the compiler's
diagnostics, runs it with a time and memory limit, looks up the standard library and the
guide, builds and tests the project, and debugs a program.

Declare it for the `shop` project, in `.mcp.json` at its root (`koloq skills install
--project` writes this file):

```json
{ "mcpServers": { "koloq-mcp": { "command": "koloq-mcp", "args": [] } } }
```

or, for Claude Code, with one command:

```sh
claude mcp add koloq-mcp -- koloq-mcp
```

Then ask the agent for a change, for instance: *add a command `shop stock` that prints the
stock levels, with a case in `tests/cases.toml`*. It reads the skills, writes the code,
checks it with `koloq-mcp`, and runs `koloq test` before saying it is done.

## What you learned

- `koloq skills install` gives coding agents the skills of the toolchain.
- `koloq-mcp` lets an agent check, run and look up Koloq code instead of guessing.

**Read next**: [the `koloq-mcp` appendix](../guide/appendix-k-koloq-mcp.md), the `koloq skills`
command in [the `koloq` appendix](../guide/appendix-g-koloq.md#maintenance-and-diagnostics).
Next step: [14. Working in VS Code](14-working-in-vs-code.md).
