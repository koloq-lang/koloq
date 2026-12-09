# Lesson 22: Native Functions and System Calls

Since lesson 02 you have called one native function, `io_println`. The VM comes with a
whole catalogue of them: mathematics, conversions, clocks, the command line, the
environment, files, sockets, cryptography… In this lesson you learn to find and call
them, to read their results, and to use the other door into the VM: the `syscall`
instruction, which reaches the garbage collector and the actor runtime.

## What you will learn

- What a native function is, and how `.extern native name fn` declares one.
- How `calln` passes arguments and why its result must be read with a type modifier.
- A tour of useful natives: `math_hypot`, `math_sqrt`, `convert_to_radix`,
  `convert_parse_int`, `sys_monotonic`, `sys_sleep`, `os_args`, `os_get_env`.
- Passing arguments to a program on the `kqvm` command line.
- `syscall`, in its two forms, with the collector (`0x10`) and the runtime's pools
  (`0x220`–`0x224`).

## The idea

### Natives

A **native function** is written in C inside the VM. Your code reaches it by name: the
declaration `.extern native io_println fn` tells the assembler that `io_println` is a
native, and the assembler checks the name against the VM's catalogue and records its
number in the instruction. Nothing needs to be linked: the VM itself provides the code.

`calln d, name, n` calls a native with the same convention as `callk`: the `n` arguments
sit in `d+1 … d+n`, and the result comes back in `d`.

```
   slot:    r2            r3       r4
          ┌────────────┬────────┬────────┐
   before │            │  3.0   │  4.0   │   calln r2, math_hypot, 2
   after  │   5.0      │   ?    │   ?    │   the window r3.. belongs to the call
          └────────────┴────────┴────────┘
```

The assembler knows a native's name, but not the types of its parameters and result.
So:

- the arguments must already have the types the native expects (a `float64` for
  `math_sqrt`, an `int64` and an `int32` for `convert_to_radix`, a `string` for
  `io_println`): write them with the right type, using a modifier when the slot needs one;
- the result is **untyped** for the assembler: read it with a modifier saying what it is,
  `(float64) r2`, `(string) r2`, `(int64) r2`.

A wrong argument type is not caught by the assembler: the native refuses it at run time.

### The catalogue

The natives are grouped in families, each with its range of numbers. A few of each:

| Family | Some natives | Example signature |
|---|---|---|
| math (`0x00xx`) | `math_sqrt`, `math_pow`, `math_hypot`, `math_sin`, `math_floor`, `math_log` | `math_pow(base : float64, exp : float64) -> float64` |
| I/O (`0x02xx`) | `io_print`, `io_println`, `io_eprintln`, `io_read_line`, `io_file_open` | `io_println(text : string)` |
| system (`0x04xx`) | `sys_time`, `sys_monotonic`, `sys_sleep`, `sys_cpu_count`, `sys_hostname` | `sys_sleep(ns : int64)` |
| conversions (`0x06xx`) | `convert_parse_int`, `convert_parse_float`, `convert_to_radix` | `convert_parse_int(s : string, radix : int32) -> int64` |
| text (`0x07xx`) | `text_repeat`, `text_join`, `text_trim`, `text_title_case` | |
| random (`0x08xx`) | `random_seed`, `random_next` | `random_next() -> uint64` |
| OS (`0x09xx`) | `os_args`, `os_get_env`, `os_has_env`, `os_platform` | `os_args() -> string` |
| files (`0x0Axx`) | `fs_exists`, `fs_mkdir`, `fs_list_dir`, `fs_cwd` | |
| more | hashes, RTTI, the collector, networking, cryptography, processes, regular expressions, compression, reflection, FFI (lesson 24), time zones, terminal, TLS, Unicode | |

The standard library modules are written on top of these natives; their chapters in the
language guide (`doc/lang/guide/`, from chapter 48) document what each one does. A name
the VM does not have is refused when you assemble:

```text
unk.kqa:5:16: error[KQA-E208]: no native function is named `math_sqroot`
   5 | .extern native math_sqroot fn
     |                ^^^^^^^^^^^
```

### System calls

`syscall` is the other way to ask the VM for a service. A system call is identified by a
number, takes two arguments, and may give back one result:

| Form | Function number | First argument | Second argument | Result |
|---|---|---|---|---|
| `syscall d, a, b` | the value in `d` | the value in `a` | the value in `b` | in `d` |
| `syscall d, k, b` | the constant `k` (0 to 255) | the value in `d` | the value in `b` | in `d` |

The VM implements these:

| Number | Service | First argument | Result |
|---|---|---|---|
| `0x10` | the garbage collector | the mode: 0 full, 1 young, 2 mature, 3 old generation, 10 compact | the objects collected (moved, for 10), an `int32` |
| `0xFE` | print the stack trace of the exception held in slot 0 of the current frame (what a compiled program's last-resort handler does) | the most frames to print | |
| `0xFF` | (does nothing) | | |
| `0x200` | the actor registered under a name | the name | an actor reference |
| `0x201` | how many actors are registered under a name | | an `int32` |
| `0x202` | is an actor registered under this name? | the name | a `bool` |
| `0x210` | the restart count of a supervised actor | its name | an `int32`, -1 if unknown |
| `0x220` | the worker threads of a pool | the pool's name | an `int32`, -1 if no such pool |
| `0x222` | create a pool | its name | a `bool` |
| `0x223` | how many pools exist | | an `int32` |
| `0x224` | the name of pool *i* | *i* | a `string` |

For these services, pass 0 as the second argument (the actor names come from the
`[actor].name` key of an `.actor` descriptor, lesson 21). Any other number faults:
`kqvm: fault at opcode 0xFB in main at word 2 (unk2.kqx)`.

## Instructions of the day

| Form | Meaning |
|---|---|
| `.extern native name fn` | declare a native function of the VM's catalogue |
| `calln d, name, n` | call a native: arguments in `d+1 … d+n`, the result (untyped) in `d` |
| `syscall d, a, b` | system call number `R[d]` with the arguments `R[a]`, `R[b]`; the result in `d` |
| `syscall d, k, b` | system call number `k` with the arguments `R[d]`, `R[b]`; the result in `d` |

## The program

`toolbox.kqa` tries five natives and prints what they give:

```kqa
; toolbox.kqa -- a few natives: math, conversions, the clock, the command line
.export main
.extern native io_println fn
.extern native math_hypot fn
.extern native math_sqrt fn
.extern native convert_to_radix fn
.extern native convert_parse_int fn
.extern native sys_monotonic fn
.extern native sys_sleep fn
.extern native os_args fn

.text
    ; show(label, text): print the two strings on one line
    .fn show(label : string, text : string)
    .text
        str_cat r3, label, text
        calln r2, io_println, 1
        ret
    .end

    .fn main()
    .local
        start : int64
        elapsed : int64
    .text
        ; math: hypot(3, 4) and sqrt(2)
        mov r3, 3.0
        mov r4, 4.0
        calln r2, math_hypot, 2             ; r2 = the result, untyped
        mov r6, "hypot(3, 4) = "
        mov (float64) r7, (float64) r2      ; read it as a float64
        cast r7, string
        callk r5, show, 2
        mov (float64) r3, 2.0
        calln r2, math_sqrt, 1
        mov r6, "sqrt(2) = "
        mov (float64) r7, (float64) r2
        cast r7, string
        callk r5, show, 2
        ; conversions: 255 in base 16, and "2a" read in base 16
        mov (int64) r3, 255
        mov (int32) r4, 16
        calln r2, convert_to_radix, 2
        mov r6, "255 in hex = "
        mov (string) r7, (string) r2
        callk r5, show, 2
        mov (string) r3, "2a"
        mov (int32) r4, 16
        calln r2, convert_parse_int, 2
        mov r6, "0x2a = "
        mov (int64) r7, (int64) r2
        cast r7, string
        callk r5, show, 2
        ; the clock: sleep 50 ms, measure it in nanoseconds
        calln r2, sys_monotonic, 0
        mov start, (int64) r2
        mov (int64) r3, 50000000            ; 50 ms, in nanoseconds
        calln r2, sys_sleep, 1
        calln r2, sys_monotonic, 0
        sub elapsed, (int64) r2, start
        mov r6, "slept at least 50 ms: "
        ge (bool) r7, elapsed, 50000000
        cast r7, string
        callk r5, show, 2
        ; the command line: the program, then its arguments, one per line
        calln r2, os_args, 0
        mov r6, "arguments:\n"
        mov (string) r7, (string) r2
        callk r5, show, 2
        mov r8, 0
        halt r8
    .end
```

The walk-through:

- **Declarations.** One `.extern native … fn` line per native the file calls.
- **Arguments.** `mov r3, 3.0` makes `r3` a `float64`, which `math_hypot` expects. When a
  slot already has another type, a modifier retypes it: `mov (int64) r3, 255` before
  `convert_to_radix`, whose first parameter is an `int64`; `mov (int32) r4, 16` for its
  radix, an `int32`.
- **Results.** Every result is read with a modifier: `(float64) r2`, `(string) r2`,
  `(int64) r2`. The same modifier on the destination (`mov (float64) r7, …`) retypes
  `r7`, which was a string after the previous `cast`.
- **The clock.** `sys_monotonic` returns a time in nanoseconds that only goes forward;
  `sys_sleep` takes a duration in nanoseconds. The difference is kept in an `int64`
  local and compared with `ge`; the exact value changes from run to run, the comparison
  does not.
- **The command line.** `os_args` returns one string: the program's path as `kqvm`
  received it, then each argument, separated by newlines (`"\n"` in a string literal is a
  newline).

## Build and run

Everything after the `.kqx` on the `kqvm` command line goes to the program:

```bash
kqa -s -o toolbox.kqo toolbox.kqa && kql toolbox.kqo -o toolbox.kqx -L $KOLOQ_STD_LIB --libs base --libs actor && kqvm toolbox.kqx red green
```

```text
hypot(3, 4) = 5.0
sqrt(2) = 1.4142135623730951
255 in hex = ff
0x2a = 42
slept at least 50 ms: true
arguments:
toolbox.kqx
red
green
```

## Look inside with `kqdis`

`kqdis` lists the natives an object calls as `.extern native` lines, and each call is a
`CALLN` instruction:

```bash
kqdis toolbox.kqo -o toolbox.kqa
```

```kqa
; toolbox: an object disassembled by kqdis
.export main
.extern native sys_sleep fn
.extern native sys_monotonic fn
.extern native convert_to_radix fn
.extern native math_hypot fn
.extern native math_sqrt fn
.extern native convert_parse_int fn
.extern native os_args fn
.extern native io_println fn
```

```kqa
        calln r2, math_hypot, 2                      ; 6: CALLN
```

## System calls in practice

`syscalls.kqa` creates 1000 objects that nobody keeps, asks the collector for a full
collection, then queries the runtime's pools:

```kqa
; syscalls.kqa -- the collector and the runtime's pools, through syscall
.export main
.extern native io_println fn

.type
    Box : class { public value : int64 }

.text
    ; show(label, text): print the two strings on one line
    .fn show(label : string, text : string)
    .text
        str_cat r3, label, text
        calln r2, io_println, 1
        ret
    .end

    .fn main()
    .local
        i : int32
        keep : Box
    .text
        newobj keep, Box                    ; one object we keep
        mov i, 0
    churn:                                  ; 1000 objects nobody keeps
        jge i, 1000, collect
        newobj r3, Box
        add i, i, 1
        jmp churn
    collect:
        mov (int64) r3, 16                  ; function 0x10: the collector
        mov (int64) r4, 0                   ; first argument: mode 0, a full collection
        mov (int64) r5, 0                   ; second argument: 0
        syscall r3, r4, r5                  ; r3 = how many objects were collected
        mov r7, "collected: "
        mov (int32) r8, (int32) r3
        cast r8, string
        callk r6, show, 2
        ; the same call, the function number written as a constant
        mov (int64) r3, 0                   ; the first argument (the mode) is read from r3
        syscall r3, 16, r5
        mov r7, "collected again: "
        mov (int32) r8, (int32) r3
        cast r8, string
        callk r6, show, 2
        ; the runtime's pools: create one, count them, size of the default one
        mov (int64) r3, 546                 ; 0x222: create a pool
        mov (string) r4, "batch"
        syscall r3, r4, r5
        mov r7, "pool created: "
        mov (bool) r8, (bool) r3
        cast r8, string
        callk r6, show, 2
        mov (int64) r3, 547                 ; 0x223: how many named pools
        syscall r3, r5, r5
        mov r7, "named pools: "
        mov (int32) r8, (int32) r3
        cast r8, string
        callk r6, show, 2
        mov (int64) r3, 548                 ; 0x224: the name of pool i
        mov (int64) r4, 0                   ; i = 0
        syscall r3, r4, r5
        mov r7, "pool 0: "
        mov (string) r8, (string) r3
        callk r6, show, 2
        mov (int64) r3, 548
        mov (int64) r4, 1                   ; i = 1
        syscall r3, r4, r5
        mov r7, "pool 1: "
        mov (string) r8, (string) r3
        callk r6, show, 2
        mov (int64) r3, 544                 ; 0x220: the threads of a pool
        mov (string) r4, "actors"           ; the default pool
        syscall r3, r4, r5
        mov r7, "threads of actors: "
        mov (int32) r8, (int32) r3
        cast r8, string
        callk r6, show, 2
        mov r9, 0
        halt r9
    .end
```

The default pool has one thread per core unless `--workers` says otherwise; we fix it at
2 so that the output does not depend on the machine:

```bash
kqa -s -o syscalls.kqo syscalls.kqa && kql syscalls.kqo -o syscalls.kqx -L $KOLOQ_STD_LIB --libs base --libs actor && kqvm --workers 2 syscalls.kqx
```

```text
collected: 1000
collected again: 0
pool created: true
named pools: 2
pool 0: actors
pool 1: batch
threads of actors: 2
```

The 1000 unreachable `Box` objects are collected; `keep`, still in a slot of `main`, is
not. The second collection finds nothing left. The default pool `actors` counts among
the named pools, so creating `batch` makes two.

In the listing, the two forms are two opcodes:

```kqa
        syscall r3, r4, r5                           ; 14: SYSCALL
```

```kqa
        syscall r3, 16, r5                           ; 20: SYSCALLK
```

## Exercises

1. Print 2 to the power 10 with `math_pow(base : float64, exp : float64) -> float64`.
2. Print the value of the environment variable `GREETING`, or `GREETING is not set`.
   Use `os_has_env(name : string) -> bool` and `os_get_env(name : string) -> string`.

<details>
<summary>Solutions</summary>

1. ```kqa
   .export main
   .extern native io_println fn
   .extern native math_pow fn

   .text
       .fn main()
       .text
           mov r2, 2.0
           mov r3, 10.0
           calln r1, math_pow, 2               ; 2 to the power 10
           mov (float64) r5, (float64) r1
           cast r5, string
           calln r4, io_println, 1
           mov r6, 0
           halt r6
       .end
   ```

   ```text
   1024.0
   ```

2. ```kqa
   .export main
   .extern native io_println fn
   .extern native os_has_env fn
   .extern native os_get_env fn

   .text
       .fn main()
       .text
           mov r2, "GREETING"
           calln r1, os_has_env, 1
           jz (bool) r1, missing
           mov r2, "GREETING"                  ; the call's window was the native's: set it again
           calln r1, os_get_env, 1
           mov (string) r4, (string) r1
           calln r3, io_println, 1
           jmp out
       missing:
           mov (string) r4, "GREETING is not set"
           calln r3, io_println, 1
       out:
           mov r5, 0
           halt r5
       .end
   ```

   ```bash
   kqvm greeting.kqx
   GREETING="hello there" kqvm greeting.kqx
   ```

   ```text
   GREETING is not set
   hello there
   ```

</details>

## Pitfalls

- **Reading a result without a modifier.** The assembler refuses it:

  ```text
  untyped.kqa:31:17: error[KQA-E221]: `r2` is read before any write typed it
     31 |         mov r7, r2
        |                 ^^
     help: a native's, an external function's or `callr`'s result is untyped: read it as `(T) r2`
  ```

- **An argument of the wrong type.** It assembles, and the native faults. `io_println`
  given the `int32` 42:

  ```text
  kqvm: fault at opcode 0xA4 in main at word 2 (bad.kqx)
  ```

  Convert first (`cast r2, string`).
- **Counting on the arguments after the call.** The slots from `d+1` belong to the call;
  set them again before the next call.
- **Units.** `sys_sleep` and `sys_monotonic` count nanoseconds, not milliseconds.
- **The syscall operand order.** In `syscall d, k, b`, `d` gives the first argument and
  receives the result; in `syscall d, a, b`, `d` gives the function number.

## Summary

- `.extern native name fn` declares a native; `calln d, name, n` calls it with the
  arguments in `d+1 … d+n`.
- Natives check their argument types at run time; their results are read with a type
  modifier.
- Program arguments follow the `.kqx` on the `kqvm` command line; `os_args` returns them.
- `syscall` reaches the collector (`0x10`) and the actor runtime (`0x200`–`0x234`), with
  the function number in a slot or as a constant.

Next, [lesson 23](23-dynamic-libraries.md) splits a program into an executable and a
dynamic library loaded at run time.
