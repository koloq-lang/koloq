# Appendix O — Koloq in VS Code (The Editor Extension)

The **Koloq extension for Visual Studio Code** (`koloq.koloq-vscode`) is the editor side of
the toolchain. It drives the same commands you run in a terminal — `koloq` to build, run,
test and pack, `koloq-lsp` for the language, `koloq-dap` for the debugger, `koloq-prof` for
the profiler, `kqdis` for compiled files, `kqapp` for applications — and shows what they
say in VS Code: errors in the *Problems* view, tests in the *Testing* view, the project in
a view of its own. It never compiles a file by itself, and never guesses where the
toolchain is: what it does is what the toolchain does.

This appendix is its reference: what each part does, the command that does it, and the
setting that changes it. The language server it starts is described on its own in
[Appendix H](appendix-h-koloq-lsp.md); the package manager whose project model it shows,
in [Appendix G](appendix-g-koloq.md).

Contents:

- [O.1 Installation](#o1-installation)
- [O.2 The project: the Koloq Project view and `koloq.toml`](#o2-the-project-the-koloq-project-view-and-koloqtoml)
- [O.3 Editing Koloq](#o3-editing-koloq)
- [O.4 Build, run and debug](#o4-build-run-and-debug)
- [O.5 Tests](#o5-tests)
- [O.6 Profiling](#o6-profiling)
- [O.7 Built packages, applications, assembly and runtime files](#o7-built-packages-applications-assembly-and-runtime-files)
- [O.8 Settings](#o8-settings)
- [O.9 Troubleshooting](#o9-troubleshooting)

---

## O.1 Installation

The extension needs VS Code 1.85 or later and a Koloq toolchain `1.0.0-rc.1` or later.
Install it from the Visual Studio Marketplace — search for **Koloq** in the Extensions
view, or from a terminal:

```sh
code --install-extension koloq.koloq-vscode
```

A `.vsix` file is installed the same way: `code --install-extension koloq-vscode-<version>.vsix`.

The extension then has to find the toolchain: the directory holding `koloq`, `koloq-lsp`
and `koloq-dap`, and the standard library. It looks, in this order:

| What | Where |
|---|---|
| the commands | the setting `koloq.cliPath`, else `$KOLOQ_STD_BIN`, else the directory of `koloq` on the `PATH` |
| the standard library | the setting `koloq.stdLibPath`, else `$KOLOQ_STD_LIB`, else `lib/` beside the commands' `bin/` |
| its documentation | `$KOLOQ_STD_DOC`, else `doc/` beside `bin/` |

So either start VS Code from a shell where the toolchain's `koloq.source` was sourced (it
sets those variables), or set `koloq.cliPath` to the toolchain's `bin/` directory. A VS
Code started from the desktop does not have the variables: that is the usual reason for
the warning *toolchain not found* at start-up. A path setting may start with `~`.

### Telling the extension where Koloq is

When the extension does not find the toolchain by itself, it tells you, and takes you to the
setting to fill in:

1. A warning appears at start-up: *Koloq toolchain not found: set "koloq.cliPath" to its bin
   directory (e.g. devenv/koloq/bin), or start VS Code from a shell where KOLOQ_STD_BIN is
   set.* The check of the version adds its own, *No Koloq toolchain found (koloq): set
   koloq.cliPath to its bin directory, or put it on the PATH.*; a toolchain too old gives an
   error instead, with the version found and the version needed.
2. Each has a button, **Open Settings**.
3. It opens VS Code's *Settings* filtered on `koloq.cliPath`: type there the toolchain's
   `bin/` directory. The extension uses it at once and restarts the language server.

A path set but wrong gets the same kind of warning, naming the setting at fault; its
**Open Settings** shows that setting.

You can also open *Settings* yourself (`Ctrl+,`, `Cmd+,` on macOS) and search for
`koloq.cliPath`, or write the setting in `settings.json`:

```json
{
  "koloq.cliPath": "~/.koloq/toolchains/<build>/bin"
}
```

`<build>` is the directory the installer unpacked the toolchain into, the name
`koloq --version` shows (`1.0.0-rc.2+b38`, say); under Windows the same folder is
`%USERPROFILE%\.koloq\toolchains\<build>\bin`, and a development tree's is `devenv/koloq/bin`.
Name the toolchain's own `bin/`, the one with `lib/` beside it: the extension takes the
standard library from there. `~/.koloq/bin` holds only links to the commands of the version in
use, with no `lib/` beside it — set it, and give `koloq.stdLibPath` the toolchain's `lib/` too.

A user setting serves every folder you open; a workspace setting (*Workspace* tab, or
`.vscode/settings.json`) pins one project to a toolchain. `koloq.languageServer.nativePath`
and `koloq.debug.adapterPath` name `koloq-lsp` and `koloq-dap` alone, when they are somewhere
else. The extension checks each path when it changes, restarts the language server, and says
in a warning which setting is wrong; **Koloq: Check Toolchain** shows what it found.

At start-up the extension runs `koloq --version` and compares it with the range it needs.
A toolchain too old gets an error naming the version found and the version needed; none
found, a warning; both offer *Open Settings*. **Koloq: Check Toolchain** checks again and
says what it found even when all is well. A machine with the runtime only (`kqvm` and
`kqapp`, no compiler) is recognised as such: applications run and install there, but the
language server, the build and the debugger need the whole toolchain.

Every process the extension starts — tasks, `koloq-lsp`, the debugger, `koloq doc` — gets
VS Code's environment with the commands' directory first on the `PATH`, and
`KOLOQ_STD_BIN`, `KOLOQ_STD_LIB` and `KOLOQ_STD_DOC` set.

The extension also brings **Koloq File Icons**, an icon theme for `.kq`, `.kqa`, `.kqo`,
`.kqx`, `.kqs`, `.kqd`, `.kqp` and `.actor` files (*Preferences: File Icon Theme*).

## O.2 The project: the Koloq Project view and `koloq.toml`

The extension works on **packages**: a folder with a `koloq.toml`
([Appendix G](appendix-g-koloq.md)). Open such a folder, or run **Koloq: New Package**
(`koloq new`) or **Koloq: Initialize Package** (a `koloq.toml` and a first source in the
current folder). A `.kq` file outside any package is not compiled on its own: the
extension offers to initialize a package around it.

### The status bar

With a `koloq.toml` in the folder, the status bar shows the package (in a workspace, the
member commands act on: *Automatic*, the default, takes the active file's member; a click
picks another, as **Koloq: Select Workspace Member** does), the build profile (a click
switches it, as **Koloq: Switch Build Profile** does), and the buttons **Build**, **Run**
and **Test**.

### The Koloq Project view

In the Explorer, **Koloq Project** shows the project as `koloq metadata` and `koloq.lock`
describe it: each package — the root, or each member of a workspace — with its version and
targets, and under it

- its **dependencies** and test dependencies: the version the lock holds, where it comes
  from (index, git, path, store), `test` / `optional`, and below each what it depends on.
  A dependency not locked, or one the lock would change, has a warning;
- its **global libraries** (`[resolution] allow_global_libs`), with their file on the
  machine and what the lock says of it (`changed`, `missing`, `not locked`);
- its **tools** (`[tool-dependencies]`), each with its own locked graph;
- its **runtime** files: the actor descriptors by class, then `runtime.toml` (O.7).

Under *Profiles*, the view also lists the project's profiles, the `.kqprof` files (O.6).

![The Koloq Project view of a workspace: its members, their versions and targets](images/vscode/project-view.png)

What you can do from it:

| On | Actions |
|---|---|
| the view's title | *Add Dependency*, *Lock Dependencies* (when the lock is out of date), *Refresh*; in its menu *Koloq: Clean Project (.koloq/ & target/)* and *Fetch Dependencies* (`koloq fetch`) |
| a package | *Build*; for a package with a program, *Run*, *Debug* and *Profile Program*; *Clean…* (the list of what goes, then a confirmation) |
| a dependency | *Update* (`koloq update`), *Remove* (after a confirmation), *Why Is It Here?* (`koloq why`), *Open Its koloq.toml* (a path dependency), *Show Built Package* (a `.kqp` one) |
| a tool | *Run Tool…* (asks its arguments, runs `koloq exec <tool> -- <args>`), *Why Is It Here?* |
| a global library | *Why Is It Here?*, *Reveal Global Library File* |

In the background, the view asks `koloq env doctor` which locked packages are missing from
the store or no longer match their checksum; those are marked *not fetched* or *corrupted
in the store*, and a node at the top fetches them.

**Koloq: Add Dependency…** (also `+` in the view and in the title bar of a `koloq.toml`) is
a wizard: in a workspace, the member first; then where the dependency comes from — *the
package index* (its packages, then their versions, highest first), *another member*, *a
git repository* (its URL, then a tag, a branch or a commit), *a local folder* — and last,
whether it is a test dependency, optional, and which of its features to enable. It runs
`koloq add`, which also locks.

### Editing `koloq.toml`

`koloq.toml` is checked **as you type**, with koloq's own rules, each problem placed on its
key: an unknown key or table, a value of the wrong type or form, two sources for one
dependency, a `tag` without `git`, a build step naming a tool `[tool-dependencies]` does not
declare, a feature naming no feature. Unlike `koloq`, which stops at the first problem, the
editor shows them all. The tables of the policies and configuration schemas that apply to
the package ([Chapter 142](142-compilation-policies.md)) are checked the same way.

Completion offers the tables, the keys a table does not have yet (each documented), the
values a key takes; in `[dependencies]`, `[test-dependencies]` and `[patch]`, the packages of
the index, their published versions, and the tags and branches of a git dependency (no
network, no index: nothing is offered). Hover documents every key and table. Snippets write
the dependency forms (`depgit`, `depbranch`, `deprev`, `deppath`, `depversion`,
`depoptional`, `depmono`), a package (`kqpackage`), a workspace (`kqworkspace`) and a
profile (`kqprofile`).

**The lock is checked on save, never written.** When a saved `koloq.toml` no longer matches
`koloq.lock`, a code lens over the dependencies says what changed and offers **Lock now**.
`build`, `run`, `test` and *Add Dependency* lock anyway; the setting
`koloq.package.lockOnSave` locks at once instead.

The other TOML files of a project get the same treatment — colours, checks with the
messages of the tool that reads them, completion and hover: `tests/cases.toml` (O.5), the
machine's `~/.koloq/config.toml`, the compilation policies `*.policy.toml`, the
configuration schemas `*.schema.toml`, and the actor runtime's files (O.7).

## O.3 Editing Koloq

A `.kq` file is coloured — string interpolation, annotations and doc-comments included —
and analysed by **koloq-lsp**, the language server, which the extension starts when the
first `.kq` file opens. It analyses the file as `kqc` would, but keeps going past errors, so
it answers while the code is still being written. What each of its services does exactly,
and where its workspace ends, is in [Appendix H](appendix-h-koloq-lsp.md).

- **Diagnostics**: the compiler's errors and warnings, and the doc-comment checks of
  `koloq-doc`, as you type, in the editor and the *Problems* view.
- **Completion** by context: modules after `import`, members after a `.`, the names in
  scope, keywords and types.
- **Hover**: a declaration and its documentation — your own, the standard library's, a
  dependency's (a built dependency without sources too: its library embeds its
  documentation). With `koloq.docs.baseUrl` set, a hover links to the declaration's page
  of the generated documentation.
- **Signature help**: the parameters of the call being written.
- **Navigation**: *Go to Definition* — in the file, in another file of the workspace, into
  your dependencies and the standard library (a built dependency opens a read-only view of
  its API); *Find All References*; *Rename Symbol* (refused, with the reason, when it is not
  safe); the document outline and breadcrumbs.
- **Format Document** and *Format Selection*: indentation by the depth of the braces
  (`editor.tabSize`, `editor.insertSpaces`), the missing spaces added, never a token
  changed; consecutive blank lines kept up to `koloq.format.keepConsecutiveBlankLines`.
- **Code actions**: the quick fixes that have one safe correction, and the completion of a
  function's doc-comment.

Take this function, followed by two calls, as entries typed in `koloq-repl`
([Appendix M](appendix-m-koloq-repl.md)); in a package's source, the function is the same:

```koloq
/#
The greeting of `name`.
@param name   Who is greeted.
@param french Whether the greeting is in French.
@returns      The greeting, without a final newline.
#/
fn greet(name : string, french : bool) -> string {
    if french {
        return "Bonjour, " + name
    }
    return "Hello, " + name
}

io.println(greet("Ada", false))   // Hello, Ada
io.println(greet("Ada", true))    // Bonjour, Ada
```

Hovering `greet` at a call shows its signature and its documentation, parameters and
return value laid out; typing `greet(` shows the parameters, the one being written
highlighted; misspelling `name` in its body underlines it at once, with the compiler's
message.

![A Koloq source: highlighting, and the documentation of a standard-library call on hover](images/vscode/editor-hover.png)

**Imports of packages you do not depend on yet.** An `import` of a module the package
cannot find gets a quick fix that adds the dependency: *Add dependency `foo` (workspace
member)* when a member is named so, *Add dependency `foo` <version> (package index)* when
the index has it, else the *Add Dependency* wizard. When `foo` is only a test dependency of
the package, the fix moves it to `[dependencies]`. An import `koloq` refuses as a global
library offers to allow global libraries in that package.

![An import of a package the manifest does not declare, and its quick fix](images/vscode/diagnostic-quick-fix.png)

**Snippets** write a program, a module, a function, a class (`partial class` too), an
interface, an actor class, a signal (`signal`, `emit`, `subscribe`, `handles`), a message
(`await`, `async`, `replyto`, `await … within`), `try`/`catch`, `for … in` and `match`.

**Documentation.** **Koloq: Generate Documentation** runs `koloq doc` for the active file's
package, in HTML or Markdown (`koloq.doc.format`), with the private symbols
(`koloq.doc.includePrivate`) and the whole dependency graph
(`koloq.doc.includeDependencies`) as you choose. **Koloq: Preview Documentation** opens it in
VS Code, **Koloq: Open Documentation in Browser** in the browser. See
[Appendix F](appendix-f-koloq-doc.md).

## O.4 Build, run and debug

### Build and run

| Command | What it runs |
|---|---|
| **Koloq: Build Project / Workspace** | `koloq build` with the profile of the status bar; in a workspace, every member |
| **Koloq: Build Project (Release)** | `koloq build --release` |
| **Koloq: Run Project** | `koloq run` |
| **Koloq: Run Project with Arguments…** | asks the program's arguments (quotes group, a backslash escapes), remembers them for the package, runs `koloq run -- <arguments>` |
| **Koloq: Run Package of Current File** | runs the package of the active `.kq` file: the ▶ button of the editor's title |
| **Koloq: Clean Project (.koloq/ & target/)** | asks what to clean (everything, a profile, the documentation, `.koloq/`, a member), lists what would go with its size, and removes it only once you confirm — saying so when that includes run-time data |
| **Koloq: Switch Build Profile** | `debug` or `release` |
| **Koloq: Update Lockfile (koloq.lock)** | `koloq lock` |
| **Koloq: Show Dependency Tree** | `koloq tree` |
| **Koloq: Environment Doctor** | `koloq env doctor`: what is wrong in the project's environment |
| **Koloq: Write OpenRPC Document** | `koloq openrpc`, then opens the document; offers to add `schemas = true` when the package lacks it |
| **Koloq: Check Interface Contract** | `koloq contract check`: the package's actor interfaces against its last published version |
| **Koloq: Release Package…** | `koloq release`: the version (*patch*, *minor*, *major* or another), the options; a dry run first, then the plan in a confirmation |

Their output goes to the *Koloq Build* channel of the *Output* panel. Compiler errors land in
the **Problems** view on their file and line, the failures of build steps
(`[[build.before]]`, `[[build.after]]`) on the step's header in `koloq.toml`.
With `koloq.build.compileOnSave`, saving a `.kq` file builds its package.

The settings `koloq.build.offline`, `koloq.build.locked`, `koloq.build.features` and
`koloq.build.indexUrl` are passed to every build.

### Tasks

The task type `koloq` runs a `koloq` command from `tasks.json`: `command` (`build`, `run`,
`test`, `clean`, `lock`, `update`, `env`, `tree`, `exec`), and as needed `profile`,
`features`, `locked`, `offline`, `member`, `package`, `args`, and `tool` for `exec`. The
problem matchers `$koloq` and `$kqc` put their errors in the *Problems* view:

```json
{
  "version": "2.0.0",
  "tasks": [
    {
      "type": "koloq",
      "command": "build",
      "profile": "debug",
      "group": { "kind": "build", "isDefault": true },
      "problemMatcher": ["$koloq", "$kqc"]
    },
    {
      "type": "koloq",
      "command": "exec",
      "tool": "gen",
      "args": ["--out", "src/generated.kq"]
    }
  ]
}
```

The extension also offers one task `koloq: exec <tool>` per tool a package declares.

### Debugging

The debugger runs your program on the Koloq VM, in `koloq-dap`. It stops at line,
conditional, hit-count and function breakpoints, and at data breakpoints; it prints log
points; it steps over, into and out, pauses, and shows the call stack, the variables, the
loaded sources, the memory and the disassembly; the *Debug Console* and the hovers evaluate
expressions. The files of your dependencies open where the debug information names them.

![The debugger stopped at a breakpoint: the call stack and the local variables](images/vscode/debugger.png)

Each **actor is a thread** of the *Call Stack* (`Actor #2 [Ticker]`); a frame's scopes are
*Locals*, *Actor State*, *Current Message*, the mailbox, *Globals* and *Registers* (the
frame's slots). A step into an `emit` with subscribers stops at the start of the first
method that receives the signal; a step out of the method a reply call runs stops in the
caller's method named by `replyto`.

Start it with:

- **F5** without a `launch.json`: the package of the active `.kq` file (or of the folder);
- **Koloq: Debug Project (koloq)**, **Koloq: Debug Current File** — both run to the first
  breakpoint — or **Koloq: Debug Current File, Stopping at the Start of main**, to step from
  the beginning;
- *Debug* on a package of the *Koloq Project* view;
- a configuration of type `koloq` in `launch.json`:

```json
{
  "version": "0.2.0",
  "configurations": [
    {
      "type": "koloq",
      "request": "launch",
      "name": "Koloq: Debug Project (koloq)",
      "program": "${workspaceFolder}",
      "profile": "debug",
      "args": ["--name", "Ada"]
    }
  ]
}
```

| Attribute | Default | Meaning |
|---|---|---|
| `program` | `${file}` | a `.kq` file or a package directory — built and started as `koloq run` would — or a built `.kqx` (its `.kqd` searched beside it) |
| `args` | `[]` | the program's arguments |
| `cwd` | `${workspaceFolder}` | its working directory |
| `profile` | `debug` | the build profile |
| `stopOnEntry` | the setting `koloq.debug.stopOnEntry` (`false`) | pause at the start of `main` |
| `sourceRoots` | from `koloq run --print --json` | package name → directory of its sources, to find the files the debug information names |
| `kqp` | — | a built package to debug instead of a project: a `.kqp` file, an `https://` URL, `github:<owner>/<repo>[@<tag>]`, or `<name>[@<requirement>]` of the index (O.7) |
| `kqpOptions` | — | with `kqp`: options such as `["--checksum", "sha256:…"]`, `["--signer", "ed25519:…"]`, `["--index", "acme"]` |

Before debugging a package, the extension builds it and asks `koloq run --print --json` how
`koloq run` would start it — program, arguments, working directory, the VM's options,
environment — and starts the debugger with exactly that. A build that fails fills the
*Problems* view and stops the launch.

## O.5 Tests

The **Testing** view lists each package's tests as `koloq test` runs them
([Appendix G](appendix-g-koloq.md), [Chapter 95](95-test.md)):

- the **test programs**, the `.kq` files under `tests/`, found without building;
- the **cases** of `tests/cases.toml`: a program run with arguments, variables, files, a
  timeout, and what it must print or return — or that it must not compile;
- the **doc tests**, under *Doc tests*: the `@example`s of the documentation comments
  ([47.7.5](47-doc-comments.md#4775-doc-tests)), named after what they document.

Run all of them, one package or one test, with the profile of the status bar. A failure says
why: what the program wrote, an exit status or a timeout the case did not expect, the
compiler's message for a test that did not compile. An output that differs from
`tests/references/<name>.ref`, or from the text a case expects, opens as a **diff** of the
expected and the actual output. A package that does not build marks its tests errored with
the build's error. Adding or removing a test file finds the tests again.

![The tests of a package, run from the Testing view](images/vscode/testing.png)

`tests/cases.toml` is checked as you type — an unknown key, a program that is not a test
program, a missing file, a name given twice — with completion and hover for every key:

```toml
[[case]]
id = "greet-fr"
program = "cli"
args = ["--name", "Ada"]
env = { GREETINGS_LANG = "fr" }

[case.expect]
stdout_text = "Bonjour, Ada\n"
```

**Koloq: Run Tests**, and the *Test* button of the status bar, run `koloq test` for the package without the view.

## O.6 Profiling

**Koloq: Profile Program** — from the editor's *Run* menu, a program package of the *Koloq
Project* view, or a `.kqx` in the explorer — builds the program's release (unless
`koloq.profile.release` is off), runs it under the profiler (`koloq profile`, or
`koloq-prof run` on a `.kqx`) and opens the profile. In the *Testing* view, the *Profile*
run profile runs a test under the profiler and opens its profile.

A `.kqprof` file opens in the **profile viewer**: the functions (sort by any column, filter
by name, a function's callers and callees, its name to its definition), a flame graph, the
timeline when one was recorded, the heap. A sampled profile also puts its **costs in the
margin** of the editors: at the end of each line it ran, its self and inclusive time, the
hottest lines highlighted; **Koloq: Hide Profile Costs** takes them away. The waits — for a
native, for a reply — are drawn hatched and counted as `koloq-prof report` counts them.

**Koloq: Compare Profiles** compares two runs, function by function and, for sampled
profiles, line by line (`Δ +2.0 ms`); **Koloq: Export Profile…** writes a profile for
another viewer: speedscope, folded stacks, pprof, Chrome trace. The project's profiles are
listed under *Profiles* in the *Koloq Project* view, to open, export, compare or delete.

The settings `koloq.profile.*` (O.8) give the profiler its options. Without `koloq-prof` in
the toolchain, the profiling menus are hidden. What the numbers mean, and the profiler
itself, are in [Appendix L](appendix-l-koloq-prof.md).

<!-- Screenshot to come: images/vscode/profile-viewer.png — the profile viewer on a sampled profile, its flame graph, and the costs in an editor's margin. -->

## O.7 Built packages, applications, assembly and runtime files

### Built packages (`.kqp`)

A `.kqp` is a package as `koloq` built it, in one file to hand to others
([Chapter 140](140-kqp.md), [Appendix G](appendix-g-koloq.md)). The extension drives
`koloq`; it never reads a token or a private key itself.

| Command | What it does |
|---|---|
| **Pack Package (.kqp)…** | `koloq pack`: the member, the profile (`release` first), optionally with the sources or signed; gives the archive's SHA-256, to copy |
| **Release Package…** | can pack the version too, and with *Publish* upload the `.kqp` to the GitHub release of its tag |
| **Publish Built Package…** | `koloq publish --kqp`: an archive made earlier, uploaded or already hosted, added to the package index |
| **Verify Built Package…** | `koloq verify`: its files and signature; optionally rebuilt from its sources and compared |
| **New Signing Key…** | `koloq key new`; the public key, `ed25519:<hex>`, is copied |
| **Show Built Package** | opens a `.kqp` read-only: its `kqp.toml`, its files with their sizes, whether it is signed, its programs, the variables and C libraries it needs, its bill of materials summed up |
| **Show Bill of Materials** | its `sbom.cdx.json`, read-only |

`koloq` takes the publishing token from `GH_TOKEN`, `GITHUB_TOKEN` or `gh auth token`. In
`koloq.toml`, a dependency from a `.kqp` — `greet = { kqp = "https://…/greet-0.1.0.kqp",
checksum = "sha256:…" }`, with `signer = "ed25519:…"` to require a key — is completed and
checked; the *Koloq Project* view marks it `built`, a package taken prebuilt from the index
`prebuilt`, a signed one `signed`.

### Applications (`kqapp`)

An **application** is a built package that has a program; `kqapp` runs and installs it with
the Koloq runtime only ([Appendix J](appendix-j-kqapp.md)).

- **Koloq: Run Application…** takes a `.kqp` file, a package of an index, an `https://` URL,
  a GitHub release, or an archive over SSH. It asks each variable the application requires —
  a secret in a masked input, never written anywhere — then the program's arguments, and
  runs it in an integrated terminal.
- **Koloq: Install Application…** makes its programs your commands; the variables you give
  are written into the launchers (a secret never: `kqapp` refuses one).
- The **Koloq Applications** view, in the Explorer, lists what is installed, with what is
  newer at its origin: *Run*, *Update* (and *Update All*), *Reconfigure…*, *Uninstall…*,
  *Reveal Installation*.
- A launch configuration with `"kqp"` debugs an application (O.4); its sources are found
  when it was packed with them.

<!-- Screenshot to come: images/vscode/applications-view.png — the Koloq Applications view with an installed application, and Run Application asking a secret. -->

### Assembly (`.kqa`) and compiled files

**`.kqa`**, the Koloq assembly ([the KQA guide](../../asm/guide/README.md)), has its own
editor: colours; completion of the instructions, of the slots in scope (parameters, locals,
`r<k>`), of the labels after a jump and of the functions after a call; hover and signature
help for each instruction, its forms and its typed operations; the outline; go to, find and
rename a label or a slot name; formatting as `kqdis` lays a file out (`kqa.format.*`);
checks as you type — an unknown instruction, a wrong number of operands, a label defined
twice (`kqa.liveDiagnostics`). **KQA: Show Instruction Help** shows the table of
instructions by family. Building is `koloq`'s: the extension has no command that assembles a
file alone.

A **compiled file** — `.kqo`, `.kqx`, `.kqs`, `.kqd` — opens on a page with its name, kind and
size, and a **Disassemble** button (also in the Command Palette, and in the explorer's menu of a
`.kqo` or a `.kqd` file): `kqdis --source` writes its
KQA, each instruction followed by its typed operation and preceded by its source line, which
opens in the editor described above. From there, *Go to Definition* on a source mark leads to
that line of the `.kq` file. The other way, **Show Instructions for This Line**, in a `.kq`
file's context menu, selects beside it the instructions the cursor's line compiled to.

<!-- Screenshot to come: images/vscode/disassembly.png — a .kq file and, beside it, the instructions of its current line in the disassembly. -->

### The actor runtime's files

A package's `runtime/` holds how its actors are supervised — one `.actor` descriptor per
actor class — and, for a program, `runtime.toml`: its worker pools and its `await` bound
([Chapter 129](129-runtime.md), [Chapter 44](44-supervision-pools.md)). Both are checked as
you type, with the messages of the VM; their sections and keys are completed with their
defaults and documented on hover; `[actor] class` leads to its `actor class`. The quick
action **Create Actor Descriptor**, on an `actor class` line, writes its descriptor with
every setting at its default, commented. A descriptor looks like:

```toml
[actor]
class = "Ticker"

[supervision]
strategy = "one-for-one"
max_restarts = 3
within = "1min"

[restart]
policy = "on-failure"
```

A duration is written as systemd writes one (`"30s"`, `"1min 30s"`), a size as
`kqvm --heap-size` takes it (`"64M"`).

## O.8 Settings

| Setting | Default | What it does |
|---|---|---|
| `koloq.cliPath` | — | the directory of the toolchain's commands; else `KOLOQ_STD_BIN`, else `koloq` on the `PATH` |
| `koloq.stdLibPath` | — | the standard library; else `KOLOQ_STD_LIB`, else `lib/` beside `bin/` |
| `koloq.build.defaultProfile` | `debug` | the build profile: `debug` or `release` |
| `koloq.build.offline` | `false` | build offline: the store only, never the network |
| `koloq.build.locked` | `false` | refuse a build that would change `koloq.lock` (`--locked`) |
| `koloq.build.features` | `[]` | the features to enable |
| `koloq.build.indexUrl` | — | the package index of registry dependencies |
| `koloq.build.compileOnSave` | `false` | build when a `.kq` file is saved |
| `koloq.package.lockOnSave` | `false` | lock when a saved `koloq.toml` no longer matches `koloq.lock`, instead of offering *Lock now* |
| `koloq.languageServer.enabled` | `true` | start the language server |
| `koloq.languageServer.nativePath` | — | `koloq-lsp`, or a directory holding it; else the one of the toolchain |
| `koloq.languageServer.librarySources` | `[]` | directories of the installed libraries' sources, for *Go to Definition*; else `KOLOQ_LIB_SRC` |
| `koloq.languageServer.maxUnits` | `4` | the most units the language server keeps analysed at once ([H.1](appendix-h-koloq-lsp.md#h1-starting-koloq-lsp)) |
| `koloq.docs.baseUrl` | — | the address of the generated documentation: hovers link to it |
| `koloq.format.keepConsecutiveBlankLines` | `1` | the most consecutive blank lines *Format Document* keeps (restart the language server after a change) |
| `koloq.doc.format` | `html` | *Generate Documentation*: `html` or `md` |
| `koloq.doc.includePrivate` | `false` | document the private and internal symbols too |
| `koloq.doc.includeDependencies` | `false` | document every package of the dependency graph, with an index |
| `koloq.debug.stopOnEntry` | `false` | pause at the start of `main` |
| `koloq.debug.adapterPath` | — | `koloq-dap`, or a directory holding it; else the one of the toolchain |
| `koloq.profile.mode` | `sampled` | `sampled` or `instrumented` |
| `koloq.profile.release` | `true` | profile the release build; off, the profile of the status bar |
| `koloq.profile.samplePeriodMicroseconds` | `500` | the sampling period (`--period`) |
| `koloq.profile.allocBytes` | `0` | mean bytes between two allocation samples (`--alloc-bytes`); `0`, the profiler's default |
| `koloq.profile.heap` | `false` | count the live objects by type at each heap peak (`--heap`) |
| `koloq.profile.timelineMicroseconds` | `0` | record a timeline of the calls at least this long (`--timeline`); `0`, none |
| `koloq.profile.nativeCpu` | `false` | measure each native's CPU time too (`--native-cpu`) |
| `kqa.liveDiagnostics` | `true` | check `.kqa` files as you type |
| `kqa.format.indentSize` | `4` | indentation of the instructions |
| `kqa.format.alignOperands` | `false` | align the operands of consecutive instructions |
| `kqa.format.normalizeInstructionCase` | `true` | write the mnemonics in lower case |
| `kqa.format.keepConsecutiveBlankLines` | `1` | the most consecutive blank lines kept |
| `kqa.labels.*`, `kqa.slots.*` | | colour, weight, background and border of labels and of `r<k>` slots in `.kqa` files |
| `kqa.labels.afterText` | — | a text shown after each label of a function |

A change of a path setting restarts the language server once you stop typing. The path
settings are checked at start-up and when they change: a warning names the setting that is
wrong (not a directory; a directory without `koloq` or `koloq-lsp`; a tool path that is not
an executable file).

## O.9 Troubleshooting

- **"The toolchain is not found", or "too old"**, at start-up. Set `koloq.cliPath` to the
  toolchain's `bin/` directory, or start VS Code from a shell where `koloq.source` was
  sourced. **Koloq: Check Toolchain** says what it finds and which version is needed.
- **`spawn koloq-lsp ENOENT`**: `koloq.cliPath` is not the directory holding `koloq-lsp`. It is
  the `bin/` of a built toolchain (with `lib/` beside it); the archive of a bootstrap seed has
  neither.
- **The language server stopped, or answers about an old state.** **Koloq: Restart Language
  Server**; its log is in the *Output* panel, *Koloq Language Server*. An import of a library
  of the project is seen as of its last build ([H.5](appendix-h-koloq-lsp.md#h5-limitations)):
  build it.
- **A build fails before compiling**: **Koloq: Environment Doctor** (`koloq env doctor`)
  lists what is wrong in the project's environment — a missing tool, a lock that does not
  match, a damaged store. Build output is in the *Output* panel, *Koloq Build*.
- **"koloq.lock is out of date"** over the dependencies of `koloq.toml`: the manifest changed
  since the last lock. *Lock now*, or build: a build locks.
- **Installed over `nx-vscode`.** Up to 0.19.1 the extension was `nxlang.nx-vscode`; it is now
  `koloq.koloq-vscode`, which VS Code does not take for an update. Uninstall the old one
  (`code --uninstall-extension nxlang.nx-vscode`): both would register the same languages
  and commands. Settings, key bindings and tasks written for it use the names of Koloq now
  (`koloq.*`, `kqa.*`; `nxa.*` is still read until 1.0).
