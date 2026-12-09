# A notes server for assistants, and the clients that use it (`mcp`)

A small MCP server keeps a user's notes. An assistant (Claude Code, an IDE, an agent
written in Koloq) connects to it and gives its tools to its model.

## What it shows

1. **The server** (`mcp.Server`):
   - two tools, `add_note` and `find_notes`; the second returns JSON with a declared
     schema (`set_output_schema`), sent as `structuredContent`;
   - a resource, `notes://all`, that a client reads and gives its model;
   - a prompt, `summarize`, that a client shows the person as a command.
2. **A client** (`mcp.Client`), connected to the server in this process by a
   transport that hands each message to `Server.handle`:
   - the revision agreed (`2026-07-28`), the lists and the calls;
   - a tool error, which is a result the model can correct itself from;
   - an unknown tool, which is a protocol error (`McpException`, `-32602`).
3. **A model** (scripted with `ai.testing.MockModel`) that uses the server's tools
   through an `ai.AgentLoop`, as an assistant does: the server's tools are
   `ai.Tool`s on the client's side too.

## Building and Running

This demo is a package of the demos workspace (see [the demos README](../README.md#running-the-demos)).
With the Koloq environment initialized, from this directory:

```bash
koloq run
```

or from `doc/lang/demo/`: `koloq run -p mcp_demo`. koloq builds the demo (and what it depends on)
into `doc/lang/demo/target/debug/`, then runs it. The output is the same every run.

**For a real assistant**, `--stdio` makes the program the server, on standard input
and output. To add it to Claude Code, for example:

```bash
claude mcp add notes -- kqvm /path/to/doc/lang/demo/target/debug/mcp_demo.kqx --stdio
```

The notes live as long as the server: this demo keeps them in memory.

See [`mcp_oauth/`](../mcp_oauth/) for a server shared over HTTP and protected by OAuth.
