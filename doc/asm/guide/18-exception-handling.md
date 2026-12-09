# 18. Exception Handling

An exception is an object thrown by `throw` or by the VM. It travels up the calls until a
`try` region accepts it; the program then continues at the region's handler.

## 18.1 The instructions

| Instruction | Effect | Operation |
|---|---|---|
| `try handler [, finally] [, Class] { \| handler [, finally] [, Class] }` | opens a try region, with one handler or several | `TRY` (one a handler) |
| `try_end` | closes the innermost open region | `TRYEND` |
| `finally` | first instruction of a finally block, right after its label | `FINALLY` |
| `finally_end` | last instruction of a finally block | `FINALLYEND` |
| `throw s` | throws the object in `s` | `THROW` |
| `throw s, h` | in a handler: throws `s`, with `h` (the exception the handler handles) as its cause when `s` has none | `THROW` (C = 1) |
| `rethrow` | throws again the exception being handled | `RETHROW` |
| `exc d` | writes the exception being handled into `d` (a `ptr`) | `EXC` |

## 18.2 Try regions

```kqa
        try   handler, cleanup, my_exception    ; handler label, finally label, class
        ...                                     ; the guarded instructions
        try_end
```

- `handler` and `finally` are labels of the function. The class, a type of `.type` or an
  `.extern … type`, is the class the handler accepts, derived classes included; without it
  the handler accepts every exception. When the second operand names a type, it is the
  class and there is no finally.
- `try f, f` -- no class, the handler the finally itself -- is the region of a **finally
  alone**: no class accepts the exception, so the VM runs the finally block, whose
  `finally_end` throws the exception again towards the enclosing regions (18.3, step 3).
  It is how a compiled `try … finally` without a `catch` guards its block and its handlers;
  the table holds the class `0xFFFFFFFF`, which no type has.
- The region covers the instructions from `try` to its `try_end`. Regions nest; every
  region a function opens must be closed in it (`KQA-E212`: "`f` ends inside a `try`
  without its `try_end`").
- Several handlers for one region, as a `try` with several `catch` compiles, are written on
  one line, separated by `|`: `try on_neg, Negative | on_big, Big`. Each handler is a `TRY`
  word and an entry of the table, with the same region; one `try_end` closes them. The VM
  tries them in order (18.3). Two `try` lines in a row are two regions, the second inside
  the first, each with its own `try_end`.
- The regions form the function's try table: the VM finds the handler from the table,
  without any run-time bookkeeping. `try` and `try_end` mark the region for the debugger
  and the disassembler.

## 18.3 How an exception is handled

When an instruction at a word `p` throws:

1. the VM takes the innermost region that contains `p` (the handlers of one `try … | …`
   line in their order);
2. if the region's class is absent, or the exception's class is or derives from it, the
   program continues at the handler; `exc` gives the exception;
3. otherwise, if the region has a finally block, the VM runs it; its `finally_end` throws
   the exception again, towards the enclosing regions;
4. otherwise the search goes on with the enclosing region, then in the caller, at the call
   instruction;
5. when no function accepts it, the program ends: `kqvm` prints `kqvm: <program>: uncaught
   <Class>: <message>` on the standard error and exits with 1.

The handler runs in the function that holds the region, with that function's frame.
Nothing runs a finally block on the normal path or after a handler: the code jumps to it.
A finally block starts with its label followed by `finally` (`KQA-E212` when anything
else follows the label) and ends with `finally_end`; when no exception is pending,
`finally_end` simply continues with the next instruction.

```kqa
        try   handler, cleanup
        ...
        try_end
        jmp   cleanup               ; the normal path runs the finally block
    handler:
        ...
        jmp   cleanup               ; so does the handler
    cleanup:
        finally
        ...
        finally_end
        ret
```

## 18.4 Exception classes

Any object can be thrown, but the standard classes of the base library derive from
`koloq_exception`:

| Field of `koloq_exception` | Offset | Type |
|---|---|---|
| `type` | 8 | `uint32` |
| `message` | 12 | `string` |
| `cause` | 20 | `ptr<koloq_exception>` |
| `error_code` | 28 | `uint32` |
| `stack_trace` | 32 | an array |

Its methods include `what` (the message), `code`, `root_cause` and `to_string`, called
directly: `.extern koloq_exception@what fn` then `callk d, koloq_exception@what, 1`. A
class of the program that extends the external `koloq_exception` names the inherited
fields, which the linker places ([15.2](15-objects-and-fields.md)): `mov [e.message], r4`,
`mov (string) r5, [e.message]`.

The VM throws these classes of the base library:

| Class | Thrown by |
|---|---|
| `koloq_division_by_zero_exception` | a signed integer or float `div`, `mod`, `floordiv` by zero |
| `koloq_index_out_of_bounds_exception` | an index or a range outside an array or a string; a negative shift count |
| `koloq_null_pointer_exception` | a null array, object or function reference |
| `koloq_type_cast_exception` | a `cast` to a class the object is not of |
| `koloq_key_not_found_exception` | a missing map key |
| `koloq_moved_value_exception` | a value used after it was moved |
| `koloq_actor_exception` | a failure in an actor call |

They are `.export required` in the base library, so a program linked with `--libs base`
always has them.

## 18.5 An example

```kqa
; exceptions.kqa: a typed handler with a finally block, a VM exception
.export main
.extern native io_println fn
.extern koloq_exception type
.extern koloq_exception@what fn
.extern koloq_division_by_zero_exception type

.type
    Oops : class extends koloq_exception { }

.text
    .fn say(s : string)
    .text
        mov   r2, s
        calln r1, io_println, 1
        ret
    .end

    .fn guarded(fail : bool)
    .text
        try   handler, cleanup, Oops
        jz    fail, ok
        newobj r2, Oops
        mov   [r2.message], "it failed"
        throw r2
    ok:
        mov   r4, "body done"
        callk r3, say, 1
        try_end
        jmp   cleanup
    handler:
        exc   r5
        mov   (Oops) r7, r5
        callk r6, koloq_exception@what, 1
        mov   r9, (string) r6
        callk r8, say, 1
        jmp   cleanup
    cleanup:
        finally
        mov   r4, "cleanup"
        callk r3, say, 1
        finally_end
        ret
    .end

    .fn divide(a : int32, b : int32) -> int32
    .text
        div   r3, a, b
        ret   r3
    .end

    .fn main()
    .text
        mov   r1, false
        callk r0, guarded, 1
        mov   r1, true
        callk r0, guarded, 1
        try   caught
        mov   r2, 7
        mov   r3, 0
        callk r1, divide, 2
        try_end
        jmp   done
    caught:
        exc   (ptr) r4
        istype r4, koloq_division_by_zero_exception
        jz    r4, done
        mov   r6, "division by zero caught"
        callk r5, say, 1
    done:
        mov   (int64) r7, 0
        halt  r7
    .end
```

```text
body done
cleanup
it failed
cleanup
division by zero caught
```
