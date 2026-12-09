# Lesson 07: Loops and Strings

A jump can go backward as well as forward, and a backward jump is a loop. In this lesson
you write the three classic loop shapes, then use them to walk over strings: counting
characters, cutting words out of a text, reversing it, and filling a string buffer.

## What you will learn

- The loop shapes: while (test at the top), for (a counter), do-while (test at the
  bottom).
- The string instructions: `str_len`, `str_get`, `str_slice`, `str_cat`, `str_cmp`.
- String buffers: `newstr`, `str_set`, `str_copy`.
- Characters (`char`) and code points.

## The idea

A loop is a label, a body, and a jump back to the label. Where the exit test sits gives
the shape:

```
 while / for                         do-while
 ─────────────                       ─────────
 top:                                top:
     jge k, len, end   ; test            ...body...
     ...body...                          add k, k, 1
     add k, k, 1                         jlt k, len, top   ; test
     jmp top                         ; falls through when done
 end:
```

- **while** tests first, so the body may run zero times. The exit jump uses the
  *inverted* condition: "loop while `k < len`" becomes "leave when `k >= len`".
- **for** is a while with a counter: initialise, test, body, step, jump back.
- **do-while** runs the body once before testing, and needs one jump per turn instead of
  two.

**Strings** in KQA are values of type `string`: immutable texts, measured and indexed in
**code points** (Unicode characters), not bytes. `"héllo"` has length 5, and its
character 1 is `é`. Indexes start at 0 and are `int64` values (an `int32` slot is
accepted as an index too). An index out of range throws `OutOfBoundException`.

`str_get` reads one character. Stored into a `char` slot, it is a character: printed
after `cast … string`, `é` shows as `é`. Stored into a fresh temporary, it is the code
point as a number (the listing types it `wchar`): `'b'` read that way prints `98`.

A string you build character by character goes into a **buffer**: `newstr d, n` makes an
empty string with room for `n` code points, and `str_set` writes into it.

## Instructions of the day

| Form | Meaning |
|---|---|
| `str_len d, s` | `d` = the length of `s` in code points (an `int64`) |
| `str_get d, s, i` | `d` = the code point at index `i` (`i` is a slot) |
| `str_slice d, s, from, to` | `d` = the characters `from` (included) to `to` (excluded) |
| `str_cat d, a, b` | `d` = `a` followed by `b` |
| `str_cmp d, a, b` | `d` = -1, 0 or 1 as `a` sorts before, equal to, after `b` (an `int32`) |
| `newstr d, n` | `d` = an empty string buffer with room for `n` code points |
| `str_set s, i, c` | write the character `c` at index `i` of the buffer `s` |
| `str_copy d, s` | copy the characters of `s` into the buffer `d` |
| `str_mem d, s` | `d` = the size of `s` in bytes (UTF-8) |

## The program

`loops.kqa` sums 1 to 10 with a while loop, counts the vowels of a text with a for loop,
and reverses the text with a do-while loop:

```kqa
; loops.kqa -- three loop shapes, and a walk over a string
.export main
.extern native io_println fn

.text
    .fn main()
    .local
        i     : int32
        sum   : int32
        text  : string
        len   : int64
        k     : int64
        c     : char
        count : int32
        rev   : string
    .text
        ; 1. while (top-tested): sum = 1 + 2 + ... + 10
        mov i, 1
        mov sum, 0
    while_top:
        jgt i, 10, while_end          ; leave when the condition fails
        add sum, sum, i
        add i, i, 1
        jmp while_top
    while_end:
        mov r10, sum
        cast r10, string
        calln r9, io_println, 1       ; 55

        ; 2. for over a string: count the vowels
        mov text, "Assembly in a frame"
        str_len len, text             ; the length, in code points (an int64)
        mov count, 0
        mov k, 0
    for_top:
        jge k, len, for_end
        str_get c, text, k            ; the k-th character
        jeq c, 'a', vowel
        jeq c, 'e', vowel
        jeq c, 'i', vowel
        jeq c, 'o', vowel
        jeq c, 'u', vowel
        jmp next
    vowel:
        add count, count, 1
    next:
        add k, k, 1
        jmp for_top
    for_end:
        mov (int32) r10, count
        cast r10, string
        calln r9, io_println, 1       ; 5 (the capital A is not counted)

        ; 3. do-while (bottom-tested): build the string backwards
        mov rev, ""
        mov k, 0
    do_top:
        str_get c, text, k
        mov r11, c
        cast r11, string              ; the character as a one-letter string
        str_cat rev, r11, rev         ; prepend it
        add k, k, 1
        jlt k, len, do_top            ; loop while k < len
        mov (string) r10, rev
        calln r9, io_println, 1

        mov r12, 0
        halt r12
    .end
```

- The counter `k` and the length `len` are both `int64`, so `jge k, len` compares two
  slots of one type.
- `jeq c, 'a', vowel`: a `char` compares with a character literal.
- `str_cat rev, r11, rev` puts the new character *in front of* what was built so far.
  Strings are immutable: `str_cat` makes a new string, and `rev` names the new one.
- The do-while assumes the text is not empty: its body runs once before any test.

## Build and run

```bash
kqa -s -o loops.kqo loops.kqa && kql loops.kqo -o loops.kqx -L $KOLOQ_STD_LIB --libs base --libs actor && kqvm loops.kqx
```

```text
55
5
emarf a ni ylbmessA
```

## Look inside with `kqdis`

```kqa
    L2:
        jgt i, 10, L6                                ; 2: JGTIK
        add sum, sum, i                              ; 3: ADDI
        add i, i, 1                                  ; 4: ADDIK
        jmp L2                                       ; 5: JMP
    L6:
...
    L14:
        jle len, k, L30                              ; 14: JLEI
        str_get c, text, k                           ; 15: SGET
        mov r13, 'a'                                 ; 16: LOADK
        jeq c, r13, L27                              ; 17: JEQI
        mov r13, 'e'                                 ; 18: LOADK
        jeq c, r13, L27                              ; 19: JEQI
...
    L36:
        str_get c, text, k                           ; 36: SGET
        mov r11, c                                   ; 37: MOVE
        cast r11, string                             ; 38: CAST
        str_cat rev, r11, rev                        ; 39: SCAT
        add k, k, 1                                  ; 40: ADDLK
        jlt k, len, L36                              ; 41: JLTI
```

- The while loop costs two jumps per turn (`JGTIK` and `JMP`), the do-while one (`JLTI`).
- `jge k, len` became `jle len, k`: the operands swapped (lesson 06).
- A character literal is a `LOADK` into the scratch slot `r13`: the constant forms of the
  jumps take integers, not characters.

## Slices, comparisons and buffers

`words.kqa` cuts a text into words at its spaces, compares two of them, and fills a
buffer:

```kqa
; words.kqa -- slices, comparisons and a string buffer
.export main
.extern native io_println fn

.text
    .fn main()
    .local
        text  : string
        len   : int64
        start : int64
        k     : int64
        c     : char
        word  : string
        line  : string
    .text
        ; print each word of the text on its own line
        mov text, "alpha beta gamma"
        str_len len, text
        mov start, 0
        mov k, 0
    scan:
        jge k, len, last_word
        str_get c, text, k
        jne c, ' ', not_space
        str_slice word, text, start, k   ; text[start : k]
        mov r10, word
        calln r9, io_println, 1
        add start, k, 1                  ; the next word starts after the space
    not_space:
        add k, k, 1
        jmp scan
    last_word:
        str_slice word, text, start, len
        mov r10, word
        calln r9, io_println, 1

        ; str_cmp: -1, 0 or 1
        mov r11, "beta"
        str_cmp r12, word, r11           ; "gamma" against "beta"
        cast r12, string
        mov r10, r12
        calln r9, io_println, 1          ; 1: "gamma" comes after

        ; a buffer of 10 dashes, filled one code point at a time
        mov (int64) r13, 10
        newstr line, r13                 ; an empty buffer of capacity 10
        mov k, 0
    fill:
        jge k, 10, filled
        mov (char) r14, '-'
        str_set line, k, r14
        add k, k, 1
        jmp fill
    filled:
        mov r10, line
        calln r9, io_println, 1

        mov r15, 0
        halt r15
    .end
```

```bash
kqa -s -o words.kqo words.kqa && kql words.kqo -o words.kqx -L $KOLOQ_STD_LIB --libs base --libs actor && kqvm words.kqx
```

```text
alpha
beta
gamma
1
----------
```

`str_slice` takes four operands; the assembler encodes the fourth in an extra code word.
The last word has no space after it, so it is cut after the loop, up to `len`.

## Exercises

1. Compute 10! (the product 1 × 2 × … × 10) with a while loop in `int64`.
2. Count the letters `l` in `"hello world"`.
3. Build `"ababab"` by appending `"ab"` three times with a do-while loop.

<details>
<summary>Solutions</summary>

1.
```kqa
.export main
.extern native io_println fn
.text
    .fn main()
    .local
        i    : int64
        fact : int64
    .text
        mov i, 1
        mov fact, 1
    top:
        jgt i, 10, done
        mul fact, fact, i
        add i, i, 1
        jmp top
    done:
        mov (int64) r3, fact
        cast r3, string
        calln r2, io_println, 1
        mov r4, 0
        halt r4
    .end
```
```text
3628800
```

2.
```kqa
.export main
.extern native io_println fn
.text
    .fn main()
    .local
        s     : string
        len   : int64
        k     : int64
        c     : char
        count : int32
    .text
        mov s, "hello world"
        str_len len, s
        mov k, 0
        mov count, 0
    top:
        jge k, len, done
        str_get c, s, k
        jne c, 'l', next
        add count, count, 1
    next:
        add k, k, 1
        jmp top
    done:
        mov r6, count
        cast r6, string
        mov r8, r6
        calln r7, io_println, 1
        mov r9, 0
        halt r9
    .end
```
```text
3
```

3.
```kqa
.export main
.extern native io_println fn
.text
    .fn main()
    .local
        piece : string
        out   : string
        n     : int32
    .text
        mov piece, "ab"
        mov out, ""
        mov n, 3
    again:
        str_cat out, out, piece
        sub n, n, 1
        jgt n, 0, again              ; do ... while n > 0
        mov r4, out
        calln r3, io_println, 1
        mov r5, 0
        halt r5
    .end
```
```text
ababab
```

</details>

## Pitfalls

- **An index past the end** throws an exception, which stops the program when nothing
  catches it:

  ```text
  kqvm: oob.kqx: uncaught OutOfBoundException: index 5 out of bounds for length 3
  kqvm: fault at opcode 0xD4 in main at word 2 (oob.kqx)
  ```

- **A constant index**: `str_get c, s, 1` is refused (`KQA-E219: number 1 is not a
  slot`); load the index into a slot first.
- **Storing a length in an `int32` local**: `str_len` produces an `int64`
  (`KQA-E221: k is int32, written here as int64`). Declare lengths and indexes `int64`.
- **Bytes versus characters**: `str_len "héllo"` is 5 code points, while `str_mem` gives
  6 bytes. Index with code points.
- **An infinite loop**: forgetting the step (`add k, k, 1`) makes the loop run forever;
  stop it with Ctrl-C.

## Summary

- A loop is a label and a backward jump; the exit test sits at the top (while, for) or
  at the bottom (do-while).
- Strings are immutable and indexed by code points from 0; `str_len`, `str_get`,
  `str_slice`, `str_cat` and `str_cmp` read and combine them.
- `newstr`, `str_set` and `str_copy` fill a buffer.

Next, [lesson 08](08-functions-calls.md) splits programs into functions.
