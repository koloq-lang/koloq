# Koloq CLI Module Demonstrator

This demonstrator illustrates the declarative command-line argument parser provided by `import cli`. It shows how to structure a full DevOps / Cloud Orchestrator CLI (`koloqctl`) featuring subcommands, typed options, defaults, multi-value arguments, short-flag combining, and automated help generation.

---

## Key Features Covered

1. **Parser Configuration & Subcommands**:
   - Creating root parsers via `cli.Parser.create(name, description)`.
   - Registering subcommands hierarchically using `parser.add_subcommand(subcmd, description)`.
   - Inspecting active subcommands with `parsed.subcommand()` and `parsed.subcommand_args()`.

2. **Rich Option Typing**:
   - Boolean flags: `add_flag("verbose", "v", "...")`.
   - Typed options: `add_option("...", ArgKind.STRING / INT / FLOAT)`.
   - Defaults: `add_option_default("port", "p", ArgKind.INT, cli.int_val(8080), "...")`.
   - Choice sets: `add_choice("env", "e", ["development", "staging", "production"], "...", true)`.
   - Repeatable / Multi arguments: `add_multi("tag", "t", ArgKind.STRING, "...")`.

3. **POSIX Parsing Semantics**:
   - Short flag combining (e.g. `-vd` expands to `-v -d`).
   - Equal-sign assignment syntax (`--env=production`, `--cpu-limit=3.2`).
   - Space-separated options (`-r 6`).
   - The `--` delimiter to terminate option parsing and treat remaining arguments as positional tokens.

4. **Dynamic Help & Documentation**:
   - Dynamic terminal column alignment and formatted help screens (`parser.usage()`, `parser.help_text()`).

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

or from `doc/lang/demo/`: `koloq run -p cli_demo`. koloq builds the demo (and what it depends on)
into `doc/lang/demo/target/debug/`, then runs it.

