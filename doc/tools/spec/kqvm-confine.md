# `kqvm-confine`: starting `kqvm` confined

**Status: written. macOS, Linux and Windows implemented and tested.**

`kqvm-confine` starts `kqvm` inside a confinement: the files it may read and write, no network
but a socket its caller gives it, no child process, and limits on what it may use. It is a
small C program of its own, apart from `kqvm` -- no code of the VM, only the C library and
the system's calls -- so that what confines a program can be read and audited alone. It
sets the limits, then the confinement, then **replaces itself** with `kqvm` (`exec`): the VM
is the process its caller started, with its pid, its signals and its exit status. Windows
has no `exec`: there `kqvm-confine` starts `kqvm` inside the confinement, waits for its end
and gives back its exit status (§4).

It confines a process, not an actor: nothing in an actor descriptor (`.actor`) asks for it.
A host's agent starts a node's programs through it.

The implementation is `vm/src/launcher/kqvm_confine_posix.c`, and
`kqvm_confine_win32.c` on Windows. Test: `make test`'s `test_confine_posix`
(`vm/tests/test_confine_posix.c`), which starts `tests/confine_probe.c` in `kqvm`'s
place to try each thing the confinement refuses, then the real `kqvm`; on Windows, ctest's
`confine_win32` (`test_confine_win32.c`, with `confine_probe_win32.c`). On Linux, its `--memory` case needs a delegated control group, the test in a
leaf of it; without one it checks the refusal (`KQVM-E402`):

```
systemd-run --user --scope -p Delegate=yes bash -c \
  'G=/sys/fs/cgroup$(cut -d: -f3 /proc/self/cgroup); mkdir "$G/leaf" && echo 0 > "$G/leaf/cgroup.procs" && exec vm/bin/test_confine_posix'
```

## 1. Command line

```
kqvm-confine [--memory <size>] [--cpu <cores>] [--files <n>]
            [--read <dir>]... [--temp <dir>] [--channel <fd>]
            [--user <account>] [--check]
            -- <kqvm> [kqvm's options] <program.kqx> [arguments]
kqvm-confine --revoke <dir>...                                    (Windows)
```

| Option | What it does |
|---|---|
| `--read <dir>` | a directory the program may read, its whole tree, and never write: the code it is given, its data. Up to 64 |
| `--temp <dir>` | the only directory it may write, its whole tree; private to it, and emptied by the caller. `TMPDIR` is set to it |
| `--channel <fd>` | a socket inherited from the caller (above 2; on Windows, the `SOCKET`'s value, inheritable): the program's only channel to the outside. It goes on working; no other socket can be connected |
| `--files <n>` | the most descriptors the process may hold open (`RLIMIT_NOFILE`) |
| `--memory <size>` | the most memory it may use |
| `--cpu <cores>` | the most processor time it may use |
| `--user <account>` | the account it runs under. `kqvm-confine` must be started by the administrator, and gives up the administrator's rights before the confinement |
| `--check` | prints what this system applies and what `kqvm-confine` opens by itself, starts nothing |
| `--revoke <dir>` | Windows only, alone: takes back the grant a launch kept on the directory, and those kept for it under an earlier name; given a directory no longer there, forgets its grant, and takes it back from where the directory went if it was moved (§4). Starts nothing. Up to 64 |

After `--`: `kqvm`'s path (with a `/`: it is never looked up on `PATH`), its options, the
program and its arguments, passed as they came.

Rules:

1. **Nothing is started unconfined.** What the system cannot apply -- an option it has no
   means for, a limit it refuses, a confinement it does not take -- is refused with a code
   (§3), and `kqvm` is not started. *(test_confine_posix: one case per code)*
2. **Always**, whatever the options: no child process (no `fork`, no other `exec` than
   `kqvm`'s), no network, no write outside `--temp`, no read outside `--read` and the
   defaults of §2. *(test_confine_posix: reading outside `--read` and `/etc/hosts`; writing
   outside `--temp` and inside `--read`; `fork`; a spawned process; a TCP connection on the
   loopback, which the same probe makes unconfined)*
3. Reading in `--read`, writing in `--temp` and speaking on `--channel` work.
   *(test_confine_posix)*
4. Every descriptor above 2 is closed but the `--channel` one: what the caller left open is
   not passed on. *(test_confine_posix)*
5. The confinement is checked once applied: a file every system has, outside it, must be
   refused, or the launch is (`KQVM-E403`). On Windows, before `kqvm` runs: its token must be
   an AppContainer's, and the process in the job. *(untested: the system never failed it)*

## 2. What it opens by itself

`kqvm` cannot start without a few paths; `kqvm-confine` opens them itself, and `--check`
lists them for the `kqvm` given after `--`:

- **macOS**:
  - `/`: its entry, not its tree;
  - `/usr/lib` and `/System`: the system's libraries and their cache, the trees;
  - `/dev/null`, `/dev/urandom`, `/dev/random`: these entries;
  - `kqvm`'s file: its exec, and reading it; nothing on the way to it;
  - each library `kqvm` loads outside the system, read from its Mach-O load commands
    (`@rpath`, `@loader_path`, `@executable_path` resolved), and theirs in turn: the
    library's real directory, its tree; and on the way to it, each directory and link:
    its attributes and where a link points, not its contents (Homebrew's
    `/opt/homebrew/opt/openssl@3/lib/...`);
  - the system's values (`sysctl`), read: the C library reads them;
  - signals, to itself.
- **Linux** (Landlock grants a tree or a file; only those that exist are named):
  - `/lib`, `/lib64`, `/usr/lib`, `/usr/lib64`, `/usr/local/lib`: the system's libraries, the
    trees; `/usr/share/zoneinfo`, the time zones;
  - `/etc/ld.so.cache`, `/etc/ld.so.conf`, `/etc/localtime`, `/proc/meminfo`, `/dev/null`,
    `/dev/urandom`, `/dev/random`: these files;
  - `/proc/<pid>`: the process's own entries (`/proc/self`), the pid the exec keeps;
  - `kqvm`'s file: its exec, and reading it. A library of `kqvm` elsewhere than in the
    directories above is not found: give its directory with `--read`.
- **Windows** (an ACE on each directory, the tree; §4):
  - `kqvm.exe`'s directory, read, kept: `kqvm` and the DLLs beside it (OpenSSL, libffi,
    sqlite);
  - the `--temp` directory, read and write, for this launch; `TEMP`, `TMP` and `TMPDIR` point
    to it;
  - the system's directories (`System32`), which every application container reads
    already: nothing is granted there.

Nothing else. *(test_confine_posix: `--check`, and the real `kqvm` started confined)*

## 3. Refusals: their codes

A refusal is written on standard error, `kqvm-confine: KQVM-E4nn: <what>`, and ends
`kqvm-confine` with status **125**, a status `env` and container runtimes use for their own
errors. The group `KQVM-E4xx` is `kqvm-confine`'s (kqvm.md §6).

| Code | When | Examples |
|---|---|---|
| `KQVM-E401` | this confinement does not exist on this system | `--memory` or `--cpu` on macOS; a Linux kernel without Landlock; `--files` or `--user` on Windows; a Windows before 10 1607, which cannot derive a directory's capability; any launch on another system |
| `KQVM-E402` | the system refuses a limit | `--files` above the hard limit; a limit the system lowers silently; on Linux, no control group this account may make, or a parent that cannot give its controllers; on Windows, a job limit refused (`--memory 1`) |
| `KQVM-E403` | the system refuses the confinement, or it did not take | `sandbox_init`, Landlock or seccomp failing; `kqvm` that cannot be started inside it (a script, whose interpreter is no exec the confinement allows); on Windows, a directory the container cannot be given access to (one this account may not change, `System32`), or a container the system refuses |
| `KQVM-E404` | `--user` refused | not started by the administrator; an unknown account; the administrator's account |
| `KQVM-E405` | an option or a path is wrong | an unknown option; `--` missing; `--revoke` with anything else, or of a path that is neither a directory nor one with a kept grant; `--read` or `--temp` not a directory (on Windows, a drive's root either, under any of its names: `C:\`, `\\?\C:\`, a share's root, a junction to one); a path too long to name a capability; `--channel` not an open socket; `kqvm` not an executable file, or given without a `/` (on Windows, without a `\` or a `/`) |

## 4. Per system

| | Limits | Confinement | Not covered |
|---|---|---|---|
| macOS | `--files` (`RLIMIT_NOFILE`) | the system's sandbox (`sandbox_init`): a profile that refuses everything but §1 and §2 | **memory and processor time**: macOS applies no `RLIMIT_AS` and has no control group. `--memory` and `--cpu` are refused (`KQVM-E401`); the VM's heap is bounded by `kqvm --heap-size` |
| Linux | `--memory`, `--cpu`: `memory.max` (and `memory.swap.max` 0), `cpu.max` of a control group (v2) `kqvm-confine-<pid>` made beside the caller's own, under their parent, which the process enters. Beside, not under: a group holding processes cannot give controllers to its children. The parent must be the caller's to write, its processes in leaves (a delegated group, as `systemd-run --user -p Delegate=yes` gives, the caller in a leaf of it); `KQVM-E402` otherwise. The caller removes the group once `kqvm` has ended. `--files`: `RLIMIT_NOFILE` | Landlock: the files of §1 and §2, an exec of `kqvm`'s file only; from its ABI 4 no TCP bind or connect, from its ABI 6 no signal nor abstract socket outside the process. seccomp: no `socket`, no `fork`, `vfork`, nor `clone` that is not a thread (`clone3` answers `ENOSYS`, and the C library falls back on `clone`), no `ptrace`, no access to another process's memory, no signal to another pid, no `io_uring` | Landlock needs a kernel 5.13 or later, with Landlock enabled: otherwise a refusal (`KQVM-E401`), never an unconfined launch. `--check` says which ABI the kernel has |
| Windows | a job object, which `kqvm` is created in (`PROC_THREAD_ATTRIBUTE_JOB_LIST`): one process only (`JOB_OBJECT_LIMIT_ACTIVE_PROCESS`), killed when `kqvm-confine` ends whichever way, even before `kqvm` runs; `--memory`: the memory the process may commit (`JOB_OBJECT_LIMIT_PROCESS_MEMORY`); `--cpu`: a hard cap of processor time (`JOB_OBJECT_CPU_RATE_CONTROL_HARD_CAP`, the cores over the machine's) | an AppContainer with no network capability, made for the launch (`kqvm-confine-<pid>-<start>`): no network, the loopback included. Reading a `--read` directory or `kqvm`'s: a capability of the directory's own, derived from its path, that an ACE on the directory grants once and keeps; the container holds the capabilities of its launch's directories, and only those. Writing `--temp`: an ACE for the container's SID, removed once `kqvm` has ended, with the profile. Only the standard handles and the `--channel` socket are passed on (`PROC_THREAD_ATTRIBUTE_HANDLE_LIST`); the socket goes on working from the container as it is. In the container, Windows checks handles strictly: using one that does not exist raises `STATUS_INVALID_HANDLE` instead of failing the call | **`--files`**: Windows bounds no process's handles; **`--user`**: not done for the RC1. Both are refused (`KQVM-E401`) |

On Windows there is no `exec`: `kqvm-confine` creates `kqvm.exe` suspended, checks rule 5,
lets it run, waits for its end and gives back its exit status. Ctrl+C reaches `kqvm` on the
same console; `kqvm-confine` ignores it and waits.

**What a read grant keeps.** An ACE is granted inheritable, and Windows rewrites the security
descriptor of every file under the directory when it sets one and again when it removes it:
on a tree of 20,000 files, 4.7 s for each launch when every launch granted and removed its
own. So a directory read is granted once, to its capability rather than to a container, and
the ACE stays; a file made under it later inherits it, and the next launches find it and
rewrite nothing (the same tree: 2.3 s for the first launch, then 0.08 s). Between launches it
grants reading that tree to a process that holds the directory's capability, which only an
AppContainer started with it does: no other user, no process running as the user outside a
container, and no container that makes itself a token with it (Windows refuses a container
a token with a capability it does not hold). A launch never holds the capability of a
directory it was not given. `kqvm-confine --revoke <dir>` takes the ACE back, from the
directory and its tree, and says `revoked`, or `not granted` when there was none. A grant made
for a parent covers its tree, but a launch reading a subdirectory grants that one its own.
These grants change the user's own ACLs, and keep them changed until `--revoke`.
*(test_confine_win32: the ACE kept and inherited by a file made later, a second directory
another launch cannot read, a token made in the container with that directory's capability,
`--revoke`)*

**One directory, one grant.** A directory is named by its final path: junctions and symbolic
links resolved, 8.3 names made long, its names in the case the disk has; its capability is
derived from that path upper-cased. The same directory given in another case, by its 8.3 name
or through a junction has one capability and one ACE, set on the directory itself. The
upper-casing makes one capability of names that differ only by case: in a directory where
the case counts (`fsutil file setCaseSensitiveInfo`), `Foo` and `FOO` share their capability
and their record, and a launch reading one may read the other once both are granted.
*(test_confine_win32: the three, one ACE)*

**What follows a grant.** Each kept grant has a record,
`%LOCALAPPDATA%\kqvm-confine\kept-<capability>.txt`: its state, the directory's path and its
file id (128 bits, which a rename keeps). The record is written whole or not at all (a file
beside it, flushed, then put in its place). It says `granting` while the ACE spreads over the
tree, and `granted` once it has: a launch stopped halfway (killed, the machine stopped), or a
grant that fails inside the tree, leaves a grant the next launch makes again, the root's ACE
notwithstanding; `--check` says `stopped halfway`. The directory is held open while it is
granted, shared for reading and writing but not for deleting: it cannot be renamed or removed,
nor its parents renamed, until its ACE is set. Once held, its final path is read again and
must be the one resolved, and its id is read again after the ACE is set.

What these guards leave:

- the record is put in place by a rename (`MoveFileExW`), which fails while another launch
  reads it: two launches reading the same directory at the same moment may see one refused
  (`KQVM-E403`, cannot record its grant), and run again;
- a final path longer than the system takes is refused as a directory that cannot be opened
  (`KQVM-E403`), not as a path too long (`KQVM-E405`), which only a capability's name
  reaches;
- `--revoke` resolves a path, then revokes by that path: a directory renamed in between loses
  nothing, and the one that took its path loses an ACE of that capability, which is removal
  only. `--revoke` always takes the
ACE back from the whole tree, even from a root that no longer has it, and removes the record
only then: a revocation stopped halfway is finished by the next one. A directory renamed or
moved on its volume keeps its ACE, granted under its old name: `--check` lists the kept grants
and says where such a directory went, `--revoke <its new name>` takes back the grants kept for
it under its old names, and a launch that reads a new directory at the old name first takes
the old grant back from the directory that moved; `--revoke <its old name>` with a new
directory there takes it back from the one that moved too. Revoking before renaming does the
same at less cost. A directory is found again by its id only on a local NTFS or ReFS volume:
one on a share, or moved to another volume, is not found, and the grant it took with it stays
until `--revoke` of its new name. When a record names another directory than the one at its
path and that directory cannot be found -- removed, or out of reach of its id -- whether it
still holds the grant cannot be told: a launch reading that path is refused (`KQVM-E403`),
and `--revoke <path>` forgets the record, saying so; a directory removed then made again at
the same name needs that `--revoke` once. *(test_confine_win32: a revocation resumed; a grant stopped
halfway, made again; a directory renamed, `--check`, then `--revoke`; a new directory at the
old name, launched once, and revoked by that name)*

What the ACE reaches is what Windows makes inherit, nothing more:

- a file **moved** into the tree from elsewhere on the same volume keeps its own security
  descriptor and does not inherit the grant: unreadable from the container until it is
  copied instead, or the grant is revoked and made again;
- a file moved **out** of the tree keeps the inherited ACE it had: readable by a container
  holding the directory's capability, wherever it is now;
- a subdirectory whose inheritance is cut (protected DACL) is not reached: unreadable;
- a file of the tree this account cannot change (no `WRITE_DAC`, its owner's rights cut by an
  `OWNER RIGHTS` ACE) is passed over by Windows, which says nothing: the grant goes on, and
  that file stays unreadable. *(test_confine_win32)*

**What a launch removes.** The `--temp` ACE is the container's own. Each launch first writes
the directory it grants it to `%LOCALAPPDATA%\kqvm-confine\<profile>.grants`: a launch that
finds the record of one whose `kqvm-confine` is gone (killed, the machine stopped) removes its
ACE, its profile and its record. Until then an ACE left behind grants writing to that
container's SID only, which no process holds once its launch is gone.
*(test_confine_win32: a launch killed while `kqvm` runs, then the next one)*

Give narrow directories: the first grant of a large `--read` (a whole project) and its
`--revoke` take time and touch each file's security metadata, and so does every launch on a
large `--temp`.

**Deviation.** On any other system than macOS, Linux and Windows, `kqvm-confine` refuses every
launch (`KQVM-E401`).

On macOS and Linux, once `kqvm` runs it may `exec` itself again (the profile names its file, not how
many times); it cannot start anything else, and cannot `fork`.
