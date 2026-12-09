# 1. Introduction

NXA (Koloq Assembly) is the textual assembly language of the Koloq Virtual Machine. It is
the language the Koloq compiler `kqc` emits on its way to bytecode, and a language you can
write by hand: to study what the VM does, to write the base libraries, or to test the
toolchain.

## 1.1 The toolchain

```
   .kqa  ──kqa──▶  .kqo  ──kql──▶  .kqx / .kqs / .kqd  ──kqvm──▶  run
 (source)       (object)        (executable / static or
                                  dynamic library)
                  ▲                       │
                  └──────── kqdis ◀─────────┘   (disassembler: any binary back to NXA)
```

| Tool | Role |
|---|---|
| `kqa` | assembles `.kqa` source files into relocatable object files (`.kqo`) |
| `kql` | links objects into an executable (`.kqx`), a static library (`.kqs`) or a dynamic library (`.kqd`) |
| `kqvm` | runs an executable |
| `kqdis` | disassembles any of these binaries into a listing that is itself NXA |
| `koloq-dbg` | the interactive debugger of executables |

[Chapter 23](23-tools.md) gives every option of these tools.

## 1.2 A first program

```kqa
; hello.kqa: prints a line and exits with 0
.export main
.extern native io_println fn

.text
    .fn main()
    .text
        mov   r1, "Hello, NXA!"
        calln r0, io_println, 1
        mov   r2, 0
        halt  r2
    .end
```

```bash
kqa -s -o hello.kqo hello.kqa
kql hello.kqo -o hello.kqx -L $KOLOQ_STD_LIB --libs base --libs actor
kqvm hello.kqx
```

```text
Hello, NXA!
```

`kqvm` exits with the value `halt` gives it, here 0. The program shows the main traits of
the language:

- Every instruction belongs to a **function** (`.fn main()` … `.end`).
- A function works in its own **frame** of numbered **slots**. `r1` and `r2` name slots 1
  and 2 of `main`'s frame; a parameter or a local declared in `.local` names a slot too.
- A **call** places its arguments in the slots that follow its destination: `calln r0,
  io_println, 1` calls the native function `io_println` with the one argument in `r1`, and
  its result, if it had one, would land in `r0`.
- Every slot has a **type**. `r1` is a `string` because the first instruction that writes
  it stores a string; `r2` is an `int32`. The assembler uses these types to choose the
  exact operation each instruction performs.

The link command names the two standard libraries every example of this guide links with:
`base` (strings, arrays, maps, the standard exception classes) and `actor` (the actor
runtime). `$KOLOQ_STD_LIB` is the directory that holds them. A program that uses neither
links without them as well.

## 1.3 The machine at a glance

| Concept | In NXA |
|---|---|
| Code | functions (`.fn`), each a sequence of 32-bit instruction words |
| Working storage | the function's frame: up to 256 slots of 16 bytes, each holding one value and its type |
| Named storage | parameters and locals are slots with names; temporaries are written `r0` … `r255` |
| Typed instructions | one mnemonic (`add`) for every type; the assembler picks the typed operation (`ADDI`, `ADDL`, `ADDF`) from the slots' types |
| Conditions | fused compare-and-jump instructions (`jlt a, b, label`) and comparisons that produce a `bool` |
| Calls | arguments in the slots after the destination; the result lands in the destination |
| Objects | classes and structs declared in `.type`; fields named `[p.x]` or reached by offset `(T) [p + d]` |
| Memory | a garbage-collected heap; global variables in `.data` and `.bss` |
| Errors | exceptions, raised with `throw`, caught through `try` regions |
| Concurrency | actors: objects with a mailbox, called by message |

[Chapter 3](03-frames-and-slots.md) describes the frame and its slots in detail; it is the
key to everything else.

## 1.4 Conventions of this guide

- Mnemonics are written in lowercase in code (`mov`, `callk`); the typed operations the
  assembler chooses are written in uppercase (`MOVE`, `ADDI`, `CALLK`).
- Directives start with a dot: `.text`, `.fn`, `.local`, `.frame`, `.end`.
- Comments start with `;` and run to the end of the line.
- A slot is written as a name (`count`, `self`) or as `r<k>` (`r0` … `r255`).
- `[ ... ]` marks a field (`[p.x]`, `(int32) [p + 4]`) or a global variable (`[counter]`).
- `(T)` before an operand is a **type modifier**: it states the type of a slot or of a
  field accessed by offset.
- The complete programs of this guide are assembled, linked and run with the commands of
  [1.2](#12-a-first-program); the output shown under a program is the output it prints.
