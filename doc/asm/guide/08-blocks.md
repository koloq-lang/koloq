# 8. Blocks

A block is a scope inside a function, with its own locals. It has no run-time effect: it
only tells the assembler where its locals live, so that the slots of a block are free again
after it.

## 8.1 Syntax

```
block := ".block" name
         [ ".local" { name ":" type } ]
         ".text"
         { label | instruction | block }
         ".end"
```

Blocks nest. A block's name is only a name: nothing refers to it.

## 8.2 Locals and slots

A block's locals take the slots that follow those of the enclosing scopes. When the block
ends, its locals go out of scope and their slots are free: the next block reuses them.

```kqa
    .fn main()
    .local
        total : int64               ; slot 0
    .text
        .block first
        .local
            i : int64               ; slot 1
        .text
            ...
        .end
        .block second
        .local
            j : int32               ; slot 1 again
            k : int64               ; slot 2
        .text
            ...
        .end
    .end
```

The frame of `main` is sized for the largest set of slots in use at once. Temporaries
`r<k>` are function-wide: an `r<k>` that names a slot of a live block local is an error
(`KQA-E220`), and a temporary used after a block may take one of its slots.

A local may say its slot: `name : type at r<k>`. It then takes slots `r<k>` onward instead
of the next free one, and a local declared after it without `at` follows the highest slot in
use. The slot must not overlap a parameter or a live local (`KQA-E220`). This is how a
listing of `kqdis` keeps the compiler's layout: the compiler places a loop's hidden locals
after a temporary still in use (the value the loop goes over), and `kqdis` writes `at` only
when the slot differs from the one the assembler would pick.

```kqa
        callk r3, parts, 0           ; the array, in a temporary
        .block loop
        .local
            items : array<string> at r4    ; r3 still holds the array: the next slot is 4
            n : int64                      ; slot 5, after the highest one
        .text
        mov items, r3
            ...
        .end
```

Each local carries its live range in the function's table, the range of words of its block:
the debugger shows a block local only while the program runs inside its block.

## 8.3 Labels and jumps

A label is unique within its function, blocks included. A jump may enter or leave a block:
since a block has no run-time effect, nothing runs at its edges.

## 8.4 An example

```kqa
; blocks.kqa: two blocks sharing a slot
.export main
.extern native io_println fn
.extern native convert_to_radix fn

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

    .fn main()
    .local
        total : int64
    .text
        mov   total, 0
        .block first
        .local
            i : int64
        .text
            mov   i, 1
        again:
            add   total, total, i
            add   i, i, 1
            jle   i, 4, again
        .end
        .block second
        .local
            j : int32
            k : int64
        .text
            mov   j, 100
            mov   k, 1000
            add   total, total, k
        .end
        mov   r2, total
        callk r1, show, 1
        mov   (int64) r3, 0
        halt  r3
    .end
```

```text
1010
```

`i` and `j` share slot 1; `main`'s frame has 4 slots. In a `kqdis` listing a function's
`.local` lists the locals of its blocks with its own; a listing of a function whose blocks
share slots must be edited back into blocks before it assembles again.
