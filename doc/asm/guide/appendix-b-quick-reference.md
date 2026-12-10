# Appendix B — Quick Reference

## Directives

| Directive | Meaning |
|---|---|
| `.export name`, `.export required name`, `.export name = 0x…` | exports a function, a global or a type; `= 0x…` writes its offer's fingerprint, or offers a constant (25.6) |
| `.extern [native] name fn \| data \| type \| label` | declares an external symbol |
| `.type` | type declarations |
| `.data` / `.bss` | globals with / without an initial value |
| `.text` | functions |
| `.fn name(p : T, …) [-> T]` | a function |
| `.local` | the locals of a function or a block |
| `.frame N` | a frame larger than computed |
| `.block name` | a scope with its own locals |
| `.end` | closes `.fn` and `.block` |

## Operands

| Form | Meaning |
|---|---|
| `name` | a parameter or a local |
| `r0` … `r255` | a slot by its index |
| `42`, `0x2A`, `7u`, `2.5`, `'A'`, `"text"`, `true`, `false`, `null` | immediates |
| `(T) s` | the slot `s` typed `T` from here on |
| `[p.x]` | the field `x` of `p` |
| `(T) [p + d]` | the bytes at offset `d` of `p`, as a `T` |
| `[g]` | the global `g` |
| `f`, `Class@method` | a function |
| `Class.method` | a method, for `callm`, `callb` and actor calls |
| `label` | a jump target |

## Instructions

| Group | Instructions |
|---|---|
| moves | `mov d, s` · `lea d, s` · `lea d, [g]` · `exc d` · `narrow d, s, T` · `nop` |
| arithmetic | `add` `sub` `mul` `div` `mod` `floordiv` `divu` `modu` `d, a, b` · `neg d, s` |
| bits | `and` `or` `xor` `shl` `shr` `shru` `d, a, b` · `not d, s` |
| comparisons | `eq` `ne` `lt` `le` `gt` `ge` `ltu` `leu` `d, a, b` · `isnil d, s` |
| jumps | `jmp label` · `jz` `jnz` `jnil` `jnnil` `s, label` · `jeq` `jne` `jlt` `jle` `jgt` `jge` `jltu` `jleu` `a, b, label` |
| calls | `callk d, f, n` · `calln d, native, n` · `callr d, s, n` · `callm d, C.m, n` · `callb d, C.m, n` · `ret [s]` · `halt s` |
| objects | `newobj d, T` · `clone d, s` · `memcpy d, s, n` · `cast s, T` · `istype s, T` · `isfrom s, T` · `isa d, s, t` |
| arrays | `newarr d, T, n` · `len d, a` · `cap d, a` · `geti d, a, i` · `seti a, i, v` · `push a, v` · `pop d, a` · `insert a, i, v` · `remove a, i` · `aclone d, s` · `acopy d, s` · `getrange d, a, from, to` · `setrange a, from, to, s` · `itemaddr d, a, i` |
| maps | `map_put m, k, v` · `map_get d, m, k [, T]` · `map_has d, m, k` |
| strings | `str_len d, s` · `str_mem d, s` · `str_cat d, a, b` · `str_cmp d, a, b` · `str_get d, s, i` · `str_slice d, s, from, to` · `newstr d, n` · `str_copy d, s` · `str_set s, i, c` |
| actors | `actor_spawn d, T, n` · `actor_spawn_pool d, T, n` · `actor_call a, C.m, n` · `actor_call_wait a, C.m, n` · `actor_call_async a, C.m, n` · `future_wait d, f` · `future_wait_within d, f, ms` · `actor_call_wait_within a, C.m, n` · `actor_spawn_with d, T, n` · `actor_self d` · `actor_sender d` · `actor_schedule_timer name, every, first` · `actor_schedule_once name, delay` · `actor_cancel_timer name` · `actor_cancel_all_timers` · `actor_has_timer d, name` · `stream_next f, s` · `stream_next_within f, s, ms` · `stream_yield v` |
| signals | `actor_emit a, I.s, n` · `actor_subscribe a, I.s` · `actor_subscribe_from a, I.s` · `actor_unsubscribe a, I.s` · `.fn C@m(…) handles I.s` |
| exceptions | `try h [, f] [, C] { \| h [, f] [, C] }` · `try_end` · `finally` · `finally_end` · `throw s` · `rethrow` |
| system | `syscall d, a, b` · `syscall d, k, b` |

## Rules to remember

- Every instruction is inside a `.fn`; labels are local to their function.
- Parameters take slots from 0, locals follow, temporaries are any other slot.
- A temporary's type is set by its first write in text order; `(T)` retypes it.
- A call at `d` takes its arguments in `d+1 …` and overwrites every slot above `d`.
- Operands of arithmetic and comparisons are of one class: convert with `cast`.
- Results of natives, external functions, `callr` and `callm` are untyped: read them with `(T)`.
- The length of `newarr` is not in slot 0.
- A fused jump reaches 127 words forward and 128 back.

## Build and run

```bash
kqa -q -o prog.kqo prog.kqa
kql prog.kqo -o prog.kqx -l $KOLOQ_STD_LIB --libs base --libs actor
kqvm prog.kqx
kqdis prog.kqx -o prog.kqa
```
