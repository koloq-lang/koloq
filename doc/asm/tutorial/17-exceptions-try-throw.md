# Lesson 17: Exceptions: `try`, `throw` and `exc`

Some errors cannot be handled where they happen: a division helper that receives a zero
divisor does not know what its caller wants to do about it. An **exception** carries the
error up the chain of calls until a function that knows what to do catches it. In this
lesson you define your own exception class, throw it from a function two calls deep, and
catch it in `main`.

## What you will learn

- The base library's exception class, `koloq_exception`, and how to derive your own.
- `throw s`: raise the exception object in `s`.
- `try handler [, Class]` … `try_end`: a protected region and its handler.
- `exc d`: get the exception being handled.
- Testing the class of a caught exception with `isfrom` and `istype`.

## The idea

```
 main          try handler, MathError ──────────────┐
   │ callk report                                   │ 3. the VM finds main's region:
   ▼                                                │    it accepts a MathError, so
 report        (no region)                          │    report's and safe_div's
   │ callk safe_div                                 │    frames are dropped and main
   ▼                                                │    goes on at `handler:`
 safe_div      newobj r3, MathError                 │
               throw r3  ── 1. raised here ─────────┘
                            2. no region in safe_div, none in report
```

- An exception is an **object**, an instance of `koloq_exception` or of a class derived
  from it. The base library (`--libs base`) defines `koloq_exception`; your file declares
  it with `.extern koloq_exception type` and derives its own classes from it.
- `try handler` opens a **region**; `try_end` closes it. If an exception is thrown while
  the region is active (in the region itself or in any function it calls), the VM unwinds
  the stack to the function that opened the region and jumps to `handler`.
- `try handler, Class` accepts only exceptions of `Class` or of a class derived from it.
  An exception of another class goes on to the next enclosing region.
- In the handler, `exc d` puts the exception object into `d`.
- When nothing catches an exception, the program stops with an error (lesson 18 shows the
  message).

The region must be closed by `try_end` on the normal path; the usual shape is:

```kqa
        try handler
        ...                ; the protected code
        try_end
        jmp out            ; no exception: skip the handler
    handler:
        exc r6
        ...                ; handle it
    out:
```

### The exception object

`koloq_exception` is declared by the base library as:

```kqa
    koloq_exception : class { public type : uint32, public message : string,
        public cause : ptr<koloq_exception>, public error_code : uint32,
        public stack_trace : stack_trace, ... }
```

with methods such as `what` (it returns the message). Your file knows this class only
through `.extern koloq_exception type`, which gives no layout, but you still name its
fields: the linker finds where `message` is in the class it links with. A write takes the
field's type from the value; a read says it on its destination, `mov (string) r5,
[r3.message]`:

```kqa
        mov [r3.message], r4                ; the message field
```

and you call its methods directly, declaring them as external functions:

```kqa
.extern koloq_exception@what fn
```

The fields **your** class adds are declared in your file, so you name them:
`[r3.dividend]` (exercise 2).

## Instructions of the day

| Form | Meaning |
|---|---|
| `.extern koloq_exception type` | use the base library's exception class |
| `Name : class extends koloq_exception { ... }` | your own exception class |
| `throw s` | raise the exception object in `s` |
| `try handler` | open a region that catches every exception |
| `try handler, Class` | open a region that catches `Class` and its subclasses |
| `try_end` | close the innermost region |
| `exc d` | `d` = the exception being handled (a reference) |

## The program

```kqa
; div.kqa -- throw an exception two calls deep, catch it in main
.export main
.extern native io_println fn
.extern koloq_exception type
.extern koloq_exception@what fn

.type
    MathError : class extends koloq_exception { }

.text
    ; safe_div(a, b): a / b, or a MathError when b is 0
    .fn safe_div(a : int32, b : int32) -> int32
    .text
        jeq b, 0, fail
        div r2, a, b
        ret r2
    fail:
        newobj r3, MathError
        mov r4, "division by zero refused"
        mov [r3.message], r4                ; the message field
        throw r3
    .end

    ; report(total, count): prints total / count
    .fn report(total : int32, count : int32)
    .text
        mov r3, total
        mov r4, count
        callk r2, safe_div, 2
        mov r6, r2
        cast r6, string
        calln r5, io_println, 1
        ret
    .end

    .fn main()
    .text
        try handler, MathError
        mov (int32) r2, 84
        mov (int32) r3, 2
        callk r1, report, 2                 ; 42
        mov (int32) r2, 1
        mov (int32) r3, 0
        callk r1, report, 2                 ; throws, from safe_div
        mov (string) r5, "not reached"
        calln r4, io_println, 1
        try_end
        jmp out
    handler:
        exc r6                              ; the exception being handled
        mov r8, r6
        callk r7, koloq_exception@what, 1   ; its message
        mov (string) r5, (string) r7
        calln r4, io_println, 1
    out:
        mov (string) r5, "done"
        calln r4, io_println, 1
        mov (int32) r9, 0
        halt r9
    .end
```

Points to notice:

- `MathError` adds nothing to `koloq_exception`; its class alone says what went wrong.
- `safe_div` ends with `throw` on one path and `ret r2` on the other: a function declared
  with a result may end a path with `throw` instead of `ret`.
- Neither `safe_div` nor `report` has a region: the exception passes through them. The
  line after the second call, `"not reached"`, is skipped.
- `exc r6` gives a reference; the method `what` is called on it like any method,
  `self` in the first argument slot. Its result is untyped (an external function), hence
  `(string) r7`.

## Build and run

```bash
kqa -s -o div.kqo div.kqa && kql div.kqo -o div.kqx -L $KOLOQ_STD_LIB --libs base --libs actor && kqvm div.kqx
```

```text
42
division by zero refused
done
```

## Look inside with `kqdis`

```bash
kqdis div.kqo -o div.kqa
```

```kqa
    .fn main()
    .frame 10
    .text
        try L23, MathError                           ; 7: TRY
        mov r2, 84                                   ; 8: LOADI
        ...
        try_end                                      ; 21: TRYEND
        jmp L29                                      ; 22: JMP
    L23:
        exc r6                                       ; 23: EXC
```

`TRY` names an entry of the function's **try table**: the region, its handler (`L23`, the
word where `handler:` is) and the class it accepts. Entering and leaving a region costs one
instruction each; nothing is copied.

## Exercises

1. Write a function `attempt(kind : int32)` that calls a function throwing a `MathError`
   when `kind` is 1 and a plain `koloq_exception` otherwise. `attempt` catches
   **everything** and prints `a MathError` or `something else`.
2. Give `MathError` a field `dividend : int32`, set it in `safe_div`, and print it in the
   handler of `div.kqa`.

<details>
<summary>Solutions</summary>

1. A catch-all region and an `isfrom` test:

```kqa
.export main
.extern native io_println fn
.extern koloq_exception type

.type
    MathError : class extends koloq_exception { }

.text
    ; fail(kind): throws a MathError when kind is 1, a plain koloq_exception otherwise
    .fn fail(kind : int32)
    .text
        jne kind, 1, plain
        newobj r1, MathError
        throw r1
    plain:
        newobj r2, koloq_exception
        throw r2
    .end

    ; attempt(kind): catches everything, and says what it caught
    .fn attempt(kind : int32)
    .text
        try handler
        mov r2, kind
        callk r1, fail, 1
        try_end
        ret
    handler:
        exc r3
        isfrom r3, MathError
        jz r3, other
        mov r5, "a MathError"
        calln r4, io_println, 1
        ret
    other:
        mov r5, "something else"
        calln r4, io_println, 1
        ret
    .end

    .fn main()
    .text
        mov (int32) r2, 1
        callk r1, attempt, 1
        mov (int32) r2, 2
        callk r1, attempt, 1
        mov (int32) r3, 0
        halt r3
    .end
```

```text
a MathError
something else
```

2. Declare the field:

```kqa
    MathError : class extends koloq_exception { public dividend : int32 }
```

set it after the message in `safe_div`:

```kqa
        mov [r3.dividend], a
```

and read it in the handler, after printing the message; `exc` gave a plain reference,
so cast it to `MathError` first:

```kqa
        cast r6, MathError
        mov (int32) r5, [r6.dividend]
        cast r5, string
        calln r4, io_println, 1
```

```text
42
division by zero refused
1
done
```

</details>

## Pitfalls

- **Leaving a function inside a region.** Every region a function opens must be closed by
  `try_end` on its normal path:

  ```text
  open.kqa:3:9: error[KQA-E212]: `main` ends inside a `try` without its `try_end`
     3 |     .fn main()
       |         ^^^^
  ```

- **Falling into the handler.** After `try_end`, jump over the handler, or the normal path
  runs it too.
- **Reading an inherited field of `koloq_exception` into an untyped slot**: `mov r5,
  [r3.message]` is refused (`error[KQA-E109]`), because the parent's layout is not in your
  file: say the type, `mov (string) r5, [r3.message]`.
- **Keeping values in slots above a call** that may throw: when the handler runs, read only
  what your function stored in its locals or in slots it still owns.

## Summary

- Exceptions are objects of `koloq_exception` or a subclass; `throw` raises one.
- `try handler [, Class]` … `try_end` protects a region of a function and of everything it
  calls; the VM unwinds the frames in between.
- `exc d` gives the handler the exception; `isfrom`/`istype` tell its class.
- Fields of the base class are reached by offset, your own fields by name.

Next, [lesson 18](18-finally-runtime-traps.md) adds `finally`, `rethrow`, and the exceptions
the VM throws by itself.
