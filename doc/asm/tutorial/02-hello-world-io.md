# Lesson 02: Hello, World! Console Input and Output

The program of lesson 01 ran silently. In this lesson your programs talk: they print text
and numbers, write to the error stream, and read a line typed by the user. Along the way
you meet your first **call**: a call of a *native*, a function built into the virtual
machine.

## What you will learn

- How to declare a native function with `.extern native … fn`.
- How to call it with `calln`, the arguments placed in the slots just above the result.
- The console natives: `io_print`, `io_println`, `io_eprintln`, `io_read_line`.
- How to turn a number into text with `cast d, string`.
- Why a native's result must be read with a type modifier, `(string) r3`.

## The idea

The virtual machine comes with a catalog of **natives**: functions written in C inside
`kqvm`, for everything the machine cannot do by itself (the console, files, time, math…).
A file names the natives it uses in a declaration at the top:

```kqa
.extern native io_println fn
```

and calls them with `calln`:

```kqa
calln d, native, n
```

The rule of every call in KQA is the same: **the result lands in slot `d`, the `n`
arguments sit in the slots right after it, `d+1` … `d+n`**. So to print the string in
`r2`, you call with `d = r1`:

```
 slot:   r1          r2
       ┌──────────┬──────────────────┐
       │ (result) │ "Hello, World!"  │   calln r1, io_println, 1
       └──────────┴──────────────────┘
          d          d+1 = argument 1
```

You choose `d`: any slot works as long as the arguments follow it. Lesson 08 explains
this "call window" in full; for now, place the arguments, then call.

`io_println` wants a **string**. To print a number, first convert it: `cast d, string`
turns the integer, float, bool or char in slot `d` into its text, in place.

## Instructions of the day

| Form | Meaning |
|---|---|
| `.extern native name fn` | declare a native function this file calls |
| `calln d, name, n` | call the native `name` with the `n` arguments in `d+1..d+n`; its result goes to `d` |
| `cast d, string` | convert the value in `d` into a string, in place |
| `mov d, "text"` | load a string constant into `d` |

The console natives:

| Native | Arguments | Result |
|---|---|---|
| `io_print` | a string | none: prints it, no newline |
| `io_println` | a string | none: prints it and a newline |
| `io_eprintln` | a string | none: prints it and a newline on the error stream (stderr) |
| `io_read_line` | none | the next line of standard input, without its newline; an empty string at the end of the input |

## The program

`hello.kqa` prints a line, then a sentence and a number:

```kqa
; hello.kqa -- text and numbers on the console
.export main
.extern native io_print fn
.extern native io_println fn

.text
    .fn main()
    .text
        mov r2, "Hello, World!"
        calln r1, io_println, 1        ; prints r2, then a newline

        mov r2, "The answer is "
        calln r1, io_print, 1          ; no newline
        mov r4, 42                     ; an int32
        cast r4, string                ; r4 becomes the string "42"
        mov r2, r4
        calln r1, io_println, 1

        mov r5, 0
        halt r5
    .end
```

- `mov r2, "Hello, World!"` loads a string constant. The assembler stores the text in the
  object's constant pool and emits a load of that constant.
- `calln r1, io_println, 1`: one argument, in `r1 + 1 = r2`. `io_println` returns
  nothing, so `r1` simply receives no useful value.
- `mov r4, 42` then `cast r4, string`: `r4` holds the integer 42, then the string `"42"`.
- `mov r2, r4` copies the string into the argument slot, and we print it.

## Build and run

```bash
kqa -s -o hello.kqo hello.kqa && kql hello.kqo -o hello.kqx -L $KOLOQ_STD_LIB --libs base --libs actor && kqvm hello.kqx
```

```text
Hello, World!
The answer is 42
```

## Reading input

`greet.kqa` asks for a name, reads it, and greets it:

```kqa
; greet.kqa -- asks for a name and greets it
.export main
.extern native io_print fn
.extern native io_println fn
.extern native io_eprintln fn
.extern native io_read_line fn

.text
    .fn main()
    .text
        mov r2, "What is your name? "
        calln r1, io_print, 1
        calln r3, io_read_line, 0      ; no argument; the line lands in r3
        mov r2, "Hello, "
        calln r1, io_print, 1
        mov r2, (string) r3            ; r3 is untyped: say it holds a string
        calln r1, io_println, 1
        mov r2, "(greeting done)"
        calln r1, io_eprintln, 1       ; to the error stream
        mov r4, 0
        halt r4
    .end
```

`io_read_line` takes no argument (`n = 0`), so the call needs no argument slot; its
result lands in `r3`.

The new piece is `(string) r3`. The assembler knows the type of every slot from the
instruction that writes it (lesson 03), but it does not know what a native returns: after
`calln`, `r3` is **untyped**. The modifier `(string)` tells the assembler what the slot
holds at this read. Without it, the assembler stops:

```text
untyped.kqa:8:17: error[KQA-E221]: `r3` is read before any write typed it
   8 |         mov r2, r3
     |                 ^^
   help: a native's, an external function's or `callr`'s result is untyped: read it as `(T) r3`
```

Feed the program its input through a pipe:

```bash
kqa -s -o greet.kqo greet.kqa && kql greet.kqo -o greet.kqx -L $KOLOQ_STD_LIB --libs base --libs actor
echo Ada | kqvm greet.kqx
```

```text
(greeting done)
What is your name? Hello, Ada
```

The two streams are separate, and the standard output is buffered while the error
stream is not: here the error line appeared before the normal output. Send stderr away to
see only the normal output:

```bash
echo Ada | kqvm greet.kqx 2>/dev/null
```

```text
What is your name? Hello, Ada
```

Run `kqvm greet.kqx` without a pipe and type your name, then Enter.

## Look inside with `kqdis`

```bash
kqdis hello.kqo -o hello.kqa
```

```kqa
; hello: an object disassembled by kqdis
.export main
.extern native io_print fn
.extern native io_println fn
.text

    .fn main()
    .frame 6
    .text
        mov r2, "Hello, World!"                      ; 0: LOADK
        calln r1, io_println, 1                      ; 1: CALLN
        mov r2, "The answer is "                     ; 3: LOADK
        calln r1, io_print, 1                        ; 4: CALLN
        mov r4, 42                                   ; 6: LOADI
        cast r4, string                              ; 7: CAST
        mov r2, r4                                   ; 8: MOVE
        calln r1, io_println, 1                      ; 9: CALLN
        mov r5, 0                                    ; 11: LOADI
        halt r5                                      ; 12: HALT
    .end
```

- A string constant is a `LOADK` (load from the constant pool); a small integer is a
  `LOADI`; a copy between slots is a `MOVE`. The generic `mov` covers all three.
- A `CALLN` takes **two** code words (look at the numbering: 1, then 3): the second word
  holds the argument count.
- The frame has 6 slots: `r0` to `r5`. `r0` is never used here, and that is fine.

## Exercises

1. Write a program that prints `to stdout` on the standard output, `to stderr` on the
   error stream, and exits with the status 1.
2. Write an echo program: read one line and print it twice.
3. Print the float `2.5`, the bool `true` and the char `'Z'`, one per line.

<details>
<summary>Solutions</summary>

1.
```kqa
.export main
.extern native io_println fn
.extern native io_eprintln fn
.text
    .fn main()
    .text
        mov r2, "to stdout"
        calln r1, io_println, 1
        mov r2, "to stderr"
        calln r1, io_eprintln, 1
        mov r3, 1
        halt r3
    .end
```
`kqvm ex1.kqx 2>/dev/null; echo $?` prints `to stdout`, then `1`.

2.
```kqa
.export main
.extern native io_println fn
.extern native io_read_line fn
.text
    .fn main()
    .text
        calln r1, io_read_line, 0
        mov (string) r3, (string) r1
        calln r2, io_println, 1
        mov (string) r3, (string) r1
        calln r2, io_println, 1
        mov r4, 0
        halt r4
    .end
```
`echo ping | kqvm echo2.kqx` prints `ping` twice. The argument is placed again before
the second call: a call may use the slots above its `d`.

3.
```kqa
.export main
.extern native io_println fn
.text
    .fn main()
    .text
        mov r2, 2.5
        cast r2, string
        calln r1, io_println, 1
        mov (bool) r2, true
        cast r2, string
        calln r1, io_println, 1
        mov (char) r2, 'Z'
        cast r2, string
        calln r1, io_println, 1
        mov r3, 0
        halt r3
    .end
```
```text
2.5
true
Z
```
`r2` changes type twice: the modifiers `(bool)` and `(char)` say so (lesson 03 explains
why they are needed).

</details>

## Pitfalls

- **Calling a native you did not declare**: the assembler asks for the declaration.

  ```text
  noext.kqa:6:19: error[KQA-E208]: `io_println` is not declared `.extern native io_println fn`
  ```

- **Printing a number directly**: `io_println` takes a string. Given an `int32`, the
  native refuses its argument and the machine stops with a fault:

  ```text
  kqvm: fault at opcode 0xA4 in main at word 2 (bad.kqx)
  ```

  Convert first with `cast d, string`.

- **Putting the argument in the wrong slot**: with `calln r1, …, 1` the argument is in
  `r2`, not in `r1`.

## Summary

- Natives are declared with `.extern native name fn` and called with `calln d, name, n`.
- A call's arguments are in `d+1..d+n`; its result lands in `d`.
- `cast d, string` turns a number, bool or char into text.
- A native's result is untyped: read it as `(T) r<k>`.

Next, [lesson 03](03-slots-mov.md) looks closely at slots, their types, and `mov`.
