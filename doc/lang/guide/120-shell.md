# 120. `shell`

`shell` is an interactive shell engine, REPL, and command execution framework.
It provides full-featured interactive terminal line editing, persistent history,
context-sensitive auto-completion, live syntax highlighting, UNIX man-style formatted
help pages with an interactive pager, and command pipelines with I/O redirection,
variable expansion, and external process fallback.

```koloq
import shell
import cli
import io
```

`shell` is built entirely in pure Koloq, leveraging [`term`](98-term.md) for terminal
manipulation and raw mode input, [`process`](74-process.md) for spawning external
binaries, and [`cli`](97-cli.md) for option parsing in commands.

---

## 120.1 Architecture Overview

The `shell` architecture separates input capture, syntax parsing, command resolution,
and output rendering into focused components:

```
                  +-----------------------------------+
                  |           LineReader              |
                  |  (Prompt, History, Completer,     |
                  |   Highlighter, Raw Key Input)     |
                  +-----------------+-----------------+
                                    | raw input line
                                    v
                  +-----------------------------------+
                  |           ShellParser             |
                  |  (Tokenize, Tilde / $VAR expand,  |
                  |   Pipelines '|', Redir '>', '>>') |
                  +-----------------+-----------------+
                                    | ExecutionPlan
                                    v
+---------------------------------------------------------------------+
|                              Shell                                  |
|                                                                     |
|   +-----------------------+              +----------------------+   |
|   |   Registered Commands |              |    External PATH     |   |
|   |  (Builtins & Custom)  |  --miss-->   |      Processes       |   |
|   +-----------+-----------+              +----------+-----------+   |
|               |                                     |               |
|               v                                     v               |
|       Command.execute(ctx)                 process.Command.run()    |
|   (I/O Streams: in, out, err)                                       |
+---------------------------------------------------------------------+
```

| Component | Responsibility |
|---|---|
| `Shell` | The master session orchestrator, command registry, alias table, and variable store |
| `Command` | Base class for user-defined commands, subcommand trees, and help pages |
| `CommandContext` | Encapsulates invocation arguments, variables, and standard I/O stream writers |
| `LineReader` | Interactive line editor: cursor movement, history navigation, and tab completion |
| `PromptBuilder` | Generates the primary and continuation prompts (a right-aligned status is stored, not drawn) |
| `ShellParser` | Tokenizer and planner supporting pipes (`|`), redirections of standard output and input (`>`, `>>`, `<`), and control operators (`&&`, `||`, `;`) |
| `CommandCompleter` | Tab-completion engine: registered commands and aliases for the first word, then the command's own `complete_args` |
| `ShellHighlighter` | Live syntax highlighter coloring keywords, commands, flags, strings, and operators |
| `History` | In-memory and file-backed command history with navigation and search |

---

## 120.2 The `Shell` Engine & REPL Lifecycle

The `Shell` class orchestrates the execution loop, manages state, and dispatches
parsed commands to registered handlers or external processes.

```koloq no-check
shell.Shell() / shell.Shell(prompt_str: string)
var reader : LineReader          // the line editor: history, completer, highlighter, validator, prompt
var banner : string              // printed once by run()
var last_exit_code : int32
fn run() var -> int32
fn eval(line: string) var -> int32         // one line: pipes, redirections, `&&`, `||`, `;`
fn eval_file(file_path: string) var -> int32
fn add_command(cmd: Command) var
fn set_alias(alias_name: string, target_command: string) var / remove_alias(alias_name: string) var
fn set_var(name: string, value: string) var / remove_var(name: string) var
fn get_var(name: string, default_val: string = "") -> string   // a shell variable, else the environment
virtual fn pre_cmd(line: string) / post_cmd(line: string, exit_code: int32, duration_ms: int64) / on_interrupt()
```

### Creating and Running a Shell

```koloq
var sh : shell.Shell = shell.Shell("$ ")
sh.banner = "Welcome to Koloq Shell v1.0\nType 'help' for available commands.\n\n"
```

Run the interactive loop (it reads until the user leaves, or until the end of its input, which ends it with the status of the last command):

```koloq no-check
var exit_code : int32 = sh.run()
```

### Direct Evaluation

Commands and scripts can be evaluated programmatically without running an interactive
prompt:

```koloq
// Evaluate a single line
var code : int32 = sh.eval("pwd")

// Evaluate a script file line by line
var script_code : int32 = sh.eval_file("scripts/setup.sh")
```

### Lifecycle Hooks

Subclass `Shell` to intercept command execution or handle user interrupts:

```koloq
class MonitoredShell extends shell.Shell {
    fn init(prompt_str : string) var {
        super.init(prompt_str)
    }

    override fn pre_cmd(line : string) {
        // Called immediately before parsing and executing a line
    }

    override fn post_cmd(line : string, exit_code : int32, duration_ms : int64) {
        // Called after execution with timing metrics
        if exit_code != 0 {
            io.eprintln("Command failed with exit code: {exit_code}")
        }
    }

    override fn on_interrupt() {
        // Called on Ctrl-C at the prompt, once the line is dropped and `^C` written
        io.println("(interrupted: type 'exit' to leave)")
    }
}
```

### Environment and Variables

The shell maintains internal session variables separate from OS environment variables:

```koloq
sh.set_var("TARGET_ENV", "production")
var env_val : string = sh.get_var("TARGET_ENV", "development")
sh.remove_var("TARGET_ENV")

// Aliases
sh.set_alias("ll", "ls -l")
sh.remove_alias("ll")
```

---

## 120.3 Writing Custom Commands

All shell commands inherit from the `Command` base class. Commands implement `execute`
and optionally override `complete_args` to provide dynamic tab completion.

```koloq no-check
shell.Command(name: string, description: string = "", usage: string = "", category: string = "General")
var man_page : string              // a longer description for `help <name>`
var see_also : array<string>       // related commands, listed by `help <name>`
fn add_alias(alias_name: string) var / add_example(example_str: string) var
fn add_subcommand(sub: Command) var / with_parser(parser: cli.Parser) var
virtual fn execute(ctx: CommandContext) -> int32      // an override may take `var ctx` to write to it
virtual fn complete_args(ctx: CompletionContext) -> array<Completion>
fn format_help(detailed: bool = true) -> string    // the manual page `help` shows

// CommandContext
var shell : Shell
var args : array<string>           // args[0] is the command name
fn print(text: string) var / println(text: string) var / eprintln(text: string) var
fn get_var(key: string, default_val: string = "") -> string
```

`shell.HelpFormatter.format_command_help(cmd, detailed)` and `format_index(commands)` give
the texts `help` shows, and `shell.HelpPager.display(content, title = "Help", force_pager =
false)` shows a text in the pager when it does not fit the terminal (or prints it when the
output is not a terminal).

### Basic Command Implementation

```koloq
class GreetCommand extends shell.Command {
    fn init() var {
        super.init("greet", "Prints a friendly greeting", "greet <name>", "Greetings")
        self.add_alias("hello")
        self.add_example("greet World")
        self.add_example("greet --shout Developer")
    }

    override fn execute(var ctx : shell.CommandContext) -> int32 {
        if ctx.args.len() < 2 {
            ctx.eprintln("greet: missing required name argument")
            return 1
        }
        var name : string = ctx.args[1]
        ctx.println("Hello, " + name + "!")
        return 0
    }
}
```

Register the command with your shell instance:

```koloq
sh.add_command(GreetCommand())
```

### Integrating with `cli.Parser`

Commands can attach a [`cli.Parser`](97-cli.md) to automatically integrate structured
option parsing and enrich the generated manual page:

```koloq
class BuildCommand extends shell.Command {
    var parser : cli.Parser

    fn init() var {
        super.init("build", "Compiles source packages", "build [options] [target]", "Build")
        self.parser = cli.Parser.create("build", "Build toolchain")
        _ = self.parser.add_flag("release", "r", "Build in release mode")
        _ = self.parser.add_option("jobs", "j", cli.ArgKind.INT, "Parallel job count", false)
        _ = self.parser.add_positional("target", cli.ArgKind.STRING, "Build target", false)
        self.with_parser(self.parser)
    }

    override fn execute(var ctx : shell.CommandContext) -> int32 {
        try {
            var p : cli.Parser = clone self.parser    // parse() changes the parser, and execute() is not `var`: a copy is parsed
            var parsed : cli.ParsedArgs = p.parse(ctx.args)
            var is_release : bool = parsed.get_bool("release")
            var target : string = "all"
            if parsed.has("target") {
                target = parsed.positional("target").as_string()
            }
            ctx.println("Building target '{target}' (release={is_release})")
            return 0
        } catch (e : root.Exception) {
            ctx.eprintln("build: " + e.message)
            return 1
        }
    }
}
```

### Subcommands

Commands can form hierarchical subcommand trees:

```koloq
var docker : shell.Command = shell.Command("docker", "Container management", "docker <cmd>")
docker.add_subcommand(shell.Command("ps", "List running containers"))
docker.add_subcommand(shell.Command("run", "Run a container image"))
sh.add_command(docker)
```

---

## 120.4 Line Editing & Terminal Interaction

The interactive editor (`LineReader`) captures keystrokes in terminal raw mode, providing
a familiar UNIX shell editing experience.

### Editing

`LineReader` edits one line with the keys below (an Emacs-like set; there is no vi mode):

| Key Binding | Action |
|---|---|
| `Left` / `Right` | Move cursor backward / forward by one character |
| `Home` / `Ctrl-A` | Jump to the beginning of the line |
| `End` / `Ctrl-E` | Jump to the end of the line |
| `Up` / `Down` | Browse previous / next command history |
| `Backspace` | Delete the character before the cursor |
| `Ctrl-K` | Erase from the cursor to the end of the line |
| `Ctrl-U` | Erase from the beginning of the line to the cursor |
| `Ctrl-W` | Erase the word before the cursor (words are separated by blanks) |
| `Ctrl-D` | On an empty input, end it; else delete the character under the cursor |
| `Ctrl-R` | Search the command history backwards (below) |
| `Tab` | Trigger auto-completion (a plain list of the proposals) |
| `Enter` | Submit command line for execution |
| `Ctrl-C` | Print `^C`, cancel the current input line and call `Shell.on_interrupt` |

In an input of several lines, "the line" is the one the cursor is on. What `Ctrl-K`,
`Ctrl-U` and `Ctrl-W` erase is not kept: there is no `Ctrl-Y`. Any other `Ctrl` or `Alt`
key does nothing.

The editor draws the input again as it changes, over as many rows as it takes: a line wider
than the terminal goes on the next row, and `Left` and `Backspace` cross rows and lines. An
input taller than the terminal shows the rows around the cursor, without colors, and is
written whole once submitted.

What is typed or pasted ahead, while a command runs or in the same paste as an `Enter`, is
not lost: each line is read in turn, by the next `read_line` or by whatever reads the
standard input first.

Without a terminal (input from a pipe or a file), the end of the input ends `run()` with
the status of the last command. At a terminal, `Ctrl-D` on an empty input does the same:
`read_line` raises `shell.ExitRequestedException` for both. On a continuation line still
empty, `Ctrl-D` returns the input as it is; on any other line it deletes the character under
the cursor, and at the end of the line it does nothing.

### Searching the History

`Ctrl-R` shows ``(reverse-i-search)`':`` in place of the line. Each character typed goes into
the text searched, and the newest command containing it is shown; `Backspace` shortens the
text. The label reads `(failed reverse-i-search)` when no command matches.

| Key | Effect on the search |
|---|---|
| `Ctrl-R` | Go to an older command that matches |
| `Enter` | Run the command shown |
| `Left`, `Right`, `Home`, `End` and the other editing keys | Keep the command shown, then act on it |
| `Ctrl-G` or `Escape` | Give up: the line and the cursor come back as they were |
| `Ctrl-C` | Cancel the input line, as at the prompt |

The search reads `history`: `Shell` fills it, and a program that uses a `LineReader` on its
own appends each line it wants to find again with `reader.history.append(line)`.

`sh.reader.history` is a `shell.History(max_entries = 1000, file_path = "")`: every line
`eval` runs is appended to it (not twice in a row), and with a `file_path` it is loaded
when built and saved at each `append`.

```koloq no-check
var entries : array<HistoryItem>   // command, timestamp, duration_ms, exit_code
fn append(command: string, duration_ms: int64 = 0, exit_code: int32 = 0) var
fn load() var / save() / clear() var
fn find_backwards(prefix: string, start_index: int32) -> int32   // -1 if none
fn search_substring(query: string) -> array<string>            // the newest first
```

### Dynamic Prompts

`PromptBuilder(main = "$ ", cont = "... ")` holds the primary prompt (`main_prompt`) and the
continuation prompt for multi-line commands (`continuation_prompt`):

```koloq
// Built-in styled prompt with shortened current directory (~/...)
sh.reader.prompt.with_cwd_styled()
```

### Multi-Line Input & Validation

When typing quotes, parentheses, or trailing backslashes (`\`), the reader's `Validator`, a
`BracketValidator` by default, keeps the prompt in continuation mode (`... `) until the syntax
is balanced. `Completer`, `Highlighter` and `Validator` are interfaces: a class of your own
`implements` one and is given to the reader.

```koloq
sh.reader.validator = shell.BracketValidator()   // the default; any class that implements shell.Validator
```

---

## 120.5 Auto-Completion & Syntax Highlighting

### Tab Completion

`CommandCompleter` inspects the line and cursor position to offer relevant proposals:

- If completing the first word: proposes the matching registered commands and aliases.
- If completing after a registered command: invokes `command.complete_args(ctx)`; after
  another word, nothing.
- `PathCompleter` and `WordCompleter` are there to build a `Completer` of your own (files
  and directories, a fixed list of words).

```koloq
class DeployCommand extends shell.Command {
    fn init() var {
        super.init("deploy", "Deploy service", "deploy <env>")
    }

    override fn complete_args(ctx : shell.CompletionContext) -> array<shell.Completion, 0> {
        var completions : array<shell.Completion, 0> = []
        if ctx.word_index == 1 {
            completions.append(shell.Completion("staging", "staging", "Staging cluster"))
            completions.append(shell.Completion("production", "production", "Live production cluster"))
        }
        return completions
    }
}
```

The proposals are printed as a plain list.

### Live Syntax Highlighting

`ShellHighlighter` colors commands in real-time as the user types:

| Syntax Element | Color | Condition |
|---|---|---|
| Command name | Bold green | Valid builtin or executable found in `$PATH` |
| Command name | Bold underlined red | Unknown command |
| Flags (`-v`, `--output`) | Cyan | Token starting with `-` |
| Strings (`"..."`, `'...'`) | Yellow | Quoted string literals |
| Variables (`$VAR`, `${VAR}`) | Bold cyan | Variable references |
| Operators (`|`, `>`, `&&`) | Bold magenta | Control operators and redirections |
| An existing path | Underlined blue | A word naming a file or directory |
| Comments, numbers | Dim gray, magenta | `# ...`, a number |

---

## 120.6 Pipelines & I/O Redirection

The shell parser supports standard shell operators and pipeline chaining:

### Control Operators

```sh
# Sequential execution
cmd1 ; cmd2

# Conditional execution
test -f config.json && run_service
build_project || echo "Build failed!"
```

### Pipelines

Multiple commands can be chained using the pipe (`|`) operator. The output of the left
command is collected, then given as input to the right command once it has ended:

```sh
cat access.log | grep "404" | wc -l
```

### Redirection

| Syntax | Description |
|---|---|
| `cmd > file` | Overwrites `file` with standard output |
| `cmd >> file` | Appends standard output to `file` |
| `cmd < file` | Reads standard input from `file` |

Standard error is not redirected: `2>` and `2>&1` are not operators (`ls x 2> err.txt` gives
`ls` the arguments `x` and `2`, its output going to `err.txt`).

### The Parser and the Streams

`shell.ShellParser()` (or `ShellParser(vars)`, with shell variables) is the parser `eval`
uses: `parse(line) -> ExecutionPlan` gives the `pipelines` (each a `Pipeline` of
`ParsedCommand`s, with their `args` and `redirections`) and the `operators` between them;
`expand_vars(text)` expands `$VAR`, `${VAR}` and `${VAR:-default}`. The streams of a
command are `io.stream` readers and writers: `StringReader(content)` and `StringWriter()`
(`to_string()`) for text in memory, `ConsoleReader()` and `ConsoleWriter(is_err = false)`
for the console, `FileWriter(target_path, append_mode = false)` for a redirection.

`exit` ends `run()` with an `ExitRequestedException` (`exit_code`), which `run` and
`eval_file` catch. It extends `ShellException` (extends `Exception`), as does
`ShellSyntaxException` (`position`, the character index of the error): `ShellParser.parse`
raises it for a quote that is not closed, and for `|`, `&&` or `||` without a command on one
side. `eval` catches it, writes `shell: syntax error at N: ...` to the standard error and
returns 2.

### Variable & Tilde Expansion

Before executing, `ShellParser` expands variables and home directory aliases:

```sh
# Environment variables
echo "User: $USER on $HOSTNAME"
echo "Port: ${PORT:-8080}"

# Home directory
cd ~/projects
```

---

## 120.7 Built-in Commands Reference

The `Shell` engine comes pre-equipped with essential built-in commands:

| Command | Synopsis | Description |
|---|---|---|
| `help` | `help [command]` | Opens command manual or index in interactive pager |
| `cd` | `cd [dir]` | Changes working directory (`~` home, `-` previous) |
| `pwd` | `pwd` | Prints current working directory |
| `exit` | `exit [code]` | Terminates the shell session with status code |
| `clear` | `clear` | Clears terminal screen buffer |
| `history` | `history [-c] [-n count]` | Lists execution history (the last `count` entries with `-n`) or clears it (`-c`) |
| `alias` | `alias [name=value]` | Defines or displays command aliases |
| `unalias`| `unalias <name>` | Removes an established alias |
| `source` | `source <path>` | Executes a script file within current shell state |
| `which` | `which <cmd>` | Locates binary in `PATH` or identifies alias/builtin |
| `env` | `env` | Prints active environment and shell variables |
| `export` | `export [KEY=VALUE]` | Exports variable to child processes |
| `unset` | `unset <KEY>` | Unsets a variable |
| `time` | `time <cmd...>` | Measures elapsed wall-clock execution time |

---

## 120.8 External Process Execution

When a command is entered that is not registered as a builtin or alias:
1. `shell` searches the directories listed in the `PATH` environment variable (a name holding a `/` is run as it is).
2. If found, a child process is spawned via [`process.Command`](74-process.md).
3. The child process inherits standard input, output, and error streams, and receives the shell variables in its environment. In a pipeline or under a redirection, its input is what the stage before wrote and its output is collected for the stage after.
4. The return code is captured and stored in `sh.last_exit_code`.
5. If not found, `shell: command not found: <name>` goes to standard error and the status is `127`.

---

## 120.9 Limitations

- **Asynchronous Background Jobs**: `&` is not an operator (it stays in the word);
  `Pipeline.is_background` exists but the parser never sets it, and there is no job control
  (`fg`, `bg`, `jobs`, Ctrl-Z).
- **Subshells**: Parenthesized command grouping `( cmd1; cmd2 )` running in an isolated
  forked child shell is not implemented.
- **Globbing**: Wildcard expansions (`*.kq`) pass through literally unless expanded
  by an external process.
- **Windows Terminal Emulation**: Advanced ANSI features (raw mode cursor queries, SGR mouse tracking)
  require Windows 10+ with Virtual Terminal Processing enabled.


---

## Example Demonstrator

A complete, runnable demonstrator program is available in [`doc/lang/demo/shell/`](../demo/shell/):
- [`main.kq`](../demo/shell/src/main.kq)
- [`README.md`](../demo/shell/README.md)

---

Continue to [`tui`](121-tui.md).
