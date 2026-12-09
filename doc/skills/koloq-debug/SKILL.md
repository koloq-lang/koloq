---
name: koloq-debug
description: Diagnose a Koloq program that fails at run time - an uncaught exception and its stack trace, a wrong exit code, a wrong result, a hang, a crashed actor, a test that fails only sometimes. Use when koloq run or koloq test reports an exception, FAILED (exit n), FAILED (fault), or output that differs, or when a program never ends.
---

# Debugging a Koloq program

Work from evidence: reproduce, read what the VM printed, narrow to the smallest program
that still fails, then fix the cause. Do not change code at random until a symptom moves.

## 1. Read the uncaught exception

```text
Koloq VM: Uncaught exception
DivisionByZeroException: division by zero
Stack Trace (2 of 2 frames):
main
    calc.kq:10:9 > var r : int32 = 10 / z
```

The type and message come first, then the frames, innermost first, each with
`file:line:column` and the source line. The exit status is 1. Standard exceptions
(`root`): `OutOfBoundException` (index), `KeyNotFoundException` (a missing map key with
`m[k]`), `DivisionByZeroException`, `NullPointerException`, `TypeCastException` (a `cast`
that cannot hold the value), `MovedValueException`, `ActorException` (a dead actor, a
deadlock, a timed-out wait: `ActorStoppedException`, `ActorDeadlockException`,
`ActorTimeoutException` extend it); modules define their own (`IOException`, `NetException`...).

Common causes:
- `KeyNotFoundException`: for a key that may be missing, test `m.contains(k)` first, or
  read `m.get_or(k, default)`.
- `OutOfBoundException`: an empty array, an off-by-one in a range (`0..n` excludes `n`).
- `ActorException` at an `await`: the actor crashed earlier on a fire-and-forget message
  (its error is on standard error: `kqvm: error[KQVM-E305]: fatal actor error (actor N): ...`), or the wait
  closed a cycle (`deadlock: ...`, see `koloq-actors`).

## 2. A wrong result

1. Write the expected value as a test first (`koloq-test`): it is the reproduction, and it stays.
2. Print intermediate values: `io.println("x={x} items={items.len()}")`. Format specifiers
   are in `appendix-d-format-specifiers`.
3. Suspect these first, they are where Koloq differs from other languages (`koloq-pitfalls`):
   integer wraparound in narrow types (`int8` 127 + 1 is -128), a `{` in a string literal
   read as interpolation, a struct holding an array copied on assignment (a change to the
   copy does not reach the original), an `enum | enum` that is an integer.

## 3. A hang

- A program that never ends usually waits: an `await` whose reply never comes, a loop on
  a condition another actor should change, a server that keeps accepting. Add a print
  before each `await` to see the last one reached.
- Bound waits while investigating: give the test case a `timeout` (`cases.toml`), and run
  the program under a time limit your shell provides (`timeout` exists on Linux, not on
  macOS by default).
- A cycle of `await`s does not hang: it raises `ActorException`. A real hang is more often
  an actor waiting on I/O (a socket, a child process) or a message never sent.

## 4. The interactive debugger

`koloq-dbg <program.kqx>` is a terminal debugger (breakpoints `-b 10` or `-b main`, watches
`-w expr`); it needs a terminal, so an agent uses it only through a human. Editors use the
same engine through DAP (`koloq-vm-c99-dap`). The executable built by `koloq build` is in
`target/debug/<name>.kqx`; built in debug, it carries the source lines.

## 5. Intermittent failures

- A test that fails one time in many is usually timing: a short timeout, a sleep, the order
  of messages from different senders, a port. Run it 20 times (`for i in $(seq 20); do
  koloq test <name> || break; done`) to measure before and after a fix.
- Between actors, look for the order that breaks with `koloq test <name> --seeds 1..200`:
  each run under `kqvm --deterministic`, its order of messages and its clock drawn from the
  seed. A seed that fails replays the failure each time (`--seed <n>`, the line `replay:`
  says it): debug it there, then keep the seed in the case (`deterministic = { seeds =
  [<n>] }`). Not for what talks to the outside: its timing is not the seed's.
- Under heavy machine load, short timeouts fail: wait for a condition, not a delay.
- A failure that appears only with many actors, large data or long runs may be the VM's:
  report it with the smallest program that reproduces it and how often (`N of 20`).

## 6. When it is not your code

If a minimal program that follows the guide still fails (a VM fault, `FAILED (fault)`, a
crash without an exception, a result the guide contradicts), stop working around it: show
the user the program, the command and the output. A workaround hides a defect that will
bite again.
