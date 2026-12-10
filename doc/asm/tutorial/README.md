# Koloq Assembly (KQA) Tutorial

A hands-on path through KQA, the assembly language of the Koloq virtual machine, from a
program that only exits to a calculator made of several units, an actor and a library.

## How the lessons work

Each lesson builds one program that really runs. You write it, assemble it with `kqa`,
link it with `kql`, run it with `kqvm`, and often read it back with `kqdis`. Every output
shown in the lessons was printed by the tools. Each lesson has the same parts: what you
will learn, the idea, the instructions of the day, the program, building and running it,
exercises with solutions, pitfalls, and a summary.

Before you start, activate a Koloq development environment (see `doc/BUILDING.md`,
section 2) so that the tools are on your `PATH` and `KOLOQ_STD_LIB` is set. Every program
is built with the same command line:

```bash
kqa -q -o prog.kqo prog.kqa && kql prog.kqo -o prog.kqx -l $KOLOQ_STD_LIB --libs base --libs actor && kqvm prog.kqx
```

## The machine in one paragraph

All code lives in functions (`.fn` … `.end`). Each call gets a frame of **slots**: the
parameters first, then the locals declared with `.local`, then temporaries named `r<k>`
by their index. Every slot has a type, and the assembler picks the typed opcode from the
types of the operands (`add` becomes `ADDI`, `ADDL` or `ADDF`). A call names a slot `d`:
the arguments go in `d+1`, `d+2`…, and the result comes back in `d`. Compares fuse with
jumps (`jlt a, b, label`), objects are reached by field name (`[p.x]`), and exceptions,
arrays, strings and actors have their own instructions.

## Table of contents

### Part 1: The toolchain and the basics
1. [The Toolchain and Your First Program](01-hello-toolchain.md)
2. [Hello, World! Console Input and Output](02-hello-world-io.md)
3. [Slots, Types and `mov`](03-slots-mov.md)

### Part 2: Computing and deciding
4. [Arithmetic and Conversions](04-arithmetic-cast.md)
5. [Bits, Masks and Shifts](05-bitwise-shifts.md)
6. [Comparisons and Jumps](06-comparisons-jumps.md)
7. [Loops and Strings](07-loops-strings.md)

### Part 3: Functions and frames
8. [Functions and Calls](08-functions-calls.md)
9. [Call Windows, Recursion and Multi-File Programs](09-call-windows-recursion.md)
10. [Scoped Blocks](10-scoped-blocks.md)

### Part 4: Types, structs and arrays
11. [User Types: Aliases, Enums, Variants and Tuples](11-types-enums.md)
12. [Structs, Fields and Addresses](12-structs-fields.md)
13. [Arrays](13-arrays.md)

### Part 5: Objects
14. [Classes and Instances](14-classes-instances.md)
15. [Methods, Direct Calls and Virtual Calls](15-methods-callm.md)
16. [Inheritance, Overriding and Polymorphism](16-inheritance-vtables.md)

### Part 6: Exceptions
17. [Exceptions: `try`, `throw` and `exc`](17-exceptions-try-throw.md)
18. [`finally`, `rethrow`, and the VM's Own Exceptions](18-finally-runtime-traps.md)

### Part 7: Actors
19. [Actors and `actor_spawn`](19-actors-spawn.md)
20. [Asynchronous Messages and Futures](20-actor-messaging-futures.md)
21. [Timers, Pools and Supervision](21-actor-timers-pools.md)

### Part 8: The system around the VM
22. [Native Functions and System Calls](22-natives-syscalls.md)
23. [Dynamic Libraries (`.kqd`)](23-dynamic-libraries.md)
24. [Calling C (FFI)](24-ffi-c-interop.md)

### Part 9: Capstone
25. [Capstone Project: KoloqCalc](25-capstone-project.md)

## Reference

- [`doc/asm/guide/`](../guide/README.md): the KQA guide, its grammar in [appendix C](../guide/appendix-c-grammar.md).
- [`doc/format/opcodes.md`](../../format/opcodes.md): every opcode, its operands and what
  it does; [`doc/format/kqx.md`](../../format/kqx.md) part 6: the instruction forms.
