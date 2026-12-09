# 23. Tools

The toolchain's commands are in `$KOLOQ_STD_BIN`; the standard libraries they link are in
`$KOLOQ_STD_LIB`. Every tool prints its version with `--version`.

## 23.1 `kqa`, the assembler

```
kqa [-h] [--version] [-o OUTPUT] [-d DIRECTORY] [-g] [-s] input [input ...]
```

| Option | Effect |
|---|---|
| `input` | `.kqa` files, glob patterns (`*.kqa`, `src/**/*.kqa`), directories (searched recursively), or names without their `.kqa` extension |
| `-o`, `--output FILE` | the object file, for a single input |
| `-d`, `--directory DIR` | the directory of the `.kqo` files (not with `-o`) |
| `-L`, `--libpath DIR` | a directory where an `.extern` finds the library it comes from and its fingerprint (`<library>.kqs`, [25.6](25-linker-directives.md#256-the-compatibility-section)); repeatable |
| `-g`, `--debug` | adds the debug section: the source line of every instruction |
| `-s`, `--silent` | prints nothing, diagnostics included |
| `-h`, `--help` | prints the usage |

Each `<name>.kqa` is assembled into `<name>.kqo`, in the current directory or in `DIR`. The
exit code is 0 when every file assembled, 1 when one failed (the others are still
assembled), 2 for a bad command line. Without `-s`, `kqa` reports each file and prints its
diagnostics:

```text
example.kqa:10:9: error[KQA-E222]: `add`: int32 and int64 do not mix (write the conversion)
   10 |         add r2, a, b
      |         ^^^
```

[Appendix D](appendix-d-error-codes.md) lists the codes.

## 23.2 `kql`, the linker

```
kql [options] -o OUTPUT inputs...
```

| Option | Effect |
|---|---|
| `inputs` | `.kqo` files: files, glob patterns, directories, or names without their extension |
| `-o`, `--output FILE` | the output: `.kqx`, `.kqs` or `.kqd` |
| `-l`, `--library` | a static library (`.kqs`) instead of an executable |
| `-D`, `--dynamic` | a dynamic library (`.kqd`) |
| `-e`, `--entry NAME` | the entry function (default `main`); it must be exported |
| `-L`, `--libpath DIR` | a directory where libraries are looked for (repeatable; default: the current directory) |
| `--libs NAME` | links the static library `NAME.kqs` (repeatable) |
| `-v`, `--verbose` | reports the outcome of the link |
| `-s`, `--silent` | prints nothing |
| `--lazy`, `--bind-now`, `--init F`, `--fini F` | dynamic library options ([21.1](21-dynamic-libraries.md#211-building-a-dynamic-library)) |
| `--package-name`, `--package-version`, `--package-checksum` | the package identity written into a library |
| `--heap-size SIZE`, `--stack-size SIZE` | the heap and stack the program needs (`64M`, `4M`), written into the executable; the VM uses at least these |

Nothing is written when the link fails. The exit code is 0 on success, 1 when the link
fails, 2 for a bad command line. [Chapter 25](25-linker-directives.md) describes what the
linker keeps.

```bash
kql main.kqo util.kqo -o app.kqx -L $KOLOQ_STD_LIB --libs base --libs actor
kql util.kqo -l -o util.kqs                 # a static library
kql main.kqo -o app.kqx -L . --libs util    # linked with it
kql plugin.kqo -D -o plugin.kqd             # a dynamic library
```

## 23.3 `kqvm`, the virtual machine

```
kqvm [--heap-size N] [--stack-size N] [--workers N] [-l DIR]... [--] <file.kqx> [args...]
```

| Option | Effect |
|---|---|
| `--heap-size N`, `--stack-size N` | the heap and the stack (`64M`, `512k`, `1G`); also `KOLOQ_VM_HEAP_SIZE`, `KOLOQ_VM_STACK_SIZE` |
| `--workers N` | the number of worker threads of the actor runtime (default: one per core) |
| `-l`, `--lib-dir DIR` | where dynamic libraries are looked for (repeatable) |
| `--dynlib-size SIZE`, `--dynlib-allow LIST`, `--type-table N` | dynamic library settings ([21.4](21-dynamic-libraries.md#214-where-the-vm-looks)) |
| `--` | ends the options: the program follows, even if its name starts with `-` |

`kqvm` finds the toolchain it belongs to from its own path, links resolved: when the
directory above its `bin/` holds `lib/root.kqs`, it sets `KOLOQ_STD_LIB`, `KOLOQ_STD_BIN`
and `KOLOQ_STD_DOC` (if `doc/` exists) to that toolchain's `lib/`, `bin/` and `doc/`, each
only if it is not set. The data files of the standard library (`unicode_names.dat`, the
time-zone database) and the tools that run on this VM, with the processes they start, find
their files without a variable.

What follows the program is its arguments. The exit code is the program's
([6.3](06-functions.md#63-the-entry-function)). An uncaught exception prints
`kqvm: <file>: uncaught <Class>: <message>` and exits with 1; a fault prints the instruction
that failed and exits with 1:

```text
kqvm: fault at opcode 0xBB in main at word 32 (a.kqx)
```

`word 32` is the index of the instruction in the program's text, as `kqdis` numbers it.

## 23.4 `kqdis`, the disassembler

```
kqdis <file...> [-o out.kqa] [-d dir] [-s] [-h] [--version]
```

| Option | Effect |
|---|---|
| `-o`, `--output FILE` | the listing, for a single input (default: `<name>.kqa` in the current directory) |
| `-d`, `--directory DIR` | the directory of the listings (not with `-o`) |
| `-s`, `--source` | interleaves the source lines (the binary needs a debug section: `kqa -g`) |

`kqdis` reads objects, executables and libraries, and writes an NXA listing: the exports,
the externals (the natives from the `calln` words), the types, the globals with their
values, and one `.fn` per function with its parameters, its locals, its `.frame` and its
instructions. A slot is written as the parameter or local that lives there, else `r<k>`;
a temporary's type is given by a modifier where the instruction does not tell it; labels
`L<word>` mark the jump targets; each line ends with the word's index and its typed
operation:

```kqa
; hello: an object disassembled by kqdis
.export main
.extern native io_println fn
.text

    .fn main()
    .frame 3
    .text
        mov r1, "Hello, NXA!"                        ; 0: LOADK
        calln r0, io_println, 1                      ; 1: CALLN
        mov r2, 0                                    ; 3: LOADI
        halt r2                                      ; 4: HALT
    .end
```

The listing of an object assembles back to the same object, with the exceptions of
[8.4](08-blocks.md#84-an-example) (block locals) and of character constants outside
ASCII, which `kqdis` writes with an escape the assembler does not read (`'\xe9'` for `'é'`). The listing of an
executable shows the program after linking: the types of the libraries, the functions the
entry reaches, and the method calls by their slot numbers. Its classes keep what the object
said of them: `exclusive` and the `handles` of a method that receives a signal (the RTTI
keeps them beside the types). The libraries are linked into it: its only `.extern` are the
natives, so it has none of the `from <library> <package> <version> = 0x<fingerprint>` of an
object's externals ([25](25-linker-directives.md)).

To see the code the Koloq compiler produces for a construct, compile it and disassemble the
executable:

```bash
kqc prog.kq -kqx prog.kqx
kqdis prog.kqx -o prog.kqa
```

## 23.5 `koloq-dbg`, the debugger

```
koloq-dbg [OPTIONS] [target.kqx]
```

| Option | Effect |
|---|---|
| `-b`, `--breakpoint LOC` | an initial breakpoint: a line (`10`) or a function (`main`) |
| `-w`, `--watch EXPR` | an initial watch expression |
| `-c`, `--config FILE` | a TOML configuration file |
| `--vm c99` | the VM it launches (the only one) |
| `--adapter-cmd CMD` | the command line of another debug adapter |

`koloq-dbg` is a terminal interface over the VM's debug adapter. It steps through the source
lines of a program assembled with `-g`, and shows the parameters and locals of each frame
by name, a block's locals while the program is inside the block.

A pause made while a thread runs native code -- a native that computes, a C function called
through `lang.ffi` -- stops the program but not that thread: it is shown `(RUNNING)`, and has
no frame (its stack is empty, its variables are not read) until it reaches an instruction.
