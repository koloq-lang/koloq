# Lesson 25: Capstone Project: KoloqCalc

Time to put the whole tutorial to work. You will build **KoloqCalc**, a calculator for
expressions in reverse Polish notation (RPN), where the operator follows its operands:
`3 4 +` is 7, and `5 1 2 + 4 * + 3 -` is 5 + (1 + 2) × 4 − 3 = 14. The project is three
files, one of them a static library; it uses a class, an array, strings, loops, function
calls across files, exceptions of its own and of the VM, and an actor.

## What you will learn

- How the pieces of the previous lessons fit together in a program of a few hundred lines.
- How to split a program into units: what each one exports and declares `.extern`.
- How to turn errors into exceptions in one place and report them in another.

## The idea

An RPN evaluator reads the expression from left to right with a stack:

```
 "5 1 2 + 4 * + 3 -"

 token   5    1      2        +      4        *       +      3       -
 stack  [5]  [5 1]  [5 1 2]  [5 3]  [5 3 4]  [5 12]  [17]   [17 3]  [14]
```

A number is pushed; an operator pops two values `b` (the top) and `a`, and pushes
`a op b`. At the end exactly one value must remain. Four things can go wrong, and each
becomes an exception:

| Input | Problem | Raised by |
|---|---|---|
| `1 +` | an operator finds fewer than two values | `Stack@pop`: `CalcError("stack underflow")` |
| `4 0 /` | division by zero | the VM itself: `koloq_division_by_zero_exception` |
| `2 x *` | a character that is neither a digit, a space nor an operator | `eval`: `CalcError("unknown token: x")` |
| `1 2` | more than one value left at the end | `eval`: `CalcError("malformed expression")` |

The program is organized in three units:

```
 stack.kqa ──kqa, kql --library──► stack.kqs    the Stack class, CalcError, fail()
 calc.kqa  ──kqa─────────────────► calc.kqo     eval(expr) -> int64
 main.kqa  ──kqa─────────────────► main.kqo     run(expr), the Calculator actor, main
                                │
         kql main.kqo calc.kqo --libs stack ──► koloqcalc.kqx
```

## Step 1: the stack and the error class (`stack.kqa`)

```kqa
; stack.kqa -- KoloqCalc's stack of int64, and its error class
.export Stack
.export CalcError
.export fail
.extern koloq_exception type

.type
    Ints : array<int64, 0>
    Stack : class {
        private items : Ints,
        public @init : fn(ptr),
        public @push : fn(ptr, int64),
        public @pop : fn(ptr) -> int64,
        public @size : fn(ptr) -> int64
    }
    CalcError : class extends koloq_exception { }

.text
    ; throws a CalcError carrying the message msg
    .fn fail(msg : string)
    .local
        e : CalcError
    .text
        newobj e, CalcError
        mov [e.message], msg                ; the message field koloq_exception gives
        throw e
    .end

    .fn Stack@init(self : Stack)
    .text
        mov (int64) r1, 0
        newarr r2, Ints, r1
        mov [self.items], r2
        ret
    .end

    .fn Stack@push(self : Stack, v : int64)
    .text
        mov r2, [self.items]
        push r2, v
        ret
    .end

    ; the top value, removed; a CalcError when the stack is empty
    .fn Stack@pop(self : Stack) -> int64
    .text
        mov r1, [self.items]
        len r2, r1
        jgt r2, 0, take
        mov r4, "stack underflow"
        callk r3, fail, 1
    take:
        pop r5, r1
        ret r5
    .end

    .fn Stack@size(self : Stack) -> int64
    .text
        mov r1, [self.items]
        len r2, r1
        ret r2
    .end
```

- **The class** `Stack` keeps its values in an array field (lesson 13). Its methods are
  plain functions named `Stack@method` (lesson 15); `push` and `pop` work on the array the
  field holds: `mov r2, [self.items]` gives the same array, not a copy, so `push r2, v`
  grows the stack.
- **Exporting a class exports its methods.** `.export Stack` makes `Stack@init`,
  `Stack@push`, `Stack@pop` and `Stack@size` visible to the other units; exporting them a
  second time by name would make the linker report duplicate symbols.
- **`CalcError`** extends the base library's `koloq_exception` (lesson 17). That class is
  an `.extern … type` here, without its layout, so its `message` field is reached by
  offset: byte 12, after the object's header word and the `type` field. `fail` creates the
  exception, sets the message and throws it: every error of KoloqCalc goes through it.
- **`Stack@pop`** checks the length before `pop`: an empty stack is a `CalcError`, not a
  crash. `callk r3, fail, 1` never returns, so the code after it is reached only by the jump.

## Step 2: the evaluator (`calc.kqa`)

```kqa
; calc.kqa -- KoloqCalc's evaluator: reads an expression in reverse Polish
; notation ("3 4 +") and returns its value
.export eval
.extern Stack type
.extern Stack@init fn
.extern Stack@push fn
.extern Stack@pop fn
.extern Stack@size fn
.extern fail fn

.text
    .fn eval(expr : string) -> int64
    .local
        st : Stack
        i : int64
        n : int64
        num : int64
        innum : bool
        a : int64
        b : int64
    .text
        newobj st, Stack
        mov r9, st
        callk r8, Stack@init, 1
        str_len n, expr
        mov i, 0
        mov num, 0
        mov innum, false
    next:
        jge i, n, finish
        str_get r10, expr, i                ; r10: the character, a wchar
        add i, i, 1
        jlt r10, 48, not_digit              ; below '0'
        jgt r10, 57, not_digit              ; above '9'
        mov r11, r10
        cast r11, int64
        sub r11, r11, 48                    ; the digit's value
        mul num, num, 10
        add num, num, r11
        mov innum, true
        jmp next
    not_digit:
        jz innum, no_number                 ; a number ends here: push it
        mov r13, st
        mov r14, num
        callk r12, Stack@push, 2
        mov num, 0
        mov innum, false
    no_number:
        jeq r10, 32, next                   ; ' '
        jeq r10, 43, operator               ; '+'
        jeq r10, 45, operator               ; '-'
        jeq r10, 42, operator               ; '*'
        jeq r10, 47, operator               ; '/'
        mov r15, r10
        cast r15, string
        mov r16, "unknown token: "
        str_cat r16, r16, r15
        mov r18, r16
        callk r17, fail, 1
    operator:
        mov r13, st
        callk r12, Stack@pop, 1
        mov b, (int64) r12
        mov r13, st
        callk r12, Stack@pop, 1
        mov a, (int64) r12
        jne r10, 43, not_add
        add a, a, b
        jmp push_result
    not_add:
        jne r10, 45, not_sub
        sub a, a, b
        jmp push_result
    not_sub:
        jne r10, 42, not_mul
        mul a, a, b
        jmp push_result
    not_mul:
        div a, a, b                         ; b = 0: the VM throws
    push_result:
        mov r13, st
        mov r14, a
        callk r12, Stack@push, 2
        jmp next
    finish:
        jz innum, check
        mov r13, st
        mov r14, num
        callk r12, Stack@push, 2
    check:
        mov r13, st
        callk r12, Stack@size, 1
        jeq (int64) r12, 1, done
        mov (string) r18, "malformed expression"
        callk r17, fail, 1
    done:
        mov r13, st
        callk r12, Stack@pop, 1
        ret (int64) r12
    .end
```

- The **loop** walks the string with `str_get` (lesson 07); `i` is an `int64`, like the
  length `str_len` gives. `str_get` gives a `wchar`, compared with character codes: 48 is
  `'0'`, 32 a space, 43 `'+'`, 45 `'-'`, 42 `'*'`, 47 `'/'`.
- A **number** is built digit by digit in `num` (`num = num × 10 + digit`); `innum` says
  whether one is in progress. It is pushed when a non-digit (or the end) arrives.
- An **operator** pops `b`, then `a`, computes, and pushes the result. `div` on two `int64`
  becomes `DIVL`, and the VM throws `koloq_division_by_zero_exception` when `b` is 0:
  KoloqCalc has no test of its own for it.
- The **calls** to the `Stack` methods all use the window at `r12`: `self` in `r13`, the
  value in `r14`. The functions are external, so their results are untyped and read with
  a modifier, `(int64) r12` (lesson 22).

## Step 3: reporting results and errors (`run`, in `main.kqa`)

`main.kqa` starts with its declarations and a small `say` helper:

```kqa
; main.kqa -- KoloqCalc: evaluates a list of expressions and reports
; each result or each error
.export main
.extern native io_println fn
.extern eval fn
.extern CalcError type
.extern koloq_exception@what fn
.extern koloq_division_by_zero_exception type
.extern koloq_actor type

.type
    Strs : array<string, 0>
    Calculator : actor class extends koloq_actor {
        private count : int32,
        public virtual @evaluate : fn(ptr, string),
        public virtual @count : fn(ptr) -> int32
    }

.text
    .fn say(s : string)
    .text
        mov r2, s
        calln r1, io_println, 1
        ret
    .end
```

`run` evaluates one expression inside a `try` region and sorts out what went wrong:

```kqa
    ; evaluates expr and prints "expr = value", or what went wrong
    .fn run(expr : string)
    .text
        try handler
        mov r2, expr
        callk r1, eval, 1
        cast (int64) r1, string
        mov r3, " = "
        str_cat r3, expr, r3
        str_cat r3, r3, r1
        mov r5, r3
        callk r4, say, 1
        try_end
        jmp out
    handler:
        exc r6                              ; the exception being handled
        mov r7, r6
        isfrom r7, CalcError
        jz r7, not_calc
        mov r9, r6
        callk r8, koloq_exception@what, 1   ; its message
        mov r3, ": error: "
        str_cat r3, expr, r3
        str_cat r3, r3, (string) r8
        mov r5, r3
        callk r4, say, 1
        jmp out
    not_calc:
        mov r10, r6
        istype r10, koloq_division_by_zero_exception
        jz r10, unknown
        mov r3, ": division by zero"
        str_cat r3, expr, r3
        mov r5, r3
        callk r4, say, 1
        jmp out
    unknown:
        throw r6                            ; not ours: let it go up
    out:
        ret
    .end
```

- **`try handler`** opens the region; `try_end` closes it on the normal path (lesson 17).
- In the handler, `exc r6` gives the exception. `isfrom` tests whether it **is or derives
  from** `CalcError`; `istype` tests the **exact** class of the VM's division error. Both
  work in place, so each test copies the exception to a slot of its own first.
- `koloq_exception@what` returns the message, called directly (`callk`) on the exception.
- Anything else is thrown again, for an enclosing handler to deal with.

## Step 4: an actor and `main`

The expressions are evaluated by an actor (lessons 19 and 20). `main` sends each one as a
message, then asks for the count of evaluated expressions and waits for the reply:

```kqa
    ; the actor's handlers: each message is evaluated in turn, and counted
    .fn Calculator@evaluate(self : Calculator, expr : string)
    .text
        mov r3, expr
        callk r2, run, 1
        mov r4, [self.count]
        add r4, r4, 1
        mov [self.count], r4
        ret
    .end

    .fn Calculator@count(self : Calculator) -> int32
    .text
        mov r1, [self.count]
        ret r1
    .end

    .fn main()
    .local
        exprs : Strs
        i : int64
        n : int64
        calc : Calculator
    .text
        mov (int64) r4, 0
        newarr exprs, Strs, r4
        mov r5, "3 4 +"
        push exprs, r5
        mov r5, "5 1 2 + 4 * + 3 -"
        push exprs, r5
        mov r5, "12 3 /"
        push exprs, r5
        mov r5, "1 +"
        push exprs, r5
        mov r5, "4 0 /"
        push exprs, r5
        mov r5, "2 x *"
        push exprs, r5
        mov r5, "1 2"
        push exprs, r5
        actor_spawn calc, Calculator, 0
        len n, exprs
        mov i, 0
    loop:
        jge i, n, sent
        mov r6, calc
        geti r7, exprs, i
        actor_call r6, Calculator.evaluate, 1    ; a message: no reply
        add i, i, 1
        jmp loop
    sent:
        mov r6, calc
        actor_call_wait r6, Calculator.count, 0  ; waits for the reply
        cast (int32) r6, string
        mov r8, " expressions evaluated"
        str_cat r8, r6, r8
        mov r10, r8
        callk r9, say, 1
        mov (int32) r11, 0
        halt r11
    .end
```

- `actor_call` is fire-and-forget: `main` does not wait for each evaluation. The actor
  handles its messages one at a time, in the order they were sent.
- `actor_call_wait` sends `count` behind the seven `evaluate` messages and waits for its
  reply, so when it returns, every expression has been evaluated and printed.
- A fresh actor's fields start at zero: `count` needs no initialization.

## Build and run

```bash
kqa -q -o stack.kqo stack.kqa
kql --library stack.kqo -o stack.kqs
kqa -q -o calc.kqo calc.kqa
kqa -q -o main.kqo main.kqa
kql main.kqo calc.kqo -o koloqcalc.kqx -l . --libs stack -l $KOLOQ_STD_LIB --libs base --libs actor
kqvm koloqcalc.kqx; echo rc=$?
```

```text
3 4 + = 7
5 1 2 + 4 * + 3 - = 14
12 3 / = 4
1 +: error: stack underflow
4 0 /: division by zero
2 x *: error: unknown token: x
1 2: error: malformed expression
7 expressions evaluated
rc=0
```

Every error is caught where it should be, and the program ends normally.

## Look inside with `kqdis`

The beginning of `eval`, as assembled (`kqdis calc.kqo -o calc.kqa`):

```kqa
    .fn eval(expr : string) -> int64
    .local
        st : Stack
        i : int64
        n : int64
        num : int64
        innum : bool
        a : int64
        b : int64
    .frame 19
    .text
        newobj st, Stack                             ; 0: NEWOBJ
        mov r9, st                                   ; 1: MOVE
        callk r8, Stack@init, 0                      ; 2: CALLK
        str_len n, expr                              ; 3: SLEN
        mov i, 0                                     ; 4: LOADK
        mov num, 0                                   ; 5: LOADK
        mov innum, false                             ; 6: LOADK
    L7:
        jle n, i, L56                                ; 7: JLEI
        str_get (wchar) r10, expr, i                 ; 8: SGET
        add i, i, 1                                  ; 9: ADDLK
        jlt r10, 48, L19                             ; 10: JLTIK
        jgt r10, 57, L19                             ; 11: JGTIK
        mov r11, r10                                 ; 12: MOVE
        cast r11, int64                              ; 13: CAST
        sub r11, r11, 48                             ; 14: SUBLK
        mul num, num, 10                             ; 15: MULLK
        add num, num, r11                            ; 16: ADDL
        mov innum, true                              ; 17: LOADK
        jmp L7                                       ; 18: JMP
```

A few things the previous lessons predicted:

- `jge i, n, finish` became `jle n, i, L56`: the assembler swaps the operands of a
  greater-than between two slots.
- `mov i, 0` is a `LOADK`, not a `LOADI`: `i` is an `int64`.
- `add i, i, 1` is `ADDLK` (64-bit, small constant) and `add num, num, r11` is `ADDL`.
- `callk r8, Stack@init, 0`: the instruction holds only the result slot and the function
  (the arguments are simply the slots after `r8`). The count you write lets the assembler
  check those slots; it is not stored, and `kqdis` shows `0` for a function of another unit,
  whose parameters it does not know.
- Labels become `L<word>`.

## Exercises

1. Add the operator `%` (character 37), the remainder, and evaluate `17 5 %`.
2. Add the operator `d` (character 100), which duplicates the top of the stack, and
   evaluate `5 d *`.

<details>
<summary>Solutions</summary>

Both go into `calc.kqa`. Add two cases to the dispatch:

```kqa
        jeq r10, 47, operator               ; '/'
        jeq r10, 37, operator               ; '%'
        jeq r10, 100, duplicate             ; 'd'
```

Give `/` a test of its own, so that `%` falls through to `mod`:

```kqa
    not_mul:
        jne r10, 47, not_div
        div a, a, b                         ; b = 0: the VM throws
        jmp push_result
    not_div:
        mod a, a, b
    push_result:
```

And add the `duplicate` case before `finish:`:

```kqa
    duplicate:
        mov r13, st
        callk r12, Stack@pop, 1
        mov a, (int64) r12
        mov r13, st
        mov r14, a
        callk r12, Stack@push, 2
        mov r13, st
        mov r14, a
        callk r12, Stack@push, 2
        jmp next
```

With `"17 5 %"` and `"5 d *"` pushed after `"1 2"` in `main`, the run ends with:

```text
1 2: error: malformed expression
17 5 % = 2
5 d * = 25
9 expressions evaluated
```

</details>

## Pitfalls

- **A slot reused with another type.** In `run`, the exception is copied to `r7` for
  `isfrom` and to `r10` for `istype`: both tests leave a `bool` in place, and a slot keeps
  the type of its first write.
- **Calling another unit's method without declaring it.** `calc.kqa` declares each
  `Stack` method it calls (`.extern Stack@pop fn`); without that line `kqa` stops with
  ``KQA-E204: `Stack@pop` is neither a function of this file nor an `.extern` one``.
- **Forgetting `try_end` on the normal path.** The region must be closed before jumping
  over the handler.

## Where to go from here

You now know the whole language of the Koloq VM: functions and their frames, slots and
their types, the typed opcodes the assembler picks, objects, arrays, exceptions, actors,
natives, dynamic libraries and C calls. For reference:

- [`doc/asm/guide/`](../guide/README.md): the KQA guide, its grammar in [appendix C](../guide/appendix-c-grammar.md).
- [`doc/format/opcodes.md`](../../format/opcodes.md): every opcode, its operands and
  what it does; [`doc/format/kqx.md`](../../format/kqx.md) (its part 6) gives the
  instruction forms, and `kqo.md`, `kqs.md`, `kqd.md`, `rtti.md` beside it describe the
  binary files.
- [`doc/lang/guide/`](../../lang/guide/): Koloq. Compile a few lines with
  `kqc` and read them back with `kqdis`: it is the quickest way to see how any construct is
  written in KQA.

Back to the [table of contents](README.md).
