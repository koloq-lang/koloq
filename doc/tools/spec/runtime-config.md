# Runtime configuration: actor descriptors and `runtime.toml`

**Status: written (2026-10-24).**

Two kinds of files configure a running program without changing it: an **actor
descriptor** (`.actor`) says how the actors of one class are supervised; `runtime.toml`
sizes the worker pools and bounds the waits of the whole program. The virtual machine
reads them; `koloq` checks and deploys them (koloq specification, 7.3). Their effects are
defined by the language specification, 11.7 and 11.8.

The implementation is `vm/src/actor/actor.c` (reading, search, supervision) and
`vm/src/core/cpu.c` (restart delays). Tests: the cases of
`tests/vm/cases/programs/cases.toml` (`restart_policy`, `descriptor_values`, `runtime_main`,
`runtime_pools`, `runtime_timeouts`, the `actor_*` supervision and restart cases).

## 1. Common syntax

Both files are line-oriented TOML. Each line, once trimmed, is blank, a comment (`#` to
the end of the line, outside a double-quoted string), a section `[name]`, or
`key = value`; any other line is an error that names the file and the line:
`<file>: line <n> is not 'key = value' nor a [section]: <text>`. A value is a
double-quoted string or a decimal integer.

## 2. Actor descriptors

### 2.1 Where they are found

1. When a program spawns an actor of class `C`, the virtual machine looks for a
   descriptor of `C` in two directories, in this order, and uses the first it finds:
   1. `KOLOQ_RUNTIME_DIR`, if set — the replacements a deployment provides;
   2. `runtime/` beside the program's `.kqx` — the descriptors shipped with it
      (`koloq build` deploys them there, koloq specification 7.3).
2. In each directory, its entries in byte order of their names: an `.actor` file directly
   inside it, or a subdirectory one level down (one per package), whose `.actor` files come
   in its place, in byte order too (`indexer/indexer.actor` before `listener.actor`). Hidden
   subdirectories are skipped. Each directory is read once per run.
3. A descriptor is identified by its `[actor].class`, the class written as in the code
   (`"Worker"`, `"workers.Listener"` for a class of module `workers`); its file name is
   only a convention. A descriptor replaces the whole file of the same class, not single
   keys.
4. Without a descriptor, the actor is **unsupervised** (language specification 11.7.2).

### 2.2 Errors

`spawn` raises `ActorException`, with the message below, when:
- a file of a searched directory cannot be read, or has a line of another form (§1) —
  this makes **every** spawn that searches that directory fail, whatever its class;
- `[actor].class` is missing or blank: `<file>: [actor].class is missing`;
- `[restart].policy` is not one of `"always"`, `"on-failure"`, `"never"`:
  `<file>: line <n>: [restart].policy must be "always", "on-failure" or "never": <text>`;
- two files of one directory describe the class spawned:
  `class '<C>' is declared twice: <file1> and <file2>`;
- a key of §2.3 has a value of the wrong type, or outside the values listed:
  `<file>: line <n>: [<section>].<key> must be <what>: <text>`, `<text>` being the line
  without its comment. *(decision of 2026-10-24: a descriptor is as strict as
  `runtime.toml` on the keys it knows)*

The first of these errors in the file is reported. The module `runtime` of the
standard library, with which `koloq build` checks a package's descriptors, gives the
same messages. *(tested by the `descriptor_values`, `restart_policy` and
`runtime_main` programs of `tests/vm/cases/programs/cases.toml`, `tests/lang/modules/runtime`)*

### 2.3 Keys

| Section | Key | Value | Default | Meaning |
|---|---|---|---|---|
| `[actor]` | `class` | string | required | the class described |
| `[actor]` | `name` | string | — | registers each actor of the class under this name (`lang.actor.lookup`); the last spawned wins |
| `[actor]` | `pool` | a pool name (§3.2 rule 1) | `"actors"` | the worker pool of the actors of the class, when `spawn<T>(pool: …)` gives none *(tested by `descriptor_values`, `tests/vm/cases/programs/cases.toml`)* |
| `[actor]` | `call_wait_timeout` | a duration, `1ms` to the longest (below) | none | bounds an `await` to an actor of this class; takes priority over `runtime.toml` (§3) |
| `[actor]` | `heap_size` | a size: a number of bytes, or a number with `K`, `M` or `G` (`"64M"`, `"3G"`), as `kqvm --heap-size` takes it; quoted or not | the creator's | the heap of each actor of the class *(tested by `actor_heap_stack`)* |
| `[actor]` | `stack_size` | a size, as `kqvm --stack-size` takes it | the creator's | the stack of each actor of the class |
| `[supervision]` | `strategy` | `"one-for-one"`, `"one-for-all"`, `"rest-for-one"` | `"one-for-one"` | which actors of the class restart with a failed one (language 11.7.4) |
| `[supervision]` | `max_restarts` | integer, 0 to 2^31−1 | `3` | restarts allowed within `within`; past them, a failure ends the program |
| `[supervision]` | `within` | a duration, `1ms` to the longest | `"1min"` | the window of `max_restarts` |
| `[restart]` | `policy` | `"on-failure"`, `"always"`, `"never"` | `"on-failure"` | when a failed or stopped actor restarts (language 11.7.3) |
| `[restart]` | `backoff` | `"none"`, `"linear"`, `"exponential"` | `"none"` | how the delay before a restart grows |
| `[restart]` | `initial_delay` | a duration, `0s` to the longest | `"0s"` | the base delay |
| `[restart]` | `max_delay` | a duration, `0s` to the longest | `"0s"` (no cap) | the largest delay |
| `[mailbox]` | `limit` | integer, 1 to 2^31−1 | none (no bound) | the messages of methods that may wait in the mailbox of an actor of the class; the lifecycle messages never count. The administration can set it at load in place of the descriptor's, before the class's first spawn (system call `0x22E`, asm guide 20.6) *(tested by `mailbox_reject`, `mailbox_drop_oldest`, `mailbox_wait`, `37_mailbox_counters`)* |
| `[mailbox]` | `when_full` | `"reject"`, `"wait"`, `"drop-oldest"` | `"reject"` | what a message meets when the mailbox is full (guide 44.1): refused, its sender waiting for room within its call time limit, or replacing the oldest waiting message. `"spill"` is not a value of this version |
| `[mailbox]` | `expired` | `"run"`, `"drop"` | `"run"` | a call of this process whose caller's deadline (`await ... within`) passed before it began: run with no time left, or dropped and counted (`lang.actor` `ActorInfo.expired()`; guide 44.1). A call under its chain's deadline, or from another node, is dropped under either; a call without a reply has no deadline *(tested by `mailbox_expired`, `descriptor_wrong_21_mailbox_expired`)* |
| `[stream]` | `credits` | integer, 1 to 2^31−1 | 16 | the values a stream of a method of the class may hold for its reader (kqvm.md section 13) *(tested by `41_streams`)* |
| `[stream]` | `when_full` | `"wait"`, `"drop-oldest"` | `"wait"` | what a `yield` meets past the credits: the method waits for room, or the oldest value is dropped |

An integer is written in decimal, with digits only (no sign, no `_`); a string, a pool
name or a choice is double-quoted.

**A duration** is a double-quoted string written as systemd.time(7) writes a time span
(`"30s"`, `"1min 30s"`, `"500ms"`, `"2h"`): one or more numbers, each with its unit, the
grammar of `time.span` (guide 76, the module `time`), which the VM reads with the same
cases (`tests/lang/modules/time/data/spans.txt`). A number without a unit (`"30"`), or a
bare integer (`call_wait_timeout = 30000`), is refused: a time says its unit. The longest is
`"24day 20h 31min 23s 647ms"` (2^31−1 milliseconds); a part below a millisecond is cut. The
names these keys had before 1.0 -- `call_wait_timeout_ms`, `within_seconds`,
`initial_delay_ms`, `max_delay_ms` -- are refused with the new form in the message:
``[actor].call_wait_timeout_ms must be renamed: write `call_wait_timeout = "30s"`, a duration
in a string``. *(tested by `descriptor_wrong_04` to `_05`, `_09`, `_11`, `_12`, `_16`, `_17`,
`runtime_error_01`, `runtime_error_02` of `tests/vm/cases/programs/cases.toml`, and
`tests/lang/modules/runtime`)*

The delay before the `n`-th restart within the window is `0` for `none`,
`initial_delay × n` for `linear`, `initial_delay × 2^(n−1)` for `exponential`
(the exponent capped at 31), then capped at `max_delay` when it is not 0.

A restart makes a fresh instance under an **epoch** of its own: an actor's instance has epoch 1
at its birth, and the next at each restart in place (`kqvm_actor_epoch_hook`, when a runtime sets
it, gives another), set before the fresh instance's first message. The restart cancels the
timers the abandoned instance armed. A timer's firing carries the epoch of the instance that
armed it, a signal (`emit`) the epoch its subscriber subscribed under: a message of another
epoch, posted while the restart went on, does not run. A system signal (`os.signal.notify`)
names the actor, not an instance, and keeps reaching it. An image of the actor writes its
epoch (`doc/format/image.md` section 5). *(tested by `actor_restart_epoch`)*

Other sections and keys are ignored, so that a descriptor written for a later version
still loads.

## 3. `runtime.toml`

### 3.1 Where it is found

Read once, when the program starts:
1. from the file `KOLOQ_RUNTIME_CONFIG` names, if set — the file must then exist;
2. else from `runtime/<program>/runtime.toml` beside the program's `.kqx`, `<program>`
   being its file name without the extension (`app.kqx` reads
   `runtime/app/runtime.toml`), if it exists;
3. else every default applies: one worker per core in each pool, no time limit on `await` but
   for an actor of another node (30 s, language 11.8.6).

The current directory is never searched.

### 3.2 Keys

| Section | Key | Value | Meaning |
|---|---|---|---|
| `[runtime]` | `call_wait_timeout` | a duration, `1ms` to the longest (§2.3) | how long an `await` waits for its reply (language 11.8.2) |
| `[runtime]` | `remote_timeout` | a duration, `1ms` to the longest (§2.3); `30s` when not given | how long an `await` of an actor of another node waits when nothing else bounds it (language 11.8.6); `kqvm --remote-timeout` takes priority |
| `[membership]` | `heartbeat` | a duration, `1ms` to the longest (§2.3); `1s` when not given | a link whose control lane carried nothing for this long carries a `HEARTBEAT` (frames.md) |
| `[membership]` | `retired_after` | a duration, `1ms` to the longest (§2.3), longer than `heartbeat` when both are given; `30s` when not given | a peer silent this long loses its link; a node whose link is lost, and to which no link opens again this long, is declared lost: the watches of its actors are told `gone`, `LOST` (language 11.12) |
| `[runtime.pools.<name>]` | `threads` | integer, 1 to 2^31−1 | the number of workers of the pool `<name>` |
| `[runtime.pools.<name>]` | `type` | string | descriptive only |

1. `<name>` is a bare key of 1 to 64 letters, digits, `_` or `-`; at most 32 pools. The
   default pool is named `actors`; `kqvm --workers <n>` takes priority over its `threads`.
2. Under the debugger, no time limit applies.
3. One of the two `[membership]` keys alone moves the default of the other, so that a quiet link
   carries two heartbeats before its peer is silent: `heartbeat` is half of `retired_after` when that
   is shorter than `2s`, and `retired_after` twice `heartbeat` when that is longer than `15s`.

### 3.3 Errors

The file is read **strictly**: a deployment file with a mistake must not run the program
on defaults in silence. The program does not start, and `kqvm` prints the message and exits
with status 1, when the file cannot be read, or has a line of another form (§1), an
unknown section (`unknown section …`), a key outside any section, an unknown key
(`unknown key '<k>' in [<section>]`), a value that is not a positive integer
(`<k> must be a positive integer: …`) or not a string (`type must be a string: …`), or
more than 32 pools; and when `retired_after` is not longer than `heartbeat`, both written
(`[membership] retired_after must be longer than heartbeat`, naming the file alone). Every other
message names the file and the line.
