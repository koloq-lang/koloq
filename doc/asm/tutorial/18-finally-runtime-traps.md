# Lesson 18: `finally`, `rethrow`, and the VM's Own Exceptions

Lesson 17 caught exceptions your code threw. This lesson completes the picture: a
**finally** block that runs on every path, handlers that accept only one class and let the
others through, `rethrow` to pass an exception on after looking at it, the exceptions the
**VM** throws by itself (division by zero, index out of range, bad cast, null reference),
and what happens when nobody catches an exception.

## What you will learn

- `try handler, finally` and the `finally` … `finally_end` block.
- Which paths run the finally block by themselves, and which ones must jump to it.
- A typed handler that does not accept an exception: the finally runs, the exception goes on.
- `rethrow` from a handler.
- The standard exception classes the VM throws, and the message of an uncaught exception.

## The idea

A region may name two places: a **handler** and a **finally block**.

```kqa
        try handler, cleanup [, Class]
        ...                      ; protected code
        try_end
        jmp cleanup              ; normal path: go through the finally block
    handler:
        ...                      ; an accepted exception lands here
        jmp cleanup              ; then go through the finally block too
    cleanup:
        finally                  ; the finally block starts with its label and `finally`
        ...
        finally_end              ; and ends with `finally_end`
        ...                      ; the code after it
```

What reaches the finally block:

| Path | How it gets to `cleanup` |
|---|---|
| the protected code ends normally | your `jmp cleanup` after `try_end` |
| an exception the region accepts | the VM jumps to `handler`; your `jmp cleanup` at its end |
| an exception the region does **not** accept (wrong class) | the VM runs the finally block by itself; at `finally_end` the exception goes on to the enclosing region |

So the finally block always runs, as long as your normal path and your handler both end
with `jmp cleanup`.

Inside a handler, `rethrow` throws the exception being handled again, to the regions
around the current one (or the callers). Use it to log or clean up and let someone else
decide.

### Exceptions the VM throws

Some instructions fail at run time. The VM then throws an instance of a standard class,
defined by the base library and derived from `koloq_exception`:

| Failure | Instruction (example) | Class |
|---|---|---|
| integer division by zero | `div`, `mod` | `koloq_division_by_zero_exception` |
| index out of range | `geti`, `seti` | `koloq_index_out_of_bounds_exception` |
| a cast that does not hold | `cast` | `koloq_type_cast_exception` |
| a field read through `null` | `mov d, [o.f]` | `koloq_null_pointer_exception` |

You catch them like your own: `.extern koloq_division_by_zero_exception type`, then a
typed region or an `istype` test in a catch-all handler.

## Instructions of the day

| Form | Meaning |
|---|---|
| `try handler, finally` | a region with a handler and a finally block |
| `try handler, finally, Class` | the same, accepting only `Class` and its subclasses |
| `label:` then `finally` | the start of the finally block the `try` named |
| `finally_end` | its end: an exception passing through goes on from here |
| `rethrow` | in a handler: throw the current exception again |

## The program

`traps.kqa` provokes three VM exceptions and one success, catches each in a catch-all
handler that tells them apart, and runs the same finally block every time:

```kqa
; traps.kqa -- exceptions the VM throws by itself, and a finally that always runs
.export main
.extern native io_println fn
.extern koloq_division_by_zero_exception type
.extern koloq_index_out_of_bounds_exception type
.extern koloq_type_cast_exception type

.type
    Ints : array<int64, 0>
    Animal : class { public legs : int32 }
    Dog : class extends Animal { }

.text
    .fn say(s : string)
    .text
        mov r2, s
        calln r1, io_println, 1
        ret
    .end

    ; risky(kind): 0 divides by zero, 1 reads past the end of an array,
    ; 2 casts an Animal to a Dog, anything else succeeds
    .fn risky(kind : int32)
    .text
        jeq kind, 0, divide
        jeq kind, 1, index
        jeq kind, 2, badcast
        mov r2, "no problem"
        callk r1, say, 1
        ret
    divide:
        mov r3, 0
        div r3, kind, r3
        ret
    index:
        mov (int64) r4, 3
        newarr r5, Ints, r4               ; three elements: 0, 1, 2
        mov (int64) r4, 3
        geti r6, r5, r4                   ; element 3
        ret
    badcast:
        newobj r7, Animal
        cast r7, Dog
        ret
    .end

    ; guarded(kind): catches anything risky throws; the finally always runs
    .fn guarded(kind : int32)
    .text
        try handler, cleanup
        mov r2, kind
        callk r1, risky, 1
        try_end
        jmp cleanup
    handler:
        exc r3
        mov r4, r3
        istype r4, koloq_division_by_zero_exception
        jnz r4, div0
        mov (ptr) r4, r3
        istype r4, koloq_index_out_of_bounds_exception
        jnz r4, oob
        mov (ptr) r4, r3
        istype r4, koloq_type_cast_exception
        jnz r4, cast
        mov r6, "something else"
        callk r5, say, 1
        jmp cleanup
    div0:
        mov r6, "caught: division by zero"
        callk r5, say, 1
        jmp cleanup
    oob:
        mov r6, "caught: index out of bounds"
        callk r5, say, 1
        jmp cleanup
    cast:
        mov r6, "caught: bad cast"
        callk r5, say, 1
        jmp cleanup
    cleanup:
        finally
        mov r6, "cleanup"
        callk r5, say, 1
        finally_end
        ret
    .end

    .fn main()
    .local
        k : int32
    .text
        mov k, 0
    loop:
        jgt k, 3, done
        mov r2, k
        callk r1, guarded, 1
        add k, k, 1
        jmp loop
    done:
        mov (int32) r3, 0
        halt r3
    .end
```

Points to notice:

- `istype` works in place, so the handler keeps the exception in `r3` and tests a copy in
  `r4`. After the first test `r4` holds a bool; writing the reference into it again needs
  the modifier `(ptr)`.
- The three failing instructions are ordinary ones (`div`, `geti`, `cast`); nothing in the
  code marks them as able to throw.
- Every path of `guarded` ends at `cleanup`, so `cleanup` is printed four times.

## Build and run

```bash
kqa -q -o traps.kqo traps.kqa && kql traps.kqo -o traps.kqx -l $KOLOQ_STD_LIB --libs base --libs actor && kqvm traps.kqx
```

```text
caught: division by zero
cleanup
caught: index out of bounds
cleanup
caught: bad cast
cleanup
no problem
cleanup
```

## Handlers that do not match, and `rethrow`

`layers.kqa` stacks three functions. `inner` accepts only `MathError` but throws something
else; `middle` catches everything, reports, and rethrows; `main` finally handles it:

```kqa
; layers.kqa -- a handler that does not match, a finally on the way out, rethrow
.export main
.extern native io_println fn
.extern koloq_exception type
.extern koloq_exception@what fn

.type
    MathError : class extends koloq_exception { }

.text
    .fn say(s : string)
    .text
        mov r2, s
        calln r1, io_println, 1
        ret
    .end

    ; inner: catches only MathError, but throws a plain koloq_exception
    .fn inner()
    .text
        try handler, cleanup, MathError
        newobj r1, koloq_exception
        mov r2, "disk full"
        mov [r1.message], r2
        throw r1
        try_end
        jmp cleanup
    handler:
        mov r4, "inner: a MathError (not expected)"
        callk r3, say, 1
        jmp cleanup
    cleanup:
        finally
        mov r4, "inner: cleanup"
        callk r3, say, 1
        finally_end
        ret
    .end

    ; middle: catches everything, reports, and passes the exception on
    .fn middle()
    .text
        try handler
        callk r1, inner, 0
        try_end
        ret
    handler:
        mov r3, "middle: seen, passing it on"
        callk r2, say, 1
        rethrow
    .end

    .fn main()
    .text
        try handler
        callk r1, middle, 0
        try_end
        jmp out
    handler:
        exc r2
        mov r4, r2
        callk r3, koloq_exception@what, 1
        mov r6, "main: caught"
        callk r5, say, 1
        mov (string) r6, (string) r3
        callk r5, say, 1
    out:
        mov (int32) r7, 0
        halt r7
    .end
```

```bash
kqa -q -o layers.kqo layers.kqa && kql layers.kqo -o layers.kqx -l $KOLOQ_STD_LIB --libs base --libs actor && kqvm layers.kqx
```

```text
inner: cleanup
middle: seen, passing it on
main: caught
disk full
```

Follow the exception: `inner`'s region does not accept a plain `koloq_exception`, so its
handler is skipped, but its finally block runs (`inner: cleanup`) and the exception leaves
`inner` at `finally_end`. `middle` catches it, prints, and `rethrow`s it. `main` catches it
and prints its message.

Regions also nest inside one function: a `try` inside another region's protected code
opens an inner region, and its `try_end` closes it. A `rethrow` from the inner handler goes
to the outer region of the same function.

## When nobody catches it

`uncaught.kqa` throws without any region:

```kqa
; uncaught.kqa -- nobody catches this one
.export main
.extern native io_println fn
.extern koloq_exception type

.type
    MathError : class extends koloq_exception { }

.text
    .fn main()
    .text
        mov r2, "before"
        calln r1, io_println, 1
        newobj r3, MathError
        mov r4, "nobody catches me"
        mov [r3.message], r4
        throw r3
    .end
```

The program prints `before` on its standard output, then the VM reports the exception on
the standard error and exits with the status 1:

```bash
kqvm uncaught.kqx 2>/dev/null; echo "exit status: $?"
```

```text
before
exit status: 1
```

```bash
kqvm uncaught.kqx >/dev/null
```

```text
kqvm: uncaught.kqx: uncaught MathError: nobody catches me
kqvm: fault at opcode 0xF4 in main at word 6 (uncaught.kqx)
```

The first line names the class and the message; the second the instruction that threw
(`0xF4` is `THROW`), its function and its position. An uncaught VM exception looks the
same, with the standard class's short name:

```text
kqvm: uc2.kqx: uncaught DivisionByZeroException: division by zero
kqvm: fault at opcode 0x26 in main at word 2 (uc2.kqx)
```

## Look inside with `kqdis`

```bash
kqdis traps.kqo -o traps.kqa
```

```kqa
    .fn guarded(kind : int32)
    .frame 7
    .text
        try L26, L48                                 ; 21: TRY
        mov r2, kind                                 ; 22: MOVE
        callk r1, risky, 1                           ; 23: CALLK
        try_end                                      ; 24: TRYEND
        jmp L48                                      ; 25: JMP
    L26:
        exc r3                                       ; 26: EXC
```

and further down:

```kqa
    L48:
        finally                                      ; 48: FINALLY
        ...
        finally_end                                  ; 51: FINALLYEND
```

`kqdis` names the handler and the finally block by the words where they start. The `try`,
`finally` and `finally_end` words all carry the index of the same entry of the function's
try table.

## Exercises

1. Add a case 4 to `risky` that reads a field through a `null` reference, and teach the
   handler of `guarded` to recognise `koloq_null_pointer_exception`.
2. In `layers.kqa`, make `inner`'s region accept `koloq_exception` instead of `MathError`,
   and its handler print `inner: caught it`. What does the program print now?

<details>
<summary>Solutions</summary>

1. Declare the class, add the case, test it in the handler, and run `k` up to 4:

```kqa
.extern koloq_null_pointer_exception type
```

```kqa
        jeq kind, 4, nilread
```

```kqa
    nilread:
        mov (Animal) r8, null
        mov r9, [r8.legs]
        ret
```

```kqa
        mov (ptr) r4, r3
        istype r4, koloq_null_pointer_exception
        jnz r4, nil
```

```kqa
    nil:
        mov r6, "caught: null reference"
        callk r5, say, 1
        jmp cleanup
```

```kqa
        jgt k, 4, done
```

The output gains two lines:

```text
caught: null reference
cleanup
```

2. `inner` now accepts the exception: its handler runs, then its finally block, and
   `inner` returns normally. `middle` and `main` see nothing:

```text
inner: caught it
inner: cleanup
```

</details>

## Pitfalls

- **Forgetting `jmp cleanup`** after `try_end` or at the end of a handler: the finally
  block is then skipped on that path. Only an exception the region does not accept goes
  through it by itself.
- **A finally block that does not start with `finally`**: the label the `try` names must be
  followed by the instruction `finally` (`KQA-E212` otherwise).
- **`rethrow` outside a handler**: it throws the exception being handled; use it only in a
  handler.
- **Reading the order of the two streams**: the VM's message goes to the standard error,
  the program's output to the standard output; when both are redirected to one place, their
  order may differ from the order of the events.

## Summary

- `try handler, finally [, Class]` gives a region a finally block, from its label and
  `finally` to `finally_end`.
- Route the normal path and the handler to the finally block with `jmp`; an exception the
  region does not accept runs it on its way out.
- `rethrow` passes the current exception to the enclosing regions and callers.
- The VM throws `koloq_division_by_zero_exception`, `koloq_index_out_of_bounds_exception`,
  `koloq_type_cast_exception` and `koloq_null_pointer_exception`; an uncaught exception
  ends the program with its class and message on the standard error and the status 1.

Next, [lesson 19](19-actors-spawn.md) starts concurrency: actors.
