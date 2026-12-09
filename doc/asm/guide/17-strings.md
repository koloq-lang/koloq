# 17. Strings

A string is a heap object holding UTF-8 bytes; a `string` slot holds a reference to it. A
string literal is a constant of the program's pool. Strings compare by content
([12.2](12-comparison-operations.md#122-typed-operations)).

## 17.1 The instructions

| Instruction | Effect | Operation |
|---|---|---|
| `str_len d, s` | the number of code points of `s` (`int64`); `len d, s` gives the same | `SLEN` |
| `str_mem d, s` | the number of bytes of `s` (`int64`) | `SMEM` |
| `str_cat d, a, b` | a new string, `a` followed by `b` | `SCAT` |
| `str_cmp d, a, b` | −1, 0 or 1 (`int32`), comparing code points | `SCMP` |
| `str_get d, s, i` | the code point at index `i` (a `wchar`); a negative `i` counts from the end | `SGET` |
| `str_slice d, s, from, to` | a new string with the code points `from` … `to - 1` | `SSLICE` + an extension word |
| `newstr d, n` | a new, empty string buffer of `n` bytes | `NEWSTR` |
| `str_copy d, s` | copies the bytes of `s` into the buffer `d` | `SCOPY` |
| `str_set s, i, c` | sets byte `i` of the buffer `s` to `c`, growing its length to `i + 1` if needed | `SSET` |

Every operand is a slot. Indexes count code points, except for `str_set`, which writes
bytes.

- `str_get` and `str_slice` outside the string throw `koloq_index_out_of_bounds_exception`.
- A string buffer made by `newstr` is a string like any other; `str_copy` of more bytes
  than its capacity, or `str_set` beyond it, is a fault.

The base library (`--libs base`) adds functions on strings, called with `callk` after an
`.extern … fn`: `__koloq_string_len`, `__koloq_string_reverse`, `__koloq_string_trim`,
`__koloq_string_ltrim`, `__koloq_string_rtrim`, `__koloq_string_find`,
`__koloq_string_count`, `__koloq_string_uppercase`, `__koloq_string_lowercase`.

## 17.2 An example

```kqa
; strings.kqa: code points and bytes
.export main
.extern native io_println fn
.extern native convert_to_radix fn
.extern __koloq_string_uppercase fn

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

    .fn say(s : string)
    .text
        mov   r2, s
        calln r1, io_println, 1
        ret
    .end

    .fn main()
    .local
        s : string
        t : string
        c : wchar
    .text
        mov   s, "héllo"
        mov   t, " world"
        str_cat s, s, t
        mov   r31, s
        callk r30, say, 1                   ; héllo world
        str_len r21, s
        callk r20, show, 1                  ; 11 code points
        str_mem r21, s
        callk r20, show, 1                  ; 12 bytes: é takes two
        mov   (int64) r10, 1
        mov   (int64) r11, 4
        str_slice t, s, r10, r11
        mov   r31, t
        callk r30, say, 1                   ; éll
        mov   (int64) r12, -1
        str_get c, s, r12
        mov   (int64) r21, (wchar) c
        callk r20, show, 1                  ; 100, the code point of d
        mov   r31, "koloq"
        callk r30, __koloq_string_uppercase, 1
        mov   (string) r31, (string) r30
        callk r30, say, 1
        mov   (int64) r22, 0
        halt  r22
    .end
```

```text
héllo world
11
12
éll
100
KOLOQ
```
