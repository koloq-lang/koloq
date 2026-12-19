# 3. Running an application

**Status: implemented, the references of secrets (3.4 step 5, 3.5 rules 2 to 6, 3.10)
included (`T/kqp_run`, `T/kqp_install`); the Runtime installed with an application (3.1
rule 1, 3.10: `NT/launcher_test.kq`, `NT/exe_launch_test.kq`, `vm/tests/test_launcher_win32.c`).** `koloq` 9.12 refers to these rules. They hold for `kqapp run` and for an installed
program's launcher; `<dir>` is the archive's `bin/`: the home's unpacked entry's for
`run`, the installation's for `install`.

`kqapp` runs an application in a narrow frame: **one program, on a machine that has the
Koloq runtime, under the user's account** — once (`run`) or as the user's own command
(`install`). Stages, secrets provisioning, system services and several services together are
`kqdeploy`'s.

## 3.1 The VM

1. The VM is the `kqvm` of the `PATH`, looked up at each run (a launcher follows the user's
   runtime). An application installed with its Runtime (`[toolchain].runtime` of
   `install.toml`, 5.4) runs on that Runtime's `kqvm`, `<runtime>/bin/kqvm`, whatever the
   `PATH` holds; that `kqvm` finds its own data beside it.
2. Before running, the archive's ABI identity (`[toolchain].abi`, `koloq` 9.3) is checked
   against the runtime's (1.2 rule 2): the runtime runs it when the rule of `koloq` 9.4
   rule 3 accepts it (its own identity; from the first release candidate, the same major
   and formats built by a version not newer). `kqapp run` and `kqapp install` refuse an
   archive built for another: `kqapp: error: zlog 1.4.0: built for koloq-1.0.0-beta.1, this runtime is
   koloq-1.0.0-beta.2: take a .kqp built for it`. The launcher of an installed program
   (3.10) stops with status 1 and `zlog 1.4.0: built for koloq-1.0.0-beta.1, this runtime
   is koloq-1.0.0-beta.2: kqapp update zlog` on standard error. It asks `kqvm --accepts-abi`
   for another identity than the runtime's own: an application of an older 1.x runs on a newer
   one (`koloq` 9.4 rule 3). A package of a beta is named as one (`koloq` 9.4 rule 3).

## 3.2 Arguments, directory, status

The program's arguments follow the application (or the launcher's name); `--` ends
`kqapp`'s options. It runs in the caller's current directory, with its standard input,
output and error; `run` writes on standard error only, one line before running. The
status is the program's, 130 when an interruption stops it.

## 3.3 What a run never does

It compiles nothing, resolves nothing, reads no project, and starts no other process than
`kqvm` (and, for the C libraries of 3.8, nothing either: they are looked for, and only
`install --system-libraries` installs them).

## 3.4 The environment

From the caller's, in this order:

1. `KOLOQ_RESOURCE_PATH`, `KOLOQ_RUNTIME_DIR`, `KOLOQ_RUNTIME_CONFIG` and `KOLOQ_LIB_DIR`
   are **removed**: deployment overrides that, inherited from a development shell, would
   replace the archive's checked resources, descriptors or libraries with another
   program's. A value wanted is given again with `--env`.
2. `KOLOQ_STD_LIB` is left as it is: a program carries its standard library, and the VM
   finds its data files (1.2 rule 1) from its own path, links followed.
3. `KOLOQ_DATA_HOME` is left as it is: the program writes its data where the platform keeps
   an application's (`appdata`). `--data <dir>` sets it; `run --temp-data` sets it to a
   temporary directory removed at the end; given both, `--data` is taken.
4. The variables of `--env-file` (the `.env` format of the `env` module), then of
   `--env NAME=VALUE`, are set; a later one wins.
5. The secrets still unset that have a reference (`--secret`, or the installation's
   `[secrets]`) receive its value (3.5). The caller's environment therefore wins over a
   reference, as `--env` wins over it for `run`.
6. The variables the archive declares (`[[env]]`, `koloq` 9.3 and 2.15) that are still
   unset and have a `default` receive it.
7. Then every `required` one still unset is an error, all named at once with their package
   and description: `notes 1.0.0: needs DATABASE_URL (sqlite: The database to connect to,
   as a URL): set it, or --env DATABASE_URL=…`; a value that does not fit its `type` too
   (`ZLOG_LEVEL=loud is not an int`).

`kqapp` sets no other variable.

## 3.5 Secrets

1. **Never shown.** A variable declared `secret = true`: its value is never shown
   (`--print` writes `DATABASE_URL=<secret>`; errors never quote it), and never written
   to a file: `install --env` refuses one (2.3 rule 6).
2. **A reference** gives a secret without holding it: `--secret NAME=<reference>` (`run`,
   `install`), in one of three forms; anything else is refused, without being quoted
   (it may be the value itself): `--secret DATABASE_URL: not a reference: a reference is
   env:<VARIABLE>, file:<path> or command:<command line>`. A name the archive does not
   declare `secret` is refused too: `--secret ZLOG_LEVEL: not a secret of zlog 1.4.0:
   give it with --env`.



   | Form | Its value |
   |---|---|
   | `env:<VARIABLE>` | the variable `<VARIABLE>` of the environment that runs the program |
   | `file:<path>` | the content of the file, `~/` standing for the user's home directory, without one final line ending (`\n` or `\r\n`) |
   | `command:<command line>` | the standard output of the command line, run by the shell (`sh -c` on POSIX, `cmd /c` on Windows) with the program's environment so far and standard input closed, without one final line ending; its standard error is the caller's |

   `command:` reaches a system's secret store without `kqapp` having to: `command:op read
   op://perso/notes/db`, `command:secret-tool lookup app notes`, `command:security
   find-generic-password -w -s notes`.
3. **Only the reference is written**: in `install.toml` (`[secrets]`, 5.4) and in the
   launchers; the value exists only in the environment of the program's process.
4. **When it is resolved**: at each run, only for a secret the environment does not
   already have (3.4 step 5): the caller's environment wins, and the reference is then
   not used (a command is not run).
5. **When it fails**, the run stops before the VM starts, with status 1 and a message
   that names the variable and the form of its reference, never the command, the path
   nor any value:
   - `env:`: `notes 1.0.0: DATABASE_URL (secret) not found: not in the environment, and
     the variable of its reference is not set`;
   - `file:`: `… and the file of its reference cannot be read` (missing, not a regular
     file, unreadable); on POSIX, `… and the file of its reference is readable by others
     (it must be readable by its owner only, as with chmod 600)` when its mode gives any
     permission to its group or to others; on Windows, `… is readable by others (it must be
     readable by its owner only, as with icacls <file> /inheritance:r /grant:r %USERNAME%:R)`
     when the file has no DACL or one of its entries gives the reading of its data to
     Everyone, Users or Authenticated Users;
   - `command:`: `… and the command of its reference failed (status 2)` (`(it could not
     start)` when the shell cannot be started), or `… gave nothing` when its output is
     empty.

   A reference that fails is an error even for a secret that is not `required`: it was
   given to be used.
6. A value given by a reference is held to the variable's `type` like any other (3.4
   step 7).

## 3.6 The VM's options

`-l <dir>` (the graph's `.kqd`, `koloq` 9.1 rule 2), and `--dynlib-allow` with the `.kqd`
of `<dir>`: the program loads no other dynamic library. The heap and stack the program
declares are in its `.kqx` (`koloq` 2.2); `--heap-size` is the heap, smaller than the declared
one too (`kqvm` 1); `--stack-size` and `--workers` give more, never less. No other option.

The VM also looks for a `.kqd` beside the executable;
`-l <dir>` names that same directory and stays, so that what is loaded does not depend on
the VM's search order (`-l`, `KOLOQ_LIB_DIR`, the executable's directory, …).

## 3.7 Resources, descriptors, `runtime.toml`

They are found beside the executable: in `<dir>/resources/<package>/` (the `resources`
module) and `<dir>/runtime/` (the VM, language specification 11.8).
`--env KOLOQ_RUNTIME_CONFIG=<file>` replaces the `runtime.toml`.

## 3.8 C libraries

The libraries of `[native]` (`koloq` 9.3) are looked for as `koloq env doctor` does (the
platform's library paths); each one missing is a warning before running and at
installation: `notes 1.0.0: needs the C library sqlite3 >=3.40, not found on this
machine`.

1. **The package manager** of the machine is the first found on the `PATH` of `brew` on
   macOS, `apt-get` then `dnf` on Linux, `winget` on Windows. None: `note: notes 1.0.0: no
   package manager kqapp knows (apt, dnf, brew, winget) on this machine: install them by
   hand`.
2. **The exact command.** `install`, `update` and `run` follow the warnings with the command
   that installs every missing library that names a package for that manager
   (`[native].<lib>.system`, `koloq` 2.10 rule 1), as the user types it: `  to install:
   sudo apt-get install -y libsqlite3-0`, then `  (kqapp install --system-libraries runs
   it)`. `apt-get install -y` and `dnf install -y` take every package in one command, with
   `sudo` before it when `kqapp` does not run as root; `brew install` too; `winget install
   --exact --id <id> --accept-package-agreements --accept-source-agreements`, one per
   package. A library that names no package for that manager: `note: notes 1.0.0: its
   package names no apt package for sqlite3 ([native].sqlite3.system): install it by
   hand`. `info` gives the command beside the library (2.8).
3. **`--system-libraries`** (`install`, `update`) is the user's agreement: the command is
   run, its output the terminal's (`  Installing: brew install sqlite`), then the libraries
   are looked for again; one still missing is a warning (`the C library sqlite3 is still
   not found after brew install`), and a failure of the command too (`brew failed (status
   1): …`); the installation stays. `kqapp` never runs `sudo`: with `apt` or `dnf` and not
   root, nothing is run, and `note: notes 1.0.0: --system-libraries: apt-get needs root,
   and kqapp does not run sudo: run kqapp as root, or:` gives the command.
4. A missing library never stops an installation or a run: the program may not reach the
   call that loads it.

**Tested by** `T/kqp_install` (`test_a_missing_c_library_gets_its_install_command`: a
manager on the `PATH` that records what it is asked).

## 3.9 A variable the archive does not declare

It stays readable by the program, and `--env` accepts it: a declaration describes, it does
not restrict.

## 3.10 The launcher

The launcher of an installed program (2.3) needs neither `kqapp` nor `koloq`: a `sh`
script on POSIX; on Windows `<program>.exe`, a copy of the runtime's `koloq-launcher.exe`,
which reads `<program>.launch` beside it (3.10.1). It applies 3.1, 3.4, 3.6 and 3.7 with the
values `install.toml` holds, written into it literally and quoted, without sourcing any
file; resolves the references of `[secrets]` as 3.5 says (the reference written into the
launcher, never a value); then `exec`s `kqvm`, which keeps the program's process, signals, standard streams and
status. Its messages name `kqapp` (`… : kqapp update zlog`). Without a `kqvm` on the `PATH`
(3.1 rule 1; `kqvm.exe` on Windows, looked up on the `PATH` alone, never beside the launcher), both stop with status 127 and `zlogcat: no kqvm on
PATH: install the Koloq runtime` on standard error.
For an application installed with its Runtime, the launcher runs that Runtime's `kqvm`
(`vm_path=<runtime>\bin\kqvm.exe` in the `.launch`, beside `vm_from_path=1`); when it is
gone, both stop with status 127 and `zlogcat: its Koloq Runtime is missing
(<runtime>/bin/kqvm): kqapp install --force reinstalls it`. The ABI identity is checked
against it as against the `PATH`'s.

### 3.10.1 The Windows launcher

No shell reads the caller's arguments: `<program>.exe` passes them to `kqvm` as it received
them, `&`, `|`, `%NAME%` and quotes included. `<program>.launch` is a text file of
`key=value` lines, its first line the mark `# GENERATED by kqapp install`; it holds the
values of `install.toml` as they are (a value with a line break is refused at install) and
the references of `[secrets]`, never a value. The launcher first checks the program's ABI
identity as the `sh` launcher does (`abi`, the binaries' identity, and `built_for`, the
package's for the message: the message of 3.2 and status 1, nothing run), then applies, in
this order: the variables it removes (3.1), the values of `[env]`, the references of `[secrets]`, the
defaults; then it checks every required variable and every type (3.6, 3.7), reports each
that fails, and stops with status 1 if one did.

A reference (3.5) is resolved without a shell, but for `command:`:
- `env:NAME`: the variable's value; `NAME` unset is an error.
- `file:PATH`: the whole file, its one final line break removed; `~/` is the user's
  profile folder (`USERPROFILE`).
- `command:TEXT`: `cmd.exe /d /s /c "TEXT"`, the reference alone, its standard input
  closed (`NUL`); its whole standard output, one final line break removed. A status other
  than 0 is `… failed (status N)`, an empty output `… gave nothing`. `TEXT` is `cmd`'s to
  read: its `%NAME%` are expanded, and it must not read the caller's input.

A value resolved is cleared from the launcher's memory once given to the environment; no
message shows one. `kqapp update` and `uninstall` replace or remove a launcher that is
running by setting it aside (`<program>.exe.old`), removed at the next one.
