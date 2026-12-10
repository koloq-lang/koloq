# Demo: `ai.acp` — the Agent Client Protocol, both sides

## Overview
One program, both sides of ACP:
1. **The agent**: started with `agent`, it serves `ai.Agent`s on its standard input and
   output (`ai.acp.Server`), one per session, on a scripted model; creating a file needs
   the client's permission.
2. **The client**: started without, it starts itself again as the agent
   (`ai.acp.Client.start`), opens a session with an MCP server (`McpServer`), runs two turns,
   prints the agent's updates, and grants the permission once (`on_permission`,
   `option_of("allow_once")`).

To drive a real agent instead, start it the same way: `ai.acp.Client.start(process.Command.create("agy").arg("acp"))`.

## Structure
- `src/main.kq`: the agent's tool and loop, the server, the client and its handler.

## Building and Running

This demo is a package of the demos workspace (see [the demos README](../README.md#running-the-demos)).
With the Koloq environment initialized, from this directory:

```bash
koloq run
```

or from `doc/lang/demo/`: `koloq run -p ai_acp_demo`. The client starts the agent with `kqvm`
(`KOLOQ_KQVM` names another).

## Sample Output
```text
==================================================
   Koloq Demo: ai.acp (Agent Client Protocol)
==================================================
1. Connected to tidy-agent 0.1.0 (ACP v1)
2. Session session-1
3. First turn
   agent: I work in /work/repo, with the MCP servers koloq.
   stop: end_turn
4. Second turn
   tool call create_file (pending)
   the agent asks to run create_file {"path":"CHANGELOG.md"}; options: Allow | Always allow create_file | Reject
   granted once
   tool call completed: created CHANGELOG.md
   agent: CHANGELOG.md is there.
   stop: end_turn
```
