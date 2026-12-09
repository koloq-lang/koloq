# Koloq Shell Module Demonstrator

This demonstrator highlights the interactive shell engine, command-line interpreter, and execution pipeline provided by `import shell`. It showcases how to embed a custom management REPL or administration shell inside a Koloq application.

---

## Key Features Covered

1. **Command History & Search**:
   - Ring-buffer history tracking with `shell.History(capacity)`.
   - Automatic consecutive duplicate suppression.
   - Substring searching across past commands via `hist.search_substring(...)`.

2. **Lexer, Parser & Pipeline Engine**:
   - Environment and shell variable interpolation: `$VAR`, `${VAR}`, and fallback expressions (`${VAR:-default}`).
   - Multi-token argument splitting with quote handling.
   - Parsing pipelines (`|`) and redirection streams (`>`, `>>`, `<`) into an `ExecutionPlan`.

3. **Custom Command Architecture**:
   - Extending `shell.Command` base class with custom execution logic (`execute(ctx : CommandContext) -> int32`).
   - Defining command metadata, usage patterns, aliases (`add_alias`), and examples (`add_example`).
   - Generating standard UNIX man-style manual pages automatically with `cmd.format_help(true)`.

4. **Embedded Shell Runtime**:
   - Registering user-defined commands into `shell.Shell()`.
   - Managing runtime shell variables with `set_var` / `get_var`.
   - Defining dynamic command aliases (`set_alias`).
   - Executing commands, aliases, subcommands, and built-ins (`echo`, `clear`) via `sh.eval(...)`.

5. **Auto-Completion Proposals**:
   - `shell.CommandCompleter`: Suggests shell commands, aliases, and built-in operations for line-starting words.
   - `shell.WordCompleter`: Suggests domain-specific nouns, options, or entity names with documentation snippets.

---

## Source Files

- [main.kq](src/main.kq): Complete demonstrator program.

---

## Building and Running

This demo is a package of the demos workspace (see [the demos README](../README.md#running-the-demos)).
With the Koloq environment initialized, from this directory:

```bash
koloq run
```

or from `doc/lang/demo/`: `koloq run -p shell_demo`. koloq builds the demo (and what it depends on)
into `doc/lang/demo/target/debug/`, then runs it.

