# 6. Functions

All code lives in functions. The `.text` section holds a sequence of `.fn` … `.end`
definitions and nothing else (`KQA-E112`).

## 6.1 Syntax

```
function := ".fn" name [ "@" method ] "(" [ param { "," param } ] ")" [ "->" type ]
            [ "handles" Type.signal { "," Type.signal } ]   ; a method that receives signals (19.6)
            [ ".local" { local } ]
            [ ".frame" N ]
            ".text"
            { label | instruction | block }
            ".end"
param    := name ":" type
local    := name ":" type          ; one per line
```

```kqa
    .fn clamp(v : int32, lo : int32, hi : int32) -> int32
    .text
        jge   v, lo, above
        ret   lo
    above:
        jle   v, hi, inside
        ret   hi
    inside:
        ret   v
    .end
```

- The **parameters** are the function's first slots, in order
  ([3.3](03-frames-and-slots.md#33-the-layout-of-a-frame)).
- `-> type` declares the result. Without it the function returns nothing.
- `.local` declares the locals, one `name : type` per line. A parameter and a local of the
  same function cannot share a name (`KQA-E205`).
- `.frame N` declares a larger frame than the one computed
  ([3.4](03-frames-and-slots.md#34-the-frame-size)).
- `.text` starts the body (`KQA-E110` when it is missing); `.end` closes the function
  (`KQA-E102` when it is missing).

A function's name is unique among the functions, globals and types of the unit
(`KQA-E205`). `Class@method` names the implementation of a method of `Class`
([5.12](05-user-defined-types.md#512-classes)).

## 6.2 Returning

| Instruction | Use |
|---|---|
| `ret s` | returns the value of slot `s`; the function must declare a result (`KQA-E217`) |
| `ret` | returns nothing; the function must declare no result (`KQA-E217`) |

The value lands in the caller's destination slot. A composite result (a struct or a tuple)
returns its tag slot and its payload slots: the caller receives them in `d`, `d+1`, …

The assembler does not check that every path of a function ends with a `ret`: a path that
runs past the function's last instruction is an error of the program.

## 6.3 The entry function

The executable starts with the function `main` (or the one `kql -e` names), which must be
exported. It takes no parameters. The program ends:

- when an instruction `halt s` runs, anywhere: the exit code is the value of `s`;
- when the entry function returns: with `ret s`, the exit code is the integer in `s`; with
  `ret`, it is 0;
- with an exception nothing catches: `kqvm` prints it on the standard error and exits
  with 1 ([Chapter 18](18-exception-handling.md)).

```kqa
    .fn main() -> int32
    .text
        mov   r0, 7
        ret   r0                    ; kqvm exits with 7
    .end
```

## 6.4 Recursion

A call places its arguments after its destination ([Chapter 14](14-calls.md)); each call
gets a fresh frame, so recursion needs nothing special.

```kqa
; fib.kqa: recursion
.export main
.extern native io_println fn
.extern native convert_to_radix fn

.text
    .fn fib(n : int64) -> int64
    .text
        jgt   n, 1, rec
        ret   n
    rec:
        sub   r2, n, 1
        callk r1, fib, 1            ; r1 = fib(n - 1)
        sub   r4, n, 2
        callk r3, fib, 1            ; r3 = fib(n - 2); r1 is below r3: it survives
        add   r1, r1, r3
        ret   r1
    .end

    .fn show(n : int64)
    .text
        mov   r2, n
        mov   r3, 10
        calln r1, convert_to_radix, 2
        mov   r5, (string) r1
        calln r4, io_println, 1
        ret
    .end

    .fn main()
    .text
        mov   (int64) r1, 20
        callk r0, fib, 1
        mov   r3, r0
        callk r2, show, 1
        mov   (int64) r4, 0
        halt  r4
    .end
```

```text
6765
```

## 6.5 A composite result

```kqa
; bump.kqa: a struct passed and returned by value
.export main
.extern native io_println fn
.extern native convert_to_radix fn

.type
    Vec : struct { x : int32, y : int32, z : int32 }

.text
    .fn show(n : int64)
    .text
        mov   r2, n
        mov   r3, 10
        calln r1, convert_to_radix, 2
        mov   r5, (string) r1
        calln r4, io_println, 1
        ret
    .end

    .fn bump(v : Vec, d : int32) -> Vec     ; v: slots 0-1, d: slot 2
    .local
        r : Vec                             ; slots 3-4
    .text
        mov   r5, [v.x]
        add   r5, r5, d
        mov   [r.x], r5
        mov   r6, [v.y]
        mov   [r.y], r6
        mov   r7, [v.z]
        sub   r7, r7, d
        mov   [r.z], r7
        ret   r                             ; the tag slot and the payload slot
    .end

    .fn main()
    .local
        p : Vec
        q : Vec
    .text
        mov   [p.x], 1
        mov   [p.y], 2
        mov   [p.z], 3
        mov   r6, p                         ; the call at r5: v in r6-r7, d in r8
        mov   r8, 10
        callk r5, bump, 2                   ; the result in r5-r6
        mov   q, r5
        mov   r11, [q.x]
        mov   (int64) r21, (int32) r11
        callk r20, show, 1
        mov   r11, [q.z]
        mov   (int64) r21, (int32) r11
        callk r20, show, 1
        mov   (int64) r22, 0
        halt  r22
    .end
```

```text
11
-7
```
