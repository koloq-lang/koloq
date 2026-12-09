# 3. Frames and Slots

A running function owns a **frame**: a window of consecutive **slots** on the VM's stack.
The slots are the only working storage an instruction names directly: each function has as
many slots as it uses, up to 256.

## 3.1 A slot

A slot is 16 bytes:

```
 bytes 0..3   the tag: the type id of the value
 bytes 4..7   unused
 bytes 8..15  the value: a scalar, or a reference (the address of a heap object)
```

The tag travels with the value: `mov r2, r1` copies both. The garbage collector reads the
tags to find the references a frame holds, and the VM reads them where an instruction
depends on the value's run-time type (a virtual call, a type test).

## 3.2 Composites by value

A struct or a tuple held by value takes **one tag slot followed by `⌈width / 16⌉` payload
slots**. The tag slot carries the composite's type; the payload slots hold its bytes, laid
out as in the heap ([5.3](05-user-defined-types.md#53-structs)). A payload slot has no tag
of its own.

| Value | Width | Slots |
|---|---|---|
| `int64`, `string`, a reference | — | 1 |
| `Point : struct { x : int32, y : int32 }` | 8 bytes | 2 (tag + 1 payload) |
| `Vec : struct { x : int32, y : int32, z : int32 }` | 12 bytes | 2 |
| a struct of 20 bytes | 20 bytes | 3 (tag + 2 payload) |

A name or an `r<k>` that holds a composite names its tag slot; the payload slots that
follow belong to it.

## 3.3 The layout of a frame

The assembler numbers the slots of a function in this order:

1. the **parameters**, from slot 0, in the order of the `.fn` line (a method's `self` is
   parameter 0);
2. the **locals** of `.local`, in declaration order, after the parameters;
3. the locals of each `.block`, after those of the enclosing scopes
   ([Chapter 8](08-blocks.md));
4. the **temporaries**: any other slot, written `r<k>` with `k` its index.

```kqa
    .fn area(w : int32, h : int32) -> int32     ; w is slot 0, h is slot 1
    .local
        p : Point                                ; slots 2 (tag) and 3 (payload)
        s : int32                                ; slot 4
    .text
        mul  r5, w, h                            ; r5: the first free slot
        ret  r5
    .end
```

Writing `r<k>` for a slot that a parameter or a live local occupies is an error
(`KQA-E220`): name it instead.

## 3.4 The frame size

The **frame size** of a function is the highest slot it uses, plus one. The assembler
computes it from the parameters, the locals, every `r<k>` the body writes or reads, the
argument slots of its calls and the scratch slots it adds for immediates
([9.3](09-move-operations.md#93-immediates)). `kqdis` prints it as `.frame N` in each
function of a listing.

A function may declare a larger frame with `.frame N`, between `.local` and `.text`:

```kqa
    .fn main()
    .local
        total : int64
    .frame 20
    .text
        ...
    .end
```

`N` is 1 to 256 (`KQA-E209`), and not below the size the assembler computes
(`KQA-E209`: "`.frame 2`: the function touches 6 slots").

## 3.5 Calls and windows

A call names a **destination slot** `d` and an argument count `n`. The arguments are
placed beforehand in `d+1 … d+n`. The callee's frame starts at slot `d+1` of the caller's:
its parameters are exactly the arguments, already in place. The result comes back in `d`.

```
caller's frame:   … | d | d+1 | d+2 | … | d+frame_size(callee) |
                        └── callee's slot 0, 1, … ──────────────┘
```

When the callee starts, the VM clears its slots from the first one after its parameters
to the end of its frame. The slots of the caller above `d` therefore belong to the callee
for the duration of the call: **a value the caller needs after a call lives in a slot
below `d`**, typically a local. The return address and the caller's state are not in
slots; they live in the VM's call stack, outside the program's memory.

```kqa
        mov   total, 0                ; a local: below every call of this function
        mov   r11, x
        callk r10, show, 1            ; show's frame covers r11 and up
```

A composite argument takes its tag and payload slots: `dot(a : Vec, b : Vec)` called at
`r30` receives `a` in `r31`–`r32` and `b` in `r33`–`r34`.

## 3.6 An example

```kqa
; dot.kqa: two structs by value, passed to a function
.export main
.extern native io_println fn
.extern native convert_to_radix fn

.type
    Point : struct { x : int32, y : int32 }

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

    .fn dot(a : Point, b : Point) -> int32        ; a: slots 0-1, b: slots 2-3
    .text
        mov   r4, [a.x]
        mov   r5, [b.x]
        mul   r4, r4, r5
        mov   r5, [a.y]
        mov   r6, [b.y]
        mul   r5, r5, r6
        add   r4, r4, r5
        ret   r4
    .end

    .fn main()
    .local
        p : Point                                 ; slots 0-1
        q : Point                                 ; slots 2-3
        total : int64                             ; slot 4
    .text
        mov   [p.x], 1
        mov   [p.y], 2
        mov   [q.x], 3
        mov   [q.y], 4
        mov   r6, p                               ; the arguments of the call at r5
        mov   r8, q
        callk r5, dot, 2                          ; r5 = dot(p, q) = 1*3 + 2*4
        cast  r5, int64
        mov   total, r5
        mov   r11, total
        callk r10, show, 1
        mov   (int64) r12, 0
        halt  r12
    .end
```

```text
11
```

`dot` uses slots 0 to 6: its frame size is 7. `main` names slots 0 to 12, and the
assembler writes the constants stored into `p` and `q` through a scratch slot above them,
slot 13 ([9.3](09-move-operations.md#93-immediates)): its frame size is 14.

## 3.7 Limits

| Limit | Value |
|---|---|
| slots per frame | 256 (`r0` … `r255`) |
| constants per function (`K[]`) | 65 536 |
| fields named per function | no limit (above 255 the instruction takes an extension word) |
| types, actor methods and signals named by `newarr`, `actor_spawn`, an actor call, `actor_emit` or a subscription, per function | no limit (above 255 the instruction takes its wide form and an extension word) |
| a jump's reach | −128 to +127 words for a fused compare-and-jump, −32 767 to +32 768 words for `jmp`, `jz`, `jnz`, `jnil`, `jnnil` (counted from the next word) |
