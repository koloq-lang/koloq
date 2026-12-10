# Lesson 01: The Toolchain and Your First Program

In this lesson you write the smallest KQA program that runs, and you push it through
every tool of the chain: the assembler `kqa`, the linker `kql`, the virtual machine `kqvm`,
the disassembler `kqdis`, and the debugger `koloq-dbg`.

## What you will learn

- What KQA is and where it sits between Koloq source code and the virtual machine.
- The shape of every KQA file: `.export`, `.text`, and functions declared with `.fn`.
- The two instructions of the day: `mov` and `halt`.
- How to assemble (`.kqa` → `.kqo`), link (`.kqo` → `.kqx`), run, and disassemble.

## The idea

KQA (Koloq Assembly) is the assembly language of the Koloq virtual machine. It is a
*typed* assembly language: every value the machine handles lives in a **slot** of the
current function's frame, every slot has a type, and the assembler uses those types to
choose the exact machine instruction. The Koloq compiler `kqc` produces the same
instructions you will write by hand in this tutorial.

A program goes through four stages:

```
 hello.kqa   KQA source text (you write this)
     │
     │  kqa   the assembler: checks the text, encodes the instructions
     ▼
 hello.kqo   an object file: code plus the names it exports and the names it needs
     │
     │  kql   the linker: joins objects and libraries, resolves every name
     ▼
 hello.kqx   an executable
     │
     ├──── kqvm    runs it
     ├──── kqdis    prints it back as KQA text
     └──── koloq-dbg  steps through it, instruction by instruction
```

Why two steps between the text and the executable? An object file describes **one** unit
of code. A real program is made of several units (your files, the standard library), and
only the linker sees all of them at once: it checks that every name a unit uses is defined
somewhere, and that the entry point (`main` by default) exists and is exported.

### The tools at a glance

| Tool | Reads | Writes | Role |
|---|---|---|---|
| `kqa` | `.kqa` | `.kqo` | the assembler |
| `kql` | `.kqo`, `.kqs` | `.kqx`, `.kqs`, `.kqd` | the linker: executables, static libraries, dynamic libraries |
| `kqvm` | `.kqx` | | the virtual machine |
| `kqdis` | `.kqo`, `.kqx`, `.kqs`, `.kqd` | `.kqa` | the disassembler: a KQA listing of a binary |
| `koloq-dbg` | `.kqx` | | the terminal debugger |

## Setting up your shell

The tools live in the `bin` directory of a Koloq development environment. Activating the
environment puts them on your `PATH` and sets `KOLOQ_STD_LIB`, the directory of the
compiled standard library:

```bash
source <prefix>/koloq.source
```

(`<prefix>` is the directory `build/devenv.sh setup` created; see
`doc/BUILDING.md`, section 2.) Check that the tools answer:

```bash
kqa --version
kqvm --version
```

```text
kqa 1.0.0-beta.1+b11.dev (build 11, dev)
kqvm 1.0.0-beta.1+b11.dev (build 11, dev)
```

Your version line may differ; any version prints the same way.

## Instructions of the day

| Form | Meaning |
|---|---|
| `.export name` | make `name` visible to the linker (the entry point must be exported) |
| `.text` | the code section: it holds functions, and only functions |
| `.fn name()` … `.end` | a function; its body starts with its own `.text` line |
| `mov d, src` | copy `src` (here a number) into the slot `d` |
| `halt s` | stop the machine; the integer in slot `s` is the process exit status |

## The program

Create `minimal.kqa`:

```kqa
; minimal.kqa -- the smallest program that runs:
; it stops the machine with the exit status 0.
.export main

.text
    .fn main()
    .text
        mov r0, 0       ; slot r0 = 0
        halt r0         ; stop; r0 is the exit status
    .end
```

Line by line:

- `;` starts a comment, up to the end of the line.
- `.export main` publishes the name `main`. The linker looks for an exported `main` to
  start the program.
- The first `.text` opens the code section of the file. All code lives inside functions:
  an instruction or a label written directly under this `.text` is an error.
- `.fn main()` declares a function with no parameters. A function has its own small
  layout: optional declarations first (you will meet `.local` in lesson 03), then its own
  `.text` line, then its instructions, then `.end`.
- `mov r0, 0` writes the integer 0 into **slot 0** of `main`'s frame. `r0`, `r1`, `r2`…
  name the slots of the current function by their index. Each function call gets a fresh
  frame of slots; you never declare how many: the assembler counts them.
- `halt r0` stops the virtual machine and hands the value of `r0` to the operating system
  as the exit status.

Indentation is free; this tutorial indents function bodies to keep them readable.

## Build and run

Assemble:

```bash
kqa -o minimal.kqo minimal.kqa
```

```text
----------------------------------------
    Koloq Assembly Language Compiler
----------------------------------------
Files to compile: 1

Compiling: minimal.kqa
  Output:  minimal.kqo
  Status:  OK

----------------------------------------
Compilation complete: 1 succeeded, 0 failed
```

Link. The two `--libs` options link the standard base libraries (`base`, `actor`) found
in `$KOLOQ_STD_LIB`. This program does not use them, but most later programs will, so we
use the same command line everywhere:

```bash
kql minimal.kqo -o minimal.kqx -l $KOLOQ_STD_LIB --libs base --libs actor
```

The linker prints nothing when it succeeds. Run:

```bash
kqvm minimal.kqx
echo $?
```

```text
0
```

The program prints nothing; `echo $?` shows its exit status. Change `mov r0, 0` into
`mov r0, 42`, rebuild and run again: the status becomes `42`.

To keep the output short in the rest of the tutorial, we pass `-s` (silent) to `kqa`, and
chain the three commands:

```bash
kqa -q -o minimal.kqo minimal.kqa && kql minimal.kqo -o minimal.kqx -l $KOLOQ_STD_LIB --libs base --libs actor && kqvm minimal.kqx
```

## Look inside with `kqdis`

`kqdis` turns a binary back into KQA text:

```bash
kqdis minimal.kqo -o minimal.kqa
cat minimal.kqa
```

```kqa
; minimal: an object disassembled by kqdis
.export main
.text

    .fn main()
    .frame 1
    .text
        mov r0, 0                                    ; 0: LOADI
        halt r0                                      ; 1: HALT
    .end
```

Three things to notice:

- Each line ends with a comment `; <word>: <OPCODE>`: the position of the instruction in
  the code and the **typed opcode** the assembler chose. You wrote the generic mnemonic
  `mov`; for a small integer constant the assembler emitted `LOADI` ("load immediate").
  Later you will see `mov` become `MOVE`, `LOADK`, `GETF`, and more, depending on the
  operands.
- `.frame 1` is the frame size the assembler computed: `main` touches one slot. You may
  write `.frame N` yourself (between the declarations and `.text`) to ask for a larger
  frame; `kqdis` writes it so that its listing assembles back to the same bytes.
- The listing is valid KQA: you can feed it back to `kqa`.

With `-g`, `kqa` records which source line produced each instruction, and `kqdis --source` prints
those lines above the code:

```bash
kqa -q -g -o minimal.kqo minimal.kqa
kqdis --source minimal.kqo -o minimal.kqa
```

```kqa
; minimal: an object disassembled by kqdis
.export main
.text

    .fn main()
    .frame 1
    .text
        ; minimal.kqa:8
        ;         mov r0, 0       ; slot r0 = 0
        mov r0, 0                                    ; 0: LOADI
        ; minimal.kqa:9
        ;         halt r0         ; stop; r0 is the exit status
        halt r0                                      ; 1: HALT
    .end
```

Disassembling the *executable* (`kqdis minimal.kqx`) gives a much longer listing: the linked
base library brings its classes (the standard exceptions, the actor root class) and their
methods. Your `main` is in there, unchanged.

## Stepping with `koloq-dbg`

`koloq-dbg` is a full-screen terminal debugger. Assemble with `-g` so that it can show your
source lines, then open the executable, stopping at `main`:

```bash
kqa -q -g -o minimal.kqo minimal.kqa
kql minimal.kqo -o minimal.kqx -l $KOLOQ_STD_LIB --libs base --libs actor
koloq-dbg -b main minimal.kqx
```

Step one instruction at a time and watch the slots of the frame change. `koloq-dbg --help`
lists its options.

## When something is wrong

The assembler reports every error with its file, line, column and a code. A typo (`typo.kqa`):

```kqa
.export main
.text
    .fn main()
    .text
        mvo r0, 0
        halt r0
    .end
```

```text
typo.kqa:5:9: error[KQA-E200]: unknown instruction `mvo`
   5 |         mvo r0, 0
     |         ^^^
typo.kqa:6:14: error[KQA-E221]: `r0` is read before any write typed it
   6 |         halt r0
     |              ^^
   help: a native's, an external function's or `callr`'s result is untyped: read it as `(T) r0`
```

The second error is a consequence of the first: since the `mov` was not understood,
nothing wrote `r0` before `halt` read it. Slot types are the subject of lesson 03.

Code written outside a function is refused (`outside.kqa`):

```kqa
.export main
.text
main:
    mov r0, 7
    halt r0
```

```text
outside.kqa:3:1: error[KQA-E112]: a label or an instruction outside a `.fn`: `.text` holds only functions
   3 | main:
     | ^^^^
```

And a program whose `main` is not exported assembles, but does not link:

```text
Linking status: Failure (1 errors)
  Error: Entry point 'main' not found: no unit exports that function
```

## Exercises

1. Make the program exit with the status 3.
2. Rename the function `start`, and link it with the option `-e start` (the entry point).

<details>
<summary>Solutions</summary>

1. Replace `mov r0, 0` with `mov r0, 3`; `echo $?` prints `3`.
2. Write `.export start` and `.fn start()`, then link with
   `kql minimal.kqo -o minimal.kqx -e start -l $KOLOQ_STD_LIB --libs base --libs actor`.

</details>

## Pitfalls

- **Forgetting `.export main`**: the file assembles, but `kql` refuses to build the
  executable.
- **Forgetting a function's own `.text`**: the body of `.fn` starts with `.text`, even when
  the function declares nothing else.
- **Running an object file**: `kqvm` runs `.kqx` files only; link first.

## Summary

- Code lives in functions: `.fn name()`, its own `.text`, its instructions, `.end`.
- `r0`, `r1`… are the slots of the current function's frame; the assembler computes the
  frame size.
- `kqa` assembles, `kql` links, `kqvm` runs, `kqdis` disassembles, `koloq-dbg` steps.

Next, [lesson 02](02-hello-world-io.md) prints text on the console.
