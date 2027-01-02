# 14. Native catalogue

> **In short.** Catalogue of the native functions called by `calln`, module by
> module: identifier range, source file, table of functions, and what a developer
> must know before touching them (blocking, multiple allocations, external
> dependencies, real limits). The call mechanism itself is described in
> [chapter 13](13-natives.md). The identifiers are those of the toolchain's
> catalogue, `toolchain/kqtc/format/natives/natives.kq`.

| | |
|---|---|
| **Code** | `include/kqvm/native.h` (ranges), `src/native/*_natives.c` (identifiers and handlers), `src/core/runtime.c` (`kqvm_native_call`, actor natives, `root` natives outside the map ones, `kqvm_native_is_pure`), `include/kqvm/kqvm_config.h` (flags), `src/main.c` (`kqvm_modules_init` / `kqvm_modules_destroy`) |
| **Prerequisites** | [13 Natives and syscalls](13-natives.md) |

---

## 14.1 Reading this catalogue

- **Name**: the suffix of the constant `KQVM_NATIVE_ID_<NAME>` in the source file. For
  `regex` and `crypto`, whose `switch` spells the identifiers as literals, it is the
  name of the function in the `.kq` module (the `natives.kq` catalogue writes it in
  lowercase: `regex_compile`, `crypto_sha256`).
- **Blocking**: goes through `kqvm_cpu_blocking_start` ([13.6](13-natives.md#136-blocking-natives)).
- **Reactor**: may wait on its socket; goes through `kqvm_cpu_io_start`, the I/O reactor ([13.6](13-natives.md#socket-calls-the-io-reactor)).
- **Pure**: may be replayed after a collection or a compaction (`kqvm_native_is_pure`, [13.5](13-natives.md#135-writing-a-new-native)).
- **Soft failure** everywhere unless stated otherwise: invalid data gives a sentinel
  (`-1`, `""`, `false`, empty array) that the `.kq` module turns into an exception;
  only an argument of an impossible type faults.

### The identifier map

```
0x0001–0x0027  math            0x0B01–0x0B08  hash              0x1401–0x1408  compress
0x0201–0x021C  io, io.file     0x0C01–0x0C19  lang.rtti         0x1501–0x1511  lang.reflect
0x0402–0x0405  time            0x0D01–0x0D08  lang.gc           0x1600–0x1603  serialize
0x0410–0x041E  sys             0x0E01         net (resolve)     0x1701–0x170D  lang.ffi
0x0501–0x0507  actor           0x0E10–0x0E2A  net.socket        0x1801–0x1803  datetime/tz
   (except 0x0503: root)       0x0F01–0x0F63  crypto.*          0x1901–0x1907  term
0x0510–0x0519  root (map)      0x1001–0x1017  process           0x1A01–0x1A1B  net.tls
0x0520–0x0525  root (language) 0x1101–0x1104  signal            0x1B01–0x1B0E  unicode
0x0601–0x0608  convert         0x1201–0x1208  lang.dynlib
0x0701–0x0711  text            0x1301–0x1308  regex
0x0801–0x0802  random
0x0901–0x0907  os
0x0A01–0x0A1E  fs  (of which 0x0A13–0x0A16: fs.watch)
0x1D01–0x1D18  net.link
0x1F01–0x1F02  lang.vm
0x2001–0x200A  metrics, metrics.health
```

Holes in a range, refused by the module's `switch`: `math` `0x0010`, `io`
`0x0204`–`0x0205`, `reflect` `0x1503`, `ffi` `0x1707`, `net` `0x0E02`–`0x0E0F`, and in
`crypto` `0x0F24`–`0x0F2F`, `0x0F32`–`0x0F3F`, `0x0F59`–`0x0F5F`. `crypto` has three
dispatch ranges (`0x0F01`–`0x0F0D`, `0x0F20`–`0x0F46`, `0x0F50`–`0x0F63`); the
identifiers between two ranges (`0x0F0E`–`0x0F1F`, `0x0F47`–`0x0F4F`) are refused by
`kqvm_native_call` itself.

**Differences between the catalogue names and the C VM.** The identifiers agree; some
names do not:

| Point | `natives.kq` catalogue | C VM |
|---|---|---|
| Identifiers without a C handler | none is listed; no C range covers `0x03xx` or `0x0401` | a `calln` on them faults |
| Constant names | `io_format_str`, `sys_time`/`sys_sleep`/`sys_monotonic`/`sys_utc_offset` | `IO_FORMAT`, `TIME_SYS_TIME`/`TIME_SYS_SLEEP`/`TIME_SYS_MONOTONIC`/`TIME_SYS_UTC_OFFSET` |
| `regex`, `crypto` | named functions | identifiers as literals in the `switch` |

### Dependencies and flags

```mermaid
flowchart LR
    subgraph EXT ["External libraries"]
        Z[zlib]
        P["PCRE2 (8-bit)"]
        O["OpenSSL 3.x<br/>libcrypto, libssl"]
        B["BLAKE3<br/>third_party/blake3"]
        F["libffi + dlopen"]
    end
    subgraph SYS ["Data read at run time"]
        TZ["system zoneinfo<br/>/usr/share/zoneinfo…"]
        TZD["KOLOQ_STD_LIB/resources/datetime/tzdata.dat"]
        UN["KOLOQ_STD_LIB/unicode_names.dat"]
    end
    subgraph GEN ["Generated C tables"]
        U["unicode_data/<br/>tools/gen_unicode_tables.py"]
    end
    compress --> Z
    regex --> P
    crypto["crypto.*"] --> O
    crypto --> B
    tls["net.tls"] --> O
    tls --> net["net.socket"]
    ffi["lang.ffi"] --> F
    tz["datetime/tz"] --> TZ
    tz -->|"without system zoneinfo"| TZD
    unicode --> U
    unicode -->|"name, lookup"| UN
    unicode -->|"name decompression"| Z
    term --> U
```

Each module has its flag `KQVM_ENABLE_<M>` (`kqvm_config.h`, 1 by default). A target
without OpenSSL builds with `-DKQVM_ENABLE_CRYPTO=0` (which also removes `net.tls`),
without PCRE2 with `-DKQVM_ENABLE_REGEX=0`, without libffi with `-DKQVM_ENABLE_FFI=0`.
`net.tls` is compiled only if `KQVM_ENABLE_NET`, `KQVM_ENABLE_NET_TLS` and
`KQVM_ENABLE_CRYPTO` are all true. `KQVM_ENABLE_FS` requires `KQVM_ENABLE_IO` (`fs`
registers its files in the `io` table). `KQVM_ENABLE_UNICODE_NAMES=0` removes the
loading of character names without removing `unicode`. The `actor` and `root` natives
have no flag: the compiler emits them on its own (`m[k]`, `==`, `self.stop()`).

### Global state and handle tables

The modules that keep state between two calls protect it with a mutex (several actors
call them from different workers) and expose `kqvm_<m>_module_init` / `_destroy`,
called by `src/main.c` before the workers start and at exit: `random`, `hash` (its CRC
tables), `io`, `fs`, `fs.watch`, `process`, `unicode`, `term`, `regex`, `crypto`,
`compress`, `net`, `net.tls`, `ffi`; the VM adds the native mask and the `reflect` boxes. The Unicode names file, loaded on first use, is freed at exit by
`kqvm_uni_names_shutdown`.

Most of these states are **handle tables**: Koloq holds only an opaque integer, the C
side keeps the resource.

```
 Koloq side                    C side (global, under mutex)
 ┌──────────────┐              ┌───┬──────────────────────────┐
 │ handle: 3    │ ───────────► │ 1 │ resource (FILE*, fd…)    │
 └──────────────┘              │ 2 │ freed                    │
                               │ 3 │ resource                 │
                               └───┴──────────────────────────┘
   dense indices starting at 1, never reused:
   a stale handle never designates a newer resource
```

These tables are not traced by the GC: a handle the program forgets to close stays
open until the process ends.

---

## 14.2 `actor`: waiting on futures, stop, timer

Range `0x0501`–`0x0507` (except `0x0503`), direct `case`s of `kqvm_native_call` in
`src/core/runtime.c`. No `.kq` module declares `0x0506` and `0x0507` with `#native`:
the compiler emits them for `self.stop()` and for
`self.scheduleTimer(name, intervalMs, initialDelay)`, which have no opcode.

| id | name | role |
|---|---|---|
| `0x0501` | `ACTOR_AWAIT_ALL` | wait for all the futures of an `array<future<T>>`, return `array<T>` |
| `0x0502` | `ACTOR_AWAIT_ANY` | wait for the first resolved future |
| `0x0504` | `ACTOR_AWAIT_ALL_TIMEOUT` | like `0x0501`, with a timeout; throws `ActorException` if the timeout expires |
| `0x0505` | `ACTOR_AWAIT_ANY_TIMEOUT` | like `0x0502`, with a timeout; throws `ActorException` if the timeout expires |
| `0x0506` | `ACTOR_STOP` | the current actor stops when its handler returns; `void` native, no argument |
| `0x0507` | `ACTOR_SCHEDULE_TIMER_DELAYED` | periodic timer of the current actor, whose first firing comes after `initialDelay`; `void` native `(name: string, intervalMs: int32, initialDelay: int32)` |

- **Waits.** On the root actor or under a nested call (`kqvm_cpu_waits_in_place`), the
  wait blocks the thread; on a worker, the actor yields and the `calln` is re-executed
  on resumption ([13.3](13-natives.md#133-the-path-of-a-calln)). Details in
  [chapter 15](15-actors.md#1514-all_responses-and-first_response).
- The `array<T>` type of the result must already exist in the program's RTTI;
  otherwise the native faults.
- **`ACTOR_STOP`** only sets `self_actor->stop_requested = 1`; the real stop happens at
  the end of the current message ([16](16-supervision.md)). On the root actor
  (`self_actor == NULL`), it does nothing.
- **`ACTOR_SCHEDULE_TIMER_DELAYED`** calls `kqvm_timer_manager_schedule_delayed` for
  `cpu->actor_id`; a negative interval or delay is brought back to 0. Without an actor
  registry or without a timer manager, it faults. Timers without an initial delay go
  through the instructions `actor_schedule_timer` (`ATIMER`) and `actor_schedule_once`
  (`AONCE`) ([15.15](15-actors.md#1515-timers)).

**The caller of a message**, `0x0537` `ACTOR_MESSAGE_CALLER` (`lang.actor.call_origin`), a `case`
of `src/core/rt_natives.c`: `() -> string`, the kind of the caller (a digit, `1` actor, `2`
program, `5` runtime here; `3` and `4` come from another node) then its ten strings, each after a
U+001F, in the order of `CallOrigin`: package, application, signer, level, namespace, node, actor,
principal, user, user namespace. `lang.actor` cuts it into the structure.

- A message of this process keeps no text: the actor keeps its sender
  (`kqvm_actor_t.msg_caller_sender`, set by `kqvm_vm_actor_setup_message`), and the native makes the
  caller from it (`kqvm_remote_caller_of`, `src/core/rt_remote.c`) -- the runtime for a message
  without a sender (a timer, a watch's news, a lifecycle message), the program for the root's, an
  actor else, by its identity when it is bound. The package and the namespace are what the program
  gave (`LINK_IDENTITY`), the node this one's. The actor's identity is read when the native is
  called: an actor unbound after sending is read without it.
- A call from another node keeps the text its `MESSAGE` gave (`kqvm_actor_message_t.caller`, given
  to `kqvm_actor_t.msg_caller` when it runs: no copy), with `principal` replaced by the user the
  link proved (`kqvm_link_peer_user`). Two fields are proven: `node`, refused unless it is the
  link's peer (`REFUSAL` reason 1), and `principal`. The others -- the kind (any of 1 to 5),
  package, application, namespace, actor -- are what the sending node declares. A caller whose
  strings hold a U+001F or a NUL is refused (reason 6).
- A hook's message (`onBeforeMessage`, `onAfterMessage`; `kqvm_actor_message_t.is_hook`) leaves the
  caller of the message it runs within. Outside a message (the root's code), the program.

**The call id and the trace of a message**, three `case`s of `src/core/rt_natives.c` beside it
(`lang.actor.message_id`, `trace_id`, `trace_begin`; the forms and their helpers in
`call_context.h`):

- `0x0535` `ACTOR_MESSAGE_ID`, `() -> string`: the call id of the message the CPU runs, 32 lowercase
  hexadecimal digits (`kqvm_cpu_t.msg_call_id`). A call from another node keeps the one its
  `MESSAGE` came with; a message of this process gets none when it is posted
  (`msg_call_id_state` 1) and draws it from the system's secure generator (`pal_random_bytes`) the
  first time its handling reads it -- a local message is never sent again, so nobody tells the
  difference, and posting costs nothing. `""` outside a message (the root), for a signal and for a
  lifecycle message (`msg_call_id_state` 0). The message gives its id and its trace to the CPU once
  (`kqvm_actor_message_t.context_given`), as its caller: a hook's message keeps them.
- `0x0536` `ACTOR_TRACE_ID`, `() -> string`: the 32 digits of the trace id of
  `kqvm_cpu_t.msg_trace` (`traceparent` '\n' `tracestate`, malloc'd), `""` without one. A message a
  handling sends carries that trace under a parent id drawn anew (`kqvm_trace_child`, in
  `kqvm_vm_actor_offer` and `kqvm_remote_post`); a timer, a signal and the other messages of the
  runtime carry none.
- `0x0538` `ACTOR_TRACE_BEGIN`, `(traceparent: string, tracestate: string) -> bool`: the root takes a
  trace as its own (`msg_trace` of its CPU, freed at the end of `main.c`). `false` in an actor, for a
  `traceparent` other than W3C version 00 with ids not all zeros (`kqvm_traceparent_valid`), and
  out of memory. A `tracestate` over 512 bytes or with a byte outside the printable ASCII is
  dropped.

**The calls an actor dropped past their deadline**, `0x0539` `ACTOR_EXPIRED` (`lang.actor`'s
`ActorInfo.expired()`), a `case` of `src/core/rt_natives.c`: `(a: Actor) -> int64`,
`kqvm_actor_t.mailbox_expired` read under the mailbox's lock; -1 for no actor. A message is
dropped as it would begin (`kqvm_actor_run_one_message`, `src/core/rt_hooks.c`) when
`kqvm_actor_message_t.expire_ns` has passed: a call from another node's deadline, its chain's,
or its caller's `within` when its class says `[mailbox] expired = "drop"`
(`kqvm_supervision_config_t.expired_drop`). A local call a future waits for fails it with an
ActorTimeoutException made in the callee's heap and moved to the caller, as `"drop-oldest"` does.

## 14.3 `root`: the language runtime

Natives the compiler emits for language constructs: indexing a map, the `==` equality
on composite values, the exceptions of a refused `cast` or bound, the text of an
exception. Seven are direct `case`s of `kqvm_native_call` (`src/core/runtime.c`):
`0x0503` and `0x0520`–`0x0525`. The ten map natives, range `0x0510`–`0x0519`, are in
`src/native/map_natives.c`; their range is tested first. Map layout in
`include/kqvm/map_layout.h`.

### Language equality

| id | name | role |
|---|---|---|
| `0x0520` | `ROOT_EQUALS` | `(a: T, b: T) -> bool`: language equality between two values pushed by value |
| `0x0521` | `ROOT_ARRAY_INDEX_OF` | `(a: array<T>, v: ptr) -> int32`: index of the first element equal to the `T` stored at address `v`, or `-1` |

The `eq` instruction compares scalars (`EQI`, `EQF`), and references by address (`EQR`,
which compares two strings by their text). The language's `==` on two arrays, two
structs or two tuples is a comparison of **contents**: the compiler lowers it to these
natives.

```mermaid
flowchart TB
    E["root_equals: reads the tag of both slots"] --> Q1{"two structs<br/>or two tuples?"}
    Q1 -->|"yes"| R["field by field<br/>kqvm_composites_structurally_equal"]
    Q1 -->|"no"| Q2{"same tag,<br/>another by-value composite<br/>(variant)?"}
    Q2 -->|"yes"| M["byte by byte (memcmp)"]
    Q2 -->|"no"| L["kqvm_lang_equal on the two decoded values"]
    L --> L1["strings: by text<br/>(null = only null)"]
    L --> L2["floats: by value"]
    L --> L3["arrays: element by element"]
    L --> L4["the rest: scalar comparison"]
```

- `ROOT_EQUALS` reads its operands **where they are**: a struct in its slot of the
  native stack, at its real width ([13.4](13-natives.md#134-the-calling-convention)); an array or a string
  by its reference. It allocates nothing.
- `ROOT_ARRAY_INDEX_OF` compares each element in the array's buffer with the value
  stored behind `v` (`kqvm_lang_equal_raw`). It serves `contains` and `index_of` of
  `base/array.kqa`. A first argument that is not an array faults.
- Neither is in `kqvm_native_is_pure`: they do not allocate, so they never exhaust the
  heap.

### Exceptions and runtime text

| id | name | role |
|---|---|---|
| `0x0522` | `ROOT_TYPE_CAST_FAILED` | `()`: throws `TypeCastException` (`cast<T>(v)` of a variant holding another member); never returns |
| `0x0523` | `ROOT_STRING_BOUND_FAILED` | `()`: throws `OutOfBoundException` (a value longer than the `N` of the `string<N>` receiving it) |
| `0x0524` | `ROOT_EXCEPTION_TO_STRING` | `(e: Exception) -> string`: `"Type: message"`, or the type alone if the message is empty (`kqvm_exception_headline`) |
| `0x0525` | `ROOT_ENUM_CAST_FAILED` | `(name: string, value: int32)`: throws `TypeCastException` naming the value and the enum (`cast<E>(n)` of an integer that is the value of no member) |

- The three natives that throw go through `kqvm_throw_msg`: the exception is built in
  the heap and handed back uncaught to the runtime, then `calln` throws it through the
  VM's `try` blocks ([13.5](13-natives.md#135-writing-a-new-native)).

### Maps

| id | name | role |
|---|---|---|
| `0x0503` | `ROOT_MAP_REQUIRE` | return the value, or throw `KeyNotFoundException` if it is null |
| `0x0510` | `ROOT_MAP_CREATE` | create a map (capacity ≤ 0: 16) |
| `0x0511` | `ROOT_MAP_DESTROY` | free the map and its entries |
| `0x0512` | `ROOT_MAP_PUT` | insert or replace; `true` if the key is new |
| `0x0513` | `ROOT_MAP_GET` | value, or null if absent |
| `0x0514` | `ROOT_MAP_CONTAINS` | presence of a key |
| `0x0515` | `ROOT_MAP_REMOVE` | remove a key |
| `0x0516` | `ROOT_MAP_SIZE` | number of entries |
| `0x0517` | `ROOT_MAP_CLEAR` | empty the map |
| `0x0518` | `ROOT_MAP_KEYS` | `array<string>` of the keys, in bucket order |
| `0x0519` | `ROOT_MAP_GET_REQUIRE` | `GET` then `REQUIRE` in one call (what `m[k]` emits) |

```
__koloq_map_header (16 B)          __koloq_map_entry (44 B)
 0  buckets   ptr ─► buckets        0  key       string (0 for an integer key)
 8  capacity  int32                 8  value     the value itself
12  size      int32                16  hash      int32
                                   20  next      ptr ─► next entry
                                   28  key_int   int64 (integer key)
                                   36  key_kind  tag of the integer key
                                   40  val_kind  tag of the value
```

- **The layout comes from `base/map.kqa`**, whose four types (`__koloq_map_header`,
  `__koloq_map_entry`, `__koloq_map_buckets`, `__koloq_map_keys_array`) are
  `.export required`. The natives find them by name, once per CPU (`kqvm_map_types`,
  cache `cpu->map_type_*`). `map_layout.h` copies their offsets for `deepcopy.c`.
- **`val_kind` says whether `value` is a reference.** Compaction and the copy between
  actors read it: an integer value that happens to equal an address must not be
  rewritten ([12.4](12-compaction.md#124-heap-slots-precise-or-ambiguous)).
- **Keys.** A `string` key is hashed with 32-bit FNV-1a over its code points. An
  integer key is stored raw in `key_int` (and `key = 0`), hashed by the `fmix64`
  finalizer. The comparison ignores `key_kind`: the `int32` 5 and the `int64` 5 are the
  same key. Other key types arrive already converted to `string` by the compiler.
- **Observable order.** Bucket = `hash % capacity`, insertion at the head of the chain,
  doubling when `size > capacity × 3/4`. This order is the order of `keys()`, which
  programs print: changing it changes their output.
- **Multiple allocations.** `CREATE` stores the header in its reply slot before
  allocating the buckets, under the tag it finds there if it is a user type, otherwise
  under `OBJREF` (the reply slot arrives zeroed: that is `OBJREF`), never under
  `address` ([13.5](13-natives.md#135-writing-a-new-native)). `KEYS` zeroes the array and publishes it in
  its slot before filling it (it allocates a `string` per integer key). `CREATE` and
  `PUT` set `alloc_may_compact`: compaction is allowed there
  ([12.6](12-compaction.md#126-when-compaction-runs)).
- **Tag of the returned value.** `GET_REQUIRE` returns the value under the tag stored
  in `val_kind`. `REQUIRE` keeps the tag of its argument if it is a reference
  (`string`, reference user type), otherwise returns `address`. `GET` always returns
  `address`: the value stays held by the map.
- **Missing key.** `GET_REQUIRE` throws `KeyNotFoundException` when the **entry** is
  missing, not when the value is 0: `m[k] = 0` is a valid entry.
- `REMOVE`, `CLEAR`, `DESTROY` and the rehash free explicitly (`kqvm_heap_free`).
- Pure: `CREATE`, `GET`, `CONTAINS`, `SIZE`, `KEYS`, `GET_REQUIRE`.

## 14.4 `math`

Range `0x0001`–`0x0027`, `src/native/math_natives.c`. Pure computation, in `float64`
except the four bit conversions: no allocation, no blocking, no state.

| id | name | id | name | id | name |
|---|---|---|---|---|---|
| `0x0001` | `MATH_SQRT` | `0x000D` | `MATH_FLOOR` | `0x0019` | `MATH_TANH` |
| `0x0002` | `MATH_POW` | `0x000E` | `MATH_CEIL` | `0x001A` | `MATH_ASINH` |
| `0x0003` | `MATH_SIN` | `0x000F` | `MATH_ROUND` | `0x001B` | `MATH_ACOSH` |
| `0x0004` | `MATH_COS` | `0x0011` | `MATH_CBRT` | `0x001C` | `MATH_ATANH` |
| `0x0005` | `MATH_TAN` | `0x0012` | `MATH_HYPOT` | `0x001D` | `MATH_FMOD` |
| `0x0006` | `MATH_ASIN` | `0x0013` | `MATH_LOG2` | `0x001E` | `MATH_REMAINDER` |
| `0x0007` | `MATH_ACOS` | `0x0014` | `MATH_TRUNC` | `0x001F` | `MATH_COPYSIGN` |
| `0x0008` | `MATH_ATAN` | `0x0015` | `MATH_INF` | `0x0020` | `MATH_GAMMA` |
| `0x0009` | `MATH_ATAN2` | `0x0016` | `MATH_NAN` | `0x0021` | `MATH_ERF` |
| `0x000A` | `MATH_EXP` | `0x0017` | `MATH_SINH` | `0x0022` | `MATH_EXPM1` |
| `0x000B` | `MATH_LOG` | `0x0018` | `MATH_COSH` | `0x0023` | `MATH_LOG1P` |
| `0x000C` | `MATH_LOG10` | | | | |

| id | name | role |
|---|---|---|
| `0x0024` | `MATH_FLOAT64_BITS` | `(float64) -> uint64`: the IEEE 754 bit pattern |
| `0x0025` | `MATH_FLOAT64_FROM_BITS` | `(uint64) -> float64` |
| `0x0026` | `MATH_FLOAT32_BITS` | `(float32) -> uint32` |
| `0x0027` | `MATH_FLOAT32_FROM_BITS` | `(uint32) -> float32` |

These four natives copy the bits without converting anything (`memcpy`), whereas `cast`
between a float and an integer converts the value.

Every other function calls the libm function of the same name, except:

- `MATH_ROUND`: `floor(x + 0.5)`, not `round()` (`-0.5` gives `0`, not `-1`).
- `MATH_GAMMA`: NaN at the poles (0 and negative integers), where `tgamma` would return
  `±HUGE_VAL`.
- `MATH_LOG1P`: NaN for `x ≤ -1`, where `log1p(-1)` would return `-inf`.
- `MATH_INF` and `MATH_NAN` take no argument: they return `HUGE_VAL` and `NAN`.
- `0x0010` has no native: `abs` is written in Koloq in `math.kq`.

## 14.5 `io` and `io.file`

Range `0x0201`–`0x021C`, `src/native/io_natives.c`. State: a table of `FILE*` handles.

| id | name | role |
|---|---|---|
| `0x0201` | `IO_PRINT` | write a `string` to stdout |
| `0x0202` | `IO_PRINTLN` | same, followed by `\n` |
| `0x0203` | `IO_READ_LINE` | read a line from stdin, **blocking** |
| `0x0206` | `IO_FORMAT` | format a value according to a specification |
| `0x0207` | `IO_EPRINT` | write to stderr |
| `0x0208` | `IO_EPRINTLN` | same, followed by `\n` |
| `0x0209` | `IO_READ_CHAR` | read one byte from stdin, **blocking** |
| `0x020A` | `IO_FLUSH` | flush stdout |
| `0x020B` | `IO_FILE_OPEN` | open a file; `int64` handle, `-1` on failure |
| `0x020C` | `IO_FILE_READ` | read at most `max` bytes |
| `0x020D` | `IO_FILE_WRITE` | write a `string` |
| `0x020E` | `IO_FILE_FLUSH` | flush the file's buffer |
| `0x020F` | `IO_FILE_CLOSE` | close |
| `0x0210` | `IO_READ_BYTES` | read a whole file as an `array<uint8>` |
| `0x0211` | `IO_WRITE_BYTES` | write an `array<uint8>` to a file |
| `0x0212` | `IO_FILE_WRITE_BYTES` | write an `array<uint8>` as is at the position of an open file; number of bytes, `-1` for an unknown handle or a short write |
| `0x0213` | `IO_FILE_READ_BYTES` | read at most `max` bytes of an open file as an `array<uint8>`; empty array at end of file |
| `0x0214` | `IO_STDIN_READ` | read at most `max` characters from stdin, up to and including the first `\n`; `""` only at end of input, **blocking** |
| `0x0215` | `IO_REDIRECT_OUTPUT` | send the process's stdout and stderr (actors included) to two files, created or emptied; one redirection at a time; `false` when nothing is redirected |
| `0x0216` | `IO_RESTORE_OUTPUT` | give stdout and stderr back to what they were before the redirection |
| `0x0217` | `IO_FILE_IS_OPEN` | whether the handle designates an open file |
| `0x0218` | `IO_FILE_READ_AT` | read at most `max` bytes at a position, without moving the handle's; an empty array for an invalid handle, a negative offset or an error; empties the handle's buffer first |
| `0x0219` | `IO_FILE_WRITE_AT` | write bytes at a position, without moving the handle's; `false` when not every byte was written |
| `0x021A` | `IO_FILE_SYNC` | make what was written durable (`fsync`) |
| `0x021B` | `IO_DIR_SYNC` | make a directory's entries durable; `true` without doing anything where the system has no such call |
| `0x021C` | `IO_ORIGINAL_WRITE` | write a `string` to the standard output as it was before the redirection, at once (unbuffered); with no redirection, to stdout after what `print` wrote |

- Printing writes the raw bytes (`pal_write_stdout` / `pal_write_stderr`), never
  through a function that expects a terminating NUL: a `string` may contain a NUL.
- `READ_LINE` removes a single trailing `\n` and returns `""` at end of file; a `\r`
  before it is kept. `READ_CHAR` reads a **byte** (`fgetc`), 0 at end of file.
- `FILE_READ` counts `max` in **bytes**: a chunk may cut a UTF-8 character in two,
  which the concatenation in `read_all` joins back without loss. At end of file it
  returns an allocated empty `string`, never address 0.
- `FORMAT` implements `[[fill]align][sign][#][0][width][,][.precision][type]` (types
  `b B o d x X f F e E g G % s c p z Z`). The `,` / `_` grouping is applied only to `d`
  and to floats; it is ignored for `b o x X`.
- `kqvm_io_register_open_file` lets `fs_mkstemp` register its file in the same table.
- `0x0204` and `0x0205` have no native: reading and writing a whole file go through
  `IO_READ_BYTES`, `IO_WRITE_BYTES` and `io.file`.

## 14.6 `compress`

Range `0x1401`–`0x1408`, `src/native/compress_natives.c`. Dependency: the system's
**zlib** (`-lz`).

| id | name | role |
|---|---|---|
| `0x1401` | `COMPRESS_GZIP` | compress in gzip format (`window_bits = 31`) |
| `0x1402` | `COMPRESS_GUNZIP` | decompress gzip |
| `0x1403` | `COMPRESS_DEFLATE` | raw DEFLATE (`-15`) |
| `0x1404` | `COMPRESS_INFLATE` | decompress raw DEFLATE |
| `0x1405` | `COMPRESS_ZLIB_DEFLATE` | zlib format (`15`) |
| `0x1406` | `COMPRESS_ZLIB_INFLATE` | decompress zlib |
| `0x1407` | `COMPRESS_READ_FILE` | read a file as an `array<uint8>` (`pal_read_file`) |
| `0x1408` | `COMPRESS_WRITE_FILE` | write an `array<uint8>` to a file |

- Data is `array<uint8>` in both directions. A corrupt or truncated stream returns an
  empty array. The level is brought back into `0..9`.
- The whole result is produced in a C buffer, then copied into **one** array.
- `0x1401`–`0x1406` are pure; the two file functions are not.

## 14.7 `fs`

Range `0x0A01`–`0x0A1E`, `src/native/fs_natives.c`. State: the lock table. Calls to
the system go through the PAL (`pal_fs_*`, `pal_file_info`, `pal_dir_*`).

| id | name | role |
|---|---|---|
| `0x0A01` | `FS_EXISTS` | the path exists |
| `0x0A02` | `FS_METADATA` | `"<type>\|<size>\|<modified_ns>\|<utc_offset_ns>"` (without following a link) |
| `0x0A03` | `FS_REMOVE` | delete a file |
| `0x0A04` | `FS_RENAME` | rename |
| `0x0A05` | `FS_COPY` | copy a file |
| `0x0A06` | `FS_MKDIR` | create a directory; second argument: create the parents |
| `0x0A07` | `FS_RMDIR` | delete a directory; second argument: recursive |
| `0x0A08` | `FS_LIST_DIR` | entries of a directory, joined by `\n` |
| `0x0A09` | `FS_SYMLINK` | create a symbolic link |
| `0x0A0A` | `FS_READ_LINK` | target of a link |
| `0x0A0B` | `FS_CWD` | current directory |
| `0x0A0C` | `FS_CHDIR` | change the current directory |
| `0x0A0D` | `FS_IS_FILE` | is a file |
| `0x0A0E` | `FS_IS_DIR` | is a directory |
| `0x0A0F` | `FS_IS_SYMLINK` | is a link |
| `0x0A10` | `FS_TEMP_DIR` | the system's temporary directory |
| `0x0A11` | `FS_MKSTEMP` | create a temporary file; returns `"<handle>\|<path>"` |
| `0x0A12` | `FS_MKDTEMP` | create a temporary directory |
| `0x0A13`–`0x0A16` | | `fs.watch`, delegated to `fs_watch_natives.c` (14.8) |
| `0x0A17` | `FS_LOCK` | lock on a whole file, shared or exclusive (`pal_fs_lock`); **blocking** if `blocking = true` |
| `0x0A18` | `FS_UNLOCK` | release the lock |
| `0x0A19` | `FS_MKDIR_MODE` | `FS_MKDIR` with permissions (`pal_fs_mkdir_mode`): each directory **created**, parents included, receives the mode (masked by the `umask`); true if the path is a directory at the end; on Windows a mode with nothing for the group and the others (`mode & 077 == 0`) gives the directory a protected access list for the user and SYSTEM alone, any other mode is ignored |
| `0x0A1A` | `FS_REPLACE` | rename, replacing the destination (`os.replace`; `rename`, `MoveFileExW` with `MOVEFILE_REPLACE_EXISTING`) — the atomic write |
| `0x0A1B` | `FS_IS_EXECUTABLE` | a regular file the user can execute (`pal_fs_is_executable`) |
| `0x0A1C` | `FS_MODE` | permission bits, `-1` if unreadable (`pal_fs_mode`) |
| `0x0A1D` | `FS_SET_MODE` | `chmod` (`pal_fs_set_mode`); success boolean |
| `0x0A1E` | `FS_IS_PRIVATE` | `1` if the path is for its user alone, `0` if not, `-1` if unreadable (`pal_fs_is_private`: owner and `mode & 077` under POSIX, owner and allowing ACEs under Windows) |

- The tests (`EXISTS`, `IS_*`) return `false` on a missing or inaccessible path; the
  actions return a success boolean.
- **A path is copied into a 4,096-byte buffer**, truncated beyond that and cut at the
  first NUL.
- `FS_METADATA` does not follow links (`lstat` on POSIX): a link describes itself.
- `FS_MKSTEMP` registers its descriptor in the `io.file` table: the returned handle
  works with all the `io.file` primitives. The path may contain `|`: the split is on
  the **first** one.
- `FS_MKDTEMP` with a non-empty suffix generates its own names (the libc has no
  `mkdtemps`).
- `FS_CHDIR` changes the directory of **the whole process**, hence of every actor.
- `FS_LOCK`: `flock(2)` on POSIX, `LockFileEx` on the whole file on Windows. The lock
  is tied to the open file description, so two openings of the same path in one
  process contend with each other. Non-blocking, it answers on the spot: handle, `-2`
  if already locked, `-1` on error.

## 14.8 `fs.watch`

Range `0x0A13`–`0x0A16`, inside the `fs` range; `src/native/fs_watch_natives.c`.
State: the watcher table.

| id | name | role |
|---|---|---|
| `0x0A13` | `FS_WATCH_OPEN` | start watching a file or a tree |
| `0x0A14` | `FS_WATCH_POLL` | wait for events, **blocking** |
| `0x0A15` | `FS_WATCH_CLOSE` | stop and free the watcher, **blocking** |
| `0x0A16` | `FS_WATCH_IS_OPEN` | the watcher is open |

```mermaid
sequenceDiagram
    participant N as program
    participant W as watcher thread
    participant Q as event queue
    N->>W: FS_WATCH_OPEN (synchronous initial scan)
    loop every interval_ms
        W->>W: rescan, path to (mtime_ns, size)
        W->>Q: CREATED / MODIFIED / DELETED
    end
    N->>Q: FS_WATCH_POLL (waits for the 1st event, timeout_ms)
    Q-->>N: one line per event, kind TAB path
    N->>W: FS_WATCH_CLOSE: stop, pal_thread_join
```

- Detection by **polling**, without inotify or FSEvents: portable, but a change is
  seen only at the next scan, and a change that leaves `mtime` and size intact is not
  seen.
- Each watcher has its own joinable thread (`pal_thread_create`). `OPEN` does the
  initial scan in place and can therefore hold a worker on a large tree.
- `POLL` with `timeout_ms < 0` waits without limit.
- **Never call `CLOSE` while a `POLL` on the same handle is running on another
  thread**: `CLOSE` frees the watcher without waiting for that `POLL`.

## 14.9 `process`

Range `0x1001`–`0x1017`, `src/native/process_natives.c`. State: the child table.
Everything goes through the PAL (`pal_process_*`, `pal_fd_*`): `fork`, `execvp`,
`waitpid`, `kill`, `poll` on POSIX; `CreateProcessW` on Windows.

| id | name | role |
|---|---|---|
| `0x1001` | `PROC_START` | start a process; handle, `-1` on failure, **blocking** |
| `0x1002` | `PROC_WAIT` | wait for the end; raw code, **blocking** |
| `0x1003` | `PROC_KILL` | kill |
| `0x1004` | `PROC_PIPE_READ` | read stdout (0) or stderr (1); `""` at end of stream, **blocking** |
| `0x1005` | `PROC_PIPE_WRITE` | write to stdin; bytes written |
| `0x1006` | `PROC_PIPE_CLOSE` | close a pipe |
| `0x1007` | `PROC_TRY_WAIT` | end if any, without waiting for the end, **blocking** |
| `0x1008` | `PROC_PID` | pid of the child |
| `0x1009` | `PROC_SIGNAL` | send a signal |
| `0x100A` | `PROC_COMMUNICATE` | drain stdout and stderr to the end, **blocking** |
| `0x100B` | `PROC_TAKE_OUTPUT` | fetch the drained output as an `array<uint8>` |
| `0x100C` | `PROC_PIPE_READY` | would a read return at once; **blocking** if timeout > 0 |
| `0x100D` | `PROC_COMMUNICATE_TIMEOUT` | `PROC_COMMUNICATE` within a timeout: true if finished in time, false otherwise (the child is left alive); **blocking** |
| `0x100E` | `PROC_START_GROUP` | `PROC_START` with one more argument, `new_group`: a process group of the child's own even when its stdin is a terminal (POSIX); handle, `-1` on failure, **blocking** |
| `0x100F` | `PROC_TERMINATE` | `SIGTERM` to the child's group, up to `grace_ms` for the group to end, then `SIGKILL` to it (`pal_process_terminate`, `pal_process_group_alive`, `pal_process_kill`); false when the `SIGTERM` could not be sent; **blocking** |
| `0x1010` | `PROC_SIGNAL_OF` | The signal this VM ended an ended child with where its exit status cannot tell it (`pal_process_end_signal`: Windows, 9 after `PROC_KILL`, 15 after `SIGTERM` or `PROC_TERMINATE`), 0 otherwise and always 0 on POSIX |
| `0x1011` | `PROC_PTY_START` | `PROC_START` on a new pseudo-terminal of `cols` x `rows`, which is the child's three standard streams (`pal_pty_spawn`: `posix_openpt` and a session of the child's own on POSIX, a pseudo-console on Windows); no stream mode, the child always leads its group; handle, `-1` on failure, **blocking** |
| `0x1012` | `PROC_PTY_READ` | what the child wrote to its terminal, as an `array<uint8>` of `max` bytes at most; empty at the end of the output (the child ended and all it wrote was read) or once hung up, **blocking** |
| `0x1013` | `PROC_PTY_WRITE` | all the bytes of an `array<uint8>` as the terminal's input, waiting for room; false when not all could be written, **blocking** |
| `0x1014` | `PROC_PTY_RESIZE` | the terminal's new size, 1 to 32767 each way (`TIOCSWINSZ`, `ResizePseudoConsole`); false when refused |
| `0x1015` | `PROC_PTY_READY` | would `PROC_PTY_READ` return at once; **blocking** if timeout > 0 |
| `0x1016` | `PROC_PTY_CLOSE` | hang the terminal up (`pal_pty_hangup`); the child's entry stays |
| `0x1017` | `PROC_PTY_AVAILABLE` | whether this system has pseudo-terminals |

- **`exec` failure detected at start.** On POSIX (`pal_process_spawn`), an extra pipe
  marked `FD_CLOEXEC` links the child to the parent: a successful `exec` closes it
  (end of stream on the parent side), a failed `exec` or `chdir` writes `errno` into
  it before `_exit(127)`. `PROC_START` can therefore return `-1` for a program that is
  not found.
- **`PROC_PIPE_READ` does a blocking read** (`pal_fd_read`). `""` means "end of stream"
  and nothing else; an event loop probes first with `PROC_PIPE_READY`.
- `PROC_COMMUNICATE` reads both pipes together (`pal_fd_wait_readable`, `poll(2)` on
  POSIX), to avoid the deadlock of a child that fills stderr while stdout is being
  read. `void` native: the output is fetched with `PROC_TAKE_OUTPUT`.
- `PROC_SIGNAL` translates the signal by its **name** (`SIGUSR1`…) into the platform's
  number (`pal_signal_os_number`): these numbers differ between macOS and Linux.
- Exit code: positive for a normal exit, `-signum` (the platform's **raw** number) for
  a death by signal.
- Arguments and environment variables are passed joined by `\n`: a `\n` inside an
  argument splits it. An empty environment list means "inherit".
- **A child on a pseudo-terminal** (`PROC_PTY_START`) is an entry of the same table:
  `PROC_WAIT`, `PROC_TRY_WAIT`, `PROC_KILL`, `PROC_TERMINATE`, `PROC_SIGNAL` and `PROC_PID`
  are its natives too. Its terminal is bytes, never text: a chunk may end inside an
  escape sequence or a UTF-8 character.
- **The end of a terminal's output** is the same on every system: the child has ended
  and what it wrote has been read (`pal_pty_read`). The systems differ underneath: Linux
  ends it at the last close of the child's side, macOS drops what is unread when that
  side closes (this process keeps it open while the child runs), and a pseudo-console
  never ends it by itself (it is closed once the child has ended).
- **A hang-up from another thread** (`PROC_PTY_CLOSE` while an actor waits in
  `PROC_PTY_READ`) ends the calls under way within a few tens of milliseconds: they
  wait in slices, and the system's handles are closed once the last has returned.

## 14.10 `unicode`

Range `0x1B01`–`0x1B0E`, `src/native/unicode_natives.c` and
`src/native/unicode_names.c`. Pure: `0x1B01`–`0x1B0B`, `0x1B0D`–`0x1B0E`.

| id | name | role |
|---|---|---|
| `0x1B01` | `UNICODE_NORMALIZE` | NFC, NFD, NFKC, NFKD |
| `0x1B02` | `UNICODE_IS_NORMALIZED` | the string is already in this form |
| `0x1B03` | `UNICODE_CODE_POINTS` | code points of a string |
| `0x1B04` | `UNICODE_CATEGORY` | general category |
| `0x1B05` | `UNICODE_COMBINING_CLASS` | canonical combining class |
| `0x1B06` | `UNICODE_NAME` | name of a character |
| `0x1B07` | `UNICODE_LOOKUP` | character from its name |
| `0x1B08` | `UNICODE_DECIMAL_VALUE` | decimal digit value |
| `0x1B09` | `UNICODE_VERSION` | `"16.0.0"` |
| `0x1B0A` | `UNICODE_GRAPHEME_LENGTHS` | segmentation into graphemes |
| `0x1B0B` | `UNICODE_GRAPHEME_WIDTH` | display width in columns |
| `0x1B0C` | `UNICODE_NAMES_STATUS` | `() -> int32`: availability of character names (below) |
| `0x1B0D` | `UNICODE_TO_UPPER` | uppercase, through the generated case table |
| `0x1B0E` | `UNICODE_TO_LOWER` | lowercase, through the generated case table |

- Data: C tables **generated** in `src/native/unicode_data/` by
  `tools/gen_unicode_tables.py` (Unicode 16.0.0); do not edit them by hand.
- **Character names are not linked into the binary.** `UNICODE_NAME` and
  `UNICODE_LOOKUP` read them from `KOLOQ_STD_LIB/unicode_names.dat`, a file compressed
  with zlib in 4 KB blocks, written by the same generator
  (`include/kqvm/unicode_names.h`). The file is loaded on the **first call**: a program
  that asks for no name does not open it. A single location, no search path. A file
  of another Unicode version is refused.

  ```mermaid
  flowchart LR
      N["unicode.name(cp)<br/>unicode.lookup(name)"] --> A{"algorithmic range?<br/>(Hangul, CJK…)"}
      A -->|"yes"| C["computed name<br/>unicode_natives.c"]
      A -->|"no"| L{"file loaded?"}
      L -->|"no"| O["loads KOLOQ_STD_LIB/unicode_names.dat"]
      O --> B
      L -->|"yes"| B["decompresses a block<br/>(one-block cache)"]
      B --> R["name, or 'no name'"]
  ```

  Without a usable file, `NAME` and `LOOKUP` answer "no name"; they do not fault.
  `UNICODE_NAMES_STATUS` says why, and `unicode.kq` builds the exception message from
  it:

  | value | constant | meaning |
  |---|---|---|
  | 0 | `KQVM_UNI_NAMES_OK` | names available |
  | 1 | `KQVM_UNI_NAMES_NOT_BUILT` | VM built with `KQVM_ENABLE_UNICODE_NAMES=0` |
  | 2 | `KQVM_UNI_NAMES_NO_FILE` | file missing (or `KOLOQ_STD_LIB` not set) |
  | 3 | `KQVM_UNI_NAMES_BAD_FILE` | file unusable |

- The names of the large algorithmic ranges (Hangul, CJK ideographs, Egyptian
  hieroglyphs, Khitan, Nüshu) are computed in `unicode_natives.c`; they do not depend
  on the file.
- The composition table is built once, in `kqvm_unicode_module_init`. The LV + T → LVT
  composition of Hangul syllables goes through the arithmetic formula.
- Graphemes: default rules GB1–GB13 of UAX #29, without GB9c.

## 14.11 `term`

Range `0x1901`–`0x1907`, `src/native/term_natives.c`. State: the input buffer and the
saved settings. Calls to the terminal go through the PAL (`pal_term_*`): `isatty`,
`ioctl(TIOCGWINSZ)`, `termios` on POSIX; the console on Windows.

| id | name | role |
|---|---|---|
| `0x1901` | `TERM_IS_ATTY` | the descriptor is a terminal (`isatty`) |
| `0x1902` | `TERM_GET_SIZE` | `"cols,rows"`: `COLUMNS`/`LINES`, otherwise `ioctl`, otherwise 80×24 |
| `0x1903` | `TERM_IS_UTF8` | the terminal is in UTF-8 (`LANG` or `LC_ALL` on POSIX, the console's code page on Windows) |
| `0x1904` | `TERM_CHAR_WIDTH` | display width of a character |
| `0x1905` | `TERM_RAW_ENTER` | switch to raw mode; handle of the saved settings |
| `0x1906` | `TERM_RAW_EXIT` | restore; returns `int32` 1 or 0 (not `bool`) |
| `0x1907` | `TERM_READ_RAW` | read a key or an event, **blocking** |

- `TERM_CHAR_WIDTH` reads the generated `unicode` tables (category and East Asian
  width).
- `TERM_READ_RAW` splits a **single global input buffer** into tokens: CSI sequences,
  SGR mouse (`\x1b[<…M`), SS3 (`\x1bO…`), Alt + key. An ordinary character is a
  **one-byte** token, not a UTF-8 character. Excess mouse drags are coalesced.
- Input not read yet is never discarded by `TERM_RAW_ENTER` nor `TERM_RAW_EXIT`:
  `TERM_READ_RAW` takes one byte at a time from the terminal (one character on
  Windows), so that what follows a key stays there for the next reader of stdin.
  Once a mouse event is read it takes all there is, to coalesce the drags, and
  `TERM_RAW_EXIT` then discards what is left: mouse reports would be read as text.
- `timeout_ms < 0`: wait without limit.
- The interactive path needs a real terminal; automated tests only go through the
  "not a terminal" branch.

## 14.12 `datetime/tz`

Range `0x1801`–`0x1803`, `src/native/tz_natives.c`. Stateless: each call rereads the
zone file.

| id | name | role |
|---|---|---|
| `0x1801` | `TZ_LOAD` | the named zone exists and can be read |
| `0x1802` | `TZ_OFFSET_AT` | UTC offset of the zone at an instant (0 for an unknown zone) |
| `0x1803` | `TZ_DATA_STATUS` | 0 data available, 1 `tzdata.dat` needed but missing, 2 needed but unusable |

- Reads the **system's** TZif files (RFC 8536) as soon as one of these directories
  exists, in this order: `/usr/share/zoneinfo`, `/usr/lib/zoneinfo`,
  `/usr/share/lib/zoneinfo`, `/etc/zoneinfo`. No environment variable changes this
  path.
- **Otherwise (Windows), the database shipped with the standard library**:
  `KOLOQ_STD_LIB/resources/datetime/tzdata.dat` (`include/kqvm/tz_data.h`). These are
  the files of the PyPI `tzdata` package, the ones CPython's `zoneinfo` uses without a
  system database. The file is indexed and uncompressed: the index is read, then a
  single zone; nothing is cached. It is generated by `tools/gen_tzdata.py` and
  versioned with the repository. Never a mix: it is either the system or the file, so
  that two zones are never answered from two editions of the IANA database.

  ```mermaid
  flowchart TB
      Q["TZ_LOAD / TZ_OFFSET_AT (zone)"] --> S{"a system zoneinfo<br/>directory exists?"}
      S -->|"yes"| F["reads the zone's TZif file<br/>in that directory"]
      S -->|"no"| D{"KOLOQ_STD_LIB/resources/datetime/tzdata.dat<br/>readable?"}
      D -->|"yes"| Z["index, then the zone's TZif bytes"]
      D -->|"no"| E["TZ_DATA_STATUS = 1 or 2"]
      F --> P["TZif parsing"]
      Z --> P
  ```
- 64-bit block (V2+) when it exists, otherwise the 32-bit V1 block.
- The offset of an instant is read from three regions of the zone:

  ```
   ──────────────┬───────────────────────────────────┬──────────────────────►  time
    before the   │  between two listed transitions   │ from the last
    1st          │                                   │ transition on
    transition   │                                   │
   ──────────────┼───────────────────────────────────┼───────────────────────
    first        │  type of the last past transition │ POSIX rule of the file
    "standard    │  (search in the table)            │ footer (e.g.
    time" type   │                                   │ CET-1CEST,M3.5.0,M10.5.0/3)
  ```

- **From the last transition on, the POSIX rule of the file footer decides**
  (RFC 8536 §3.3: `Mm.w.d`, `Jn`, `n`, extended hours), as in `zoneinfo`. Never stop at
  the offset of the last transition: the files of `tzdata.dat` are "slim", their
  transitions stop at the last rule change (Europe/Paris: 1996), and a system table
  stops around 2037. A V1 file, without a footer, keeps the offset of its last
  transition.
- **Before the first transition**, the offset is that of the table's first "standard
  time" type (`isdst == 0`), as in `zoneinfo` (Antarctica/Rothera before 1976: `-00`).
  The type of the first transition is used only if the table has no "standard time"
  type.

## 14.13 `random`

Range `0x0801`–`0x0802`, `src/native/random_natives.c`.

| id | name | role |
|---|---|---|
| `0x0801` | `RANDOM_SEED` | set the seed |
| `0x0802` | `RANDOM_NEXT` | next `uint64` |

A single SplitMix64 generator for **the whole process**, under a mutex: two actors share
the same sequence. Without `seed`, it seeds itself on first use from the monotonic
clock.

## 14.14 `convert`

Range `0x0601`–`0x0608`, `src/native/convert_natives.c`. Pure, stateless.

| id | name | role |
|---|---|---|
| `0x0601` | `CONVERT_CAN_PARSE_INT` | the string is a valid signed integer (in the given base) |
| `0x0602` | `CONVERT_PARSE_INT` | the integer, or 0 |
| `0x0603` | `CONVERT_CAN_PARSE_UINT` | same, unsigned |
| `0x0604` | `CONVERT_PARSE_UINT` | the unsigned integer, or 0 |
| `0x0605` | `CONVERT_CAN_PARSE_FLOAT` | the string is a valid float |
| `0x0606` | `CONVERT_PARSE_FLOAT` | the float, or 0.0 |
| `0x0607` | `CONVERT_TO_RADIX` | write an integer in a base |
| `0x0608` | `CONVERT_PARSE_BOOL` | boolean |

- Validity and value are two separate calls (`can_parse_*` / `parse_*`).
- A magnitude that exceeds `uint64` fails. No `_` separators (`"1_000"`).
- `PARSE_FLOAT` refuses C's hexadecimal notation (`x`, `X`).
- `TO_RADIX` handles `INT64_MIN` correctly.

## 14.15 `text`

Range `0x0701`–`0x0711`, `src/native/text_natives.c`. No state: the `StringBuilder`
(`0x070F`–`0x0711`) keeps its bytes in the heap. The ids `0x0709`–`0x070B` are unused:
a binary that calls them faults (`CALLN`) on its first call; the verifier does not
check native ids.

| id | name | role |
|---|---|---|
| `0x0701` | `TEXT_BYTE_LEN` | length in bytes |
| `0x0702` | `TEXT_TITLE_CASE` | capital letter on each word |
| `0x0703` | `TEXT_CAPITALIZE` | initial capital letter |
| `0x0704` | `TEXT_SWAP_CASE` | swap the case |
| `0x0705` | `TEXT_ENCODE_UTF8` | `string` → `array<uint8>` |
| `0x0706` | `TEXT_DECODE_UTF8` | `array<uint8>` → `string` |
| `0x0707` | `TEXT_IS_VALID_UTF8` | valid UTF-8 bytes (strict validation) |
| `0x0708` | `TEXT_JOIN` | join an array of strings |
| `0x070C` | `TEXT_REPEAT` | repeat a string |
| `0x070D` | `TEXT_FIND` | first index of a substring in `s[start, end)`, or −1 (`string.find`) |
| `0x070E` | `TEXT_TRIM` | remove leading and/or trailing whitespace, according to `mode`: 0 both sides, 1 left, 2 right (`string.trim`, `ltrim`, `rtrim`) |
| `0x070F` | `TEXT_BUF_NEW` | empty byte array of a `StringBuilder` (`array<uint8>`, in the heap) |
| `0x0710` | `TEXT_BUF_APPEND` | append a string's bytes to the array (grown as by a `push`) |
| `0x0711` | `TEXT_BUF_BUILD` | string of the array's bytes (the array is kept) |

- A `string` is already UTF-8: encoding and decoding are byte copies plus a validation
  (`kqvm_text_utf8_is_valid`, stricter than the permissive decoding of indexing).
- Case is **ASCII only**: other bytes pass unchanged.
- If the program has no `array<uint8>` type, `ENCODE_UTF8` returns address 0 instead of
  faulting.
- `TEXT_FIND` compares bytes (`memchr` then `memcmp`), not code point by code point: on
  valid UTF-8 this is the same thing, a match starting on the lead byte of the searched
  string. The indices `start`, `end` and the result are in code points; an `end` of
  zero or beyond the end counts as the length; an empty string (searched or searched
  in) returns −1.
- `TEXT_TRIM`'s whitespace is space, tab, LF, CR, and neither `\v` nor `\f`. The
  native advances over bytes, which is exact in UTF-8, since no continuation byte is
  one of these four whitespace characters. The result is always a new string; the
  kept bytes are copied before the allocation, which may move the source.
- Pure: all of them.

## 14.16 `hash`

Range `0x0B01`–`0x0B08`, `src/native/hash_natives.c`. No external library. No state:
`hash.Hasher` keeps its bytes in the heap. The ids `0x0B02`–`0x0B04` are unused.

| id | name | role |
|---|---|---|
| `0x0B01` | `HASH_XX64` | xxHash64 in one call |
| `0x0B05` | `HASH_FNV1A` | 64-bit FNV-1a |
| `0x0B06` | `HASH_CRC32` | CRC-32/IEEE |
| `0x0B07` | `HASH_CRC64` | CRC-64/XZ (ECMA-182) |
| `0x0B08` | `HASH_ADLER32` | Adler-32 |

- The CRC tables are built in `kqvm_hash_module_init`, not on first use.
- Pure: `0x0B01`, `0x0B05`–`0x0B08`.

## 14.17 `time`

Range `0x0402`–`0x0405`, `src/native/time_natives.c`. Everything in `int64`
nanoseconds. The `SYS_*` names do belong to the `time` module, not to `sys`.

| id | name | role |
|---|---|---|
| `0x0402` | `TIME_SYS_TIME` | wall clock |
| `0x0403` | `TIME_SYS_SLEEP` | sleep, **blocking**; `void` native |
| `0x0404` | `TIME_SYS_MONOTONIC` | monotonic clock |
| `0x0405` | `TIME_SYS_UTC_OFFSET` | local UTC offset |

`SLEEP` has millisecond granularity (`pal_sleep_ms`): `ns ≤ 0` does not sleep, a
positive duration below 1 ms sleeps 1 ms.

## 14.18 `os`

Range `0x0901`–`0x0907`, `src/native/os_natives.c`.

| id | name | role |
|---|---|---|
| `0x0901` | `OS_ARGS` | program path then arguments, joined by `\n` |
| `0x0902` | `OS_GET_ENV` | value of a variable |
| `0x0903` | `OS_SET_ENV` | set a variable |
| `0x0904` | `OS_ENV_KEYS` | names of the variables, joined by `\n` |
| `0x0905` | `OS_PLATFORM` | platform name (`pal_platform_name`) |
| `0x0906` | `OS_EXIT` | end the program with a code |
| `0x0907` | `OS_HAS_ENV` | the variable exists |

- The arguments are those that follow `--` on the `kqvm` command line, preceded by the
  program path; `main.c` sets them once (`kqvm_os_set_program_args`) before the workers
  start.
- `OS_EXIT` sets `KQVM_STATUS_HALTED` and `halt_code`, then returns 0 to leave the loop
  ([13.3](13-natives.md#133-the-path-of-a-calln)).
- The environment is the process's, shared by every actor.

## 14.19 `sys`

Range `0x0410`–`0x041E`, `src/native/sys_natives.c`. Stateless. Everything goes through
`pal_sys_*` primitives of the PAL (`pal_posix.c`, `pal_win32.c`).

| id | name | role |
|---|---|---|
| `0x0410` | `SYS_CPU_COUNT` | logical processors |
| `0x0411` | `SYS_TOTAL_MEMORY` | physical memory |
| `0x0412` | `SYS_AVAILABLE_MEMORY` | available memory |
| `0x0413` | `SYS_DISK_TOTAL` | size of the file system of a path |
| `0x0414` | `SYS_DISK_FREE` | free space |
| `0x0415` | `SYS_DISK_USED` | used space |
| `0x0416` | `SYS_USER_NAME` | user name |
| `0x0417` | `SYS_USER_ID` | user identifier |
| `0x0418` | `SYS_HOME_DIR` | home directory |
| `0x0419` | `SYS_HOSTNAME` | host name |
| `0x041A` | `SYS_PROCESS_ID` | pid |
| `0x041B` | `SYS_PAGE_SIZE` | page size |
| `0x041C` | `SYS_LOAD_AVERAGE` | load average over 1, 5, 15 min (`array<float64>`) |
| `0x041D` | `SYS_CPU_TIMES` | CPU time since boot: user, system, idle in ms (`array<int64>`) |
| `0x041E` | `SYS_NET_COUNTERS_ALL` | every network interface in one reading (`array<struct NetCounters>`) |

From `0x0410` to `0x041B`, an unavailable value is `-1` (number) or `""` (string). Memory
follows separate paths in the PAL: `sysctl` and Mach on macOS, `sysconf` and `/proc` on
Linux.

`0x041C`–`0x041E` are not soft: a failure raises `sys.SysException` with the system's
reason as its message (`/proc/net/dev: Permission denied`; on Windows, `the load average
is not available on Windows`), so that an empty network table is an answer, not a failure.
`SYS_NET_COUNTERS_ALL` builds the structs natively, its fields found by name (`name`,
`loopback`, `bytes_received`, `bytes_sent`, `packets_received`, `packets_sent`). The PAL
reads `/proc/loadavg`, `/proc/stat` and `/proc/net/dev` on Linux; `getloadavg`,
`host_statistics(HOST_CPU_LOAD_INFO)` and `sysctl NET_RT_IFLIST2` on macOS;
`GetSystemTimes` and `GetIfTable2` on Windows.

## 14.20 `signal`

Range `0x1101`–`0x1104`, `src/native/signal_natives.c`; the engine is in `runtime.c`
(`kqvm_signal_manager_*`) and the PAL (`pal_signal_*`).

| id | name | role |
|---|---|---|
| `0x1101` | `SIGNAL_NOTIFY` | deliver a signal to an actor (`on_signal`) |
| `0x1102` | `SIGNAL_RESET` | restore the default behaviour |
| `0x1103` | `SIGNAL_RAISE` | send oneself a signal |
| `0x1104` | `SIGNAL_IGNORE` | ignore a signal |

```mermaid
flowchart LR
    OS["system signal"] --> H["kqvm_pal_signal_dispatch<br/>(only sigaction handler, pal_posix.c)"]
    H -->|"write(number)"| P[(self-pipe)]
    P --> T["thread kqvm_signal_manager_run<br/>blocking read"]
    T -->|"target table under mutex"| M["on_signal message<br/>in the actor's mailbox"]
```

- The system handler only does a `write` into the pipe (safe in signal context); the
  real work is done on an ordinary thread.
- `SIGKILL`, `SIGSTOP` and `SIGUSR1` (reserved by the VM) are refused by all four
  functions: they return `false`.
- **The pipe is shut down in two steps**: first close the write end (the reader sees
  end of stream), join the thread, and only then close the read end. Closing both
  before the join creates a race on the read descriptor.

## 14.21 `lang.rtti`

Range `0x0C01`–`0x0C19`, `src/native/rtti_natives.c`. Read-only access to the RTTI
table ([03](03-types-and-rtti.md)); everything is pure.

| id | name | role | id | name | role |
|---|---|---|---|---|---|
| `0x0C01` | `RTTI_TYPE_OF` | **dynamic** type of an instance | `0x0C0E` | `RTTI_METHOD_COUNT` | number of methods |
| `0x0C02` | `RTTI_TYPE_BY_NAME` | type from its name | `0x0C0F` | `RTTI_METHOD_NAME` | name of a method |
| `0x0C03` | `RTTI_NAME` | name of a type | `0x0C10` | `RTTI_METHOD_SIGNATURE` | `FUNCTION` type of the method |
| `0x0C04` | `RTTI_KIND` | kind | `0x0C11` | `RTTI_METHOD_IS_STATIC` | static method |
| `0x0C05` | `RTTI_SIZE` | size | `0x0C12` | `RTTI_METHOD_IS_VIRTUAL` | virtual method |
| `0x0C06` | `RTTI_HAS_PARENT` | has a parent class | `0x0C13` | `RTTI_METHOD_VISIBILITY` | visibility |
| `0x0C07` | `RTTI_PARENT` | parent class | `0x0C14` | `RTTI_HAS_ELEMENT_TYPE` | has an element type |
| `0x0C08` | `RTTI_IS_DERIVED_FROM` | derives from | `0x0C15` | `RTTI_ELEMENT_TYPE` | element type |
| `0x0C09` | `RTTI_FIELD_COUNT` | number of own fields | `0x0C16` | `RTTI_STACK_TRACE` | current call stack (100 frames at most) |
| `0x0C0A` | `RTTI_FIELD_NAME` | name of a field | `0x0C17` | `RTTI_BUILD_FIELDS` | array of `FieldInfo` |
| `0x0C0B` | `RTTI_FIELD_TYPE_ID` | type of a field | `0x0C18` | `RTTI_BUILD_METHODS` | array of `MethodInfo` |
| `0x0C0C` | `RTTI_FIELD_OFFSET` | offset of a field | `0x0C19` | `RTTI_ALIGN_OF` | alignment |
| `0x0C0D` | `RTTI_FIELD_VISIBILITY` | visibility of a field | | | |

- `TYPE_OF` reads the `type_id` of the object header, not the declared type of the
  slot.
- `KIND` returns `CLASS` for an actor class (the RTTI does not tell them apart) and
  `PRIMITIVE` for a pointer.
- `METHOD_SIGNATURE` returns the identifier of the `FUNCTION` type registered by the
  loader; the parameter and return types of that type are exposed nowhere.
- `BUILD_FIELDS`, `BUILD_METHODS` and `STACK_TRACE` allocate several objects (instances
  created by `kqvm_cpu_new_class_instance`, strings, array).

## 14.22 `serialize`

Range `0x1600`–`0x1603`, `src/native/serialize_natives.c`. Everything is pure.

| id | name | role |
|---|---|---|
| `0x1600` | `SERIALIZE_ENCODE` | object graph → `array<uint8>` |
| `0x1601` | `SERIALIZE_DECODE` | `array<uint8>` → value of the requested type |
| `0x1602` | `SERIALIZE_SCHEMA_HASH` | fingerprint of a type's structure |
| `0x1603` | `SERIALIZE_PEEK_TYPE_NAME` | canonical name of a stream's root type (`""` if it is not a stream) |

```
header : MAGIC u32 (0x4B515A31) | VERSION u32 (1) | type table | payload
table  : count u16, then per type: length u16, UTF-8 canonical name, SCHEMA_HASH u64
         (entry 0 the root, then each class met as a dynamic type)

primitive            fixed-width value
string               presence u8, then length u32 + UTF-8 bytes
struct/tuple         fields inline
variant              tag u32 then the arm
class                u8: 0 null | 1 new → index u16 in the table + fields | 2 already seen → id u32
array                presence u8, then length u32 + elements
```

- Little-endian, with no RTTI number: a stream can be read back by another program
  that has the same types, on another machine, by the other VM.
- `SERIALIZE_DECODE` checks the header and the whole table before decoding, and throws
  a `serialize.SerializeException` with a message
  (`kqvm_cpu_throw_exception_with_message`): `the schema of 'A' differs here`,
  `type 'A' is not known here`… A root of a class derived from `T` is accepted.
- Walking the fields of a class follows `kqvm_rtti_own_field_offset`: an embedded parent
  has no vtable slot of its own, and a field advances by
  `kqvm_rtti_field_storage_size`.
- Memo ids are implicit (same walk order at encoding and decoding): cycles and sharing
  are preserved.
- A pointer, actor, future or function makes the whole call fail (empty or null
  result).
- **The decoder suspends collections** (`gc_suspended`) while it creates objects not
  yet linked; an allocation failure is then reported at the end so that the call is
  replayed after compaction.
- A by-value composite that fails to decode returns a zeroed buffer, never address 0.
- For an enum, the fingerprint mixes only the kind and the name: the RTTI does not keep
  the name/value pairs.

## 14.23 `lang.gc`

Range `0x0D01`–`0x0D08`, `src/native/gc_natives.c`. A facade over the collector
([11](11-garbage-collector.md), [12](12-compaction.md)), with no state of its own.

| id | name | role |
|---|---|---|
| `0x0D01` | `GC_COLLECT` | full collection; objects freed |
| `0x0D02` | `GC_COLLECT_GEN` | collection of one generation (0, 1, 2); other value: nothing, 0 |
| `0x0D03` | `GC_COMPACT` | compaction; bytes moved |
| `0x0D04` | `GC_STATS` | 14 fields joined by `\|` |
| `0x0D05` | `GC_ENABLE` | re-enable automatic collections |
| `0x0D06` | `GC_DISABLE` | turn off automatic collections |
| `0x0D07` | `GC_IS_ENABLED` | state of automatic collections |
| `0x0D08` | `GC_SET_YOUNG_THRESHOLD` | set the young threshold |

- `GC_STATS`: `total_allocated | total_freed | currently_used | allocation_count |
  gc_young_count | gc_mature_count | gc_old_count | gc_full_count | gc_time_total |
  compaction_count | objects_young | objects_mature | objects_old | total_objects`.
  `currently_used` and `total_objects` are computed at the call. The order is the one
  `gc.kq` reads back.
- A refused `GC_COMPACT` (nested call, collections suspended) still counts in
  `compaction_count` and returns 0.
- `GC_DISABLE` only turns off threshold triggering, not the collections that prevent
  heap exhaustion.

## 14.24 `regex`

Range `0x1301`–`0x1308`, `src/native/regex_natives.c`. Dependency: **PCRE2** (8-bit).
State: the table of compiled patterns.

| id | name | role |
|---|---|---|
| `0x1301` | `regex_compile` | compile a pattern; handle, `-1` if invalid |
| `0x1302` | `regex_match` | the pattern matches |
| `0x1303` | `regex_find` | position of the next match |
| `0x1304` | `regex_replace` | replace according to a template |
| `0x1305` | `regex_split` | split |
| `0x1306` | `regex_free` | free a pattern |
| `0x1307` | `regex_group_count` | number of groups |
| `0x1308` | `regex_group_index` | index of a named group |

- Compiled with `PCRE2_UTF` **and** `PCRE2_UCP`: `\d`, `\w`, `\b` recognise non-ASCII
  digits and letters.
- PCRE2 counts in bytes, Koloq in code points: every returned position goes through
  `kqvm_utf8_codepoint_count`, and the start position through `kqvm_utf8_byte_offset`.
- `regex_replace` does not use `pcre2_substitute`: the template (`\1`, `\g<name>`,
  `\g<1>`, `\\`) is expanded in C over a loop of `pcre2_match`. A malformed template
  returns the text unchanged.
- `regex_split` inserts the captured groups between the pieces (`""` for a group that
  did not participate).
- PCRE2 accepts a few constructs (`(*ACCEPT)` verbs, conditional groups): such a
  pattern compiles instead of failing.
- A compiled pattern is immutable: the mutex guards only insertion and removal; a
  search reads the table without a lock and allocates its match data on each call.
- Pure: everything except `compile` and `free`.

## 14.25 `crypto`, `crypto.kdf`, `crypto.cipher`, `crypto.sign`, `crypto.pkey`, `crypto.x509`

Dependencies: **OpenSSL 3.x**; **BLAKE3** vendored in `third_party/blake3` (absent from
OpenSSL). The whole result is computed in a C buffer then copied into **one**
allocation. Failure: empty array or string; `-1` for a verification that could not be
attempted (0 = signature checked and wrong).

**Core**, `0x0F01`–`0x0F0D`, `src/native/crypto_natives.c`. State: the table of hash
streams (the mutex covers the whole call, since `update` modifies the state).

| id | name | role |
|---|---|---|
| `0x0F01` | `crypto_sha256` | SHA-256 |
| `0x0F02` | `crypto_sha512` | SHA-512 |
| `0x0F03` | `crypto_hmac` | HMAC |
| `0x0F04` | `crypto_random_bytes` | random bytes (CSPRNG) |
| `0x0F05` | `crypto_hash_init` | open a stream; `-1` on failure |
| `0x0F06` | `crypto_hash_update` | add bytes |
| `0x0F07` | `crypto_hash_finish` | digest of the stream |
| `0x0F08` | `crypto_sha3_256` | SHA3-256 |
| `0x0F09` | `crypto_blake3` | BLAKE3 |
| `0x0F0A` | `crypto_ct_eq` | constant-time comparison |
| `0x0F0B` | `crypto_sha1` | SHA-1 (interoperability) |
| `0x0F0C` | `crypto_random_int` | random integer |
| `0x0F0D` | `crypto_hash_bind` | registers a `Hasher` (`owner`, `handle`) with the finalizers: its state is freed with it ([11.5 bis](11-garbage-collector.md#115-bis-finalizers-native-state-freed-with-its-object)) |

**Derivation, encryption, signature**, `0x0F20`–`0x0F46`,
`src/native/crypto_adv_natives.c`, stateless.

| id | name | role |
|---|---|---|
| `0x0F20` | `crypto_kdf_argon2id` | Argon2id |
| `0x0F21` | `crypto_kdf_pbkdf2` | PBKDF2 |
| `0x0F22` | `crypto_kdf_scrypt` | scrypt |
| `0x0F23` | `crypto_kdf_hkdf` | HKDF |
| `0x0F30` | `crypto_cipher_aead_seal` | AEAD encryption |
| `0x0F31` | `crypto_cipher_aead_open` | AEAD decryption |
| `0x0F40` | `crypto_sign_ed25519_keypair` | Ed25519 key pair |
| `0x0F41` | `crypto_sign_ed25519_pubkey` | public key of an Ed25519 private key |
| `0x0F42` | `crypto_sign_ed25519_sign` | sign |
| `0x0F43` | `crypto_sign_ed25519_verify` | verify |
| `0x0F44` | `crypto_sign_x25519_keypair` | X25519 key pair |
| `0x0F45` | `crypto_sign_x25519_pubkey` | X25519 public key |
| `0x0F46` | `crypto_sign_x25519_exchange` | X25519 key exchange |

**Asymmetric keys and certificates**, `0x0F50`–`0x0F63`,
`src/native/crypto_pkey_natives.c`, stateless.

| id | name | role |
|---|---|---|
| `0x0F50` | `crypto_pkey_rsa_generate` | generate an RSA key |
| `0x0F51` | `crypto_pkey_ec_generate` | generate an EC key |
| `0x0F52` | `crypto_pkey_public_from_private` | public key of a private key |
| `0x0F53` | `crypto_pkey_inspect` | describe a key |
| `0x0F54` | `crypto_pkey_rsa_sign` | sign (RSA) |
| `0x0F55` | `crypto_pkey_rsa_verify` | verify (RSA) |
| `0x0F56` | `crypto_pkey_ec_sign` | sign (ECDSA) |
| `0x0F57` | `crypto_pkey_ec_verify` | verify (ECDSA) |
| `0x0F58` | `crypto_pkey_ecdh` | ECDH exchange |
| `0x0F60` | `crypto_x509_parse` | describe a certificate (`key=value` per line) |
| `0x0F61` | `crypto_x509_to_der` | certificate as DER |
| `0x0F62` | `crypto_x509_public_key` | public key of a certificate |
| `0x0F63` | `crypto_x509_check_issued` | a certificate was issued by another |

- Exchange format: private key as PKCS#8 DER, public key as SPKI DER, ECDSA signature
  as DER; a certificate is accepted as DER or PEM.
- **Argon2id comes from OpenSSL** (`EVP_KDF_fetch("ARGON2ID")`): an OpenSSL without
  this provider returns an empty result, and `crypto.kq` throws an exception.
- `crypto_x509_parse` produces lines whose spelling is frozen by the conformance
  programs; `kqvm_crypto_x509_describe` shares it with `TLS_GET_PEER_CERT`, so that they
  do not diverge.

## 14.26 `net.socket`

Range `0x0E01` and `0x0E10`–`0x0E2A`, `src/native/net_natives.c`. BSD sockets,
through the PAL (`pal_socket_*`, `pal_net_resolve`); a socket is a `pal_socket_t`,
pointer-sized on Windows. State: the socket table (`kqvm_net_module_destroy` closes
those that remain).

| id | name | role |
|---|---|---|
| `0x0E01` | `NET_RESOLVE` | DNS resolution, **blocking** |
| `0x0E10` | `NET_SOCKET_CREATE` | create a TCP or UDP socket |
| `0x0E11` | `NET_SOCKET_BIND` | bind to an address |
| `0x0E12` | `NET_SOCKET_LISTEN` | listen |
| `0x0E13` | `NET_SOCKET_ACCEPT` | accept a connection, **reactor** |
| `0x0E14` | `NET_SOCKET_CONNECT` | connect, **reactor** |
| `0x0E15` | `NET_SOCKET_SEND` | send, **reactor** |
| `0x0E16` | `NET_SOCKET_RECV` | receive, **reactor** |
| `0x0E17` | `NET_SOCKET_SETOPT` | socket option |
| `0x0E18` | `NET_SOCKET_CLOSE` | close |
| `0x0E19` | `NET_SOCKET_SET_BLOCKING` | blocking or non-blocking mode |
| `0x0E1A` | `NET_SOCKET_SET_TIMEOUT` | timeout |
| `0x0E1B` | `NET_SOCKET_RECV_FAILED` | the last `recv` failed (and did not reach end of stream) |
| `0x0E1C` | `NET_SOCKET_SENDTO` | send a datagram, **reactor** |
| `0x0E1D` | `NET_SOCKET_RECVFROM` | receive a datagram, **reactor** |
| `0x0E1E` | `NET_SOCKET_RECVFROM_IP` | address of the sender of the last datagram |
| `0x0E1F` | `NET_SOCKET_RECVFROM_PORT` | port of that sender |
| `0x0E20` | `NET_SOCKET_LOCAL_PORT` | local port (`getsockname`: the one the system chose for a `bind` to port 0); 0 if the socket is unknown or not bound |
| `0x0E21` | `NET_SOCKET_PEER_IDENTITY` | who is at the other end of a local socket: `<user>|<pid>` |
| `0x0E22` | `NET_SOCKET_SET_INHERITABLE` | whether a child process inherits the socket |
| `0x0E23` | `NET_SOCKET_HANDLE_TEXT` | the socket's handle as text, for a child |
| `0x0E24` | `NET_SOCKET_FROM_TEXT` | a socket from an inherited handle's text |
| `0x0E25` | `NET_SOCKET_SEND_SOCKET` | send a socket over a local socket |
| `0x0E26` | `NET_SOCKET_RECV_SOCKET` | receive a socket over a local socket, **reactor** |
| `0x0E27` | `NET_SOCKET_FAMILY` | the socket's family (`AddressFamily`'s ordinal) |
| `0x0E28` | `NET_SOCKET_IO_STATE` | whether the last call would have waited, and the blocking mode |
| `0x0E29` | `NET_SOCKET_PEEK` | the bytes waiting, left for the next receive (`MSG_PEEK`), **reactor** |
| `0x0E2A` | `NET_SOCKET_PEER_ADDR` | the connected peer's address (`getpeername`): its port, a bar, its IP; empty when it cannot be read |

- Nine blocking natives (`RESOLVE` and eight of `net.socket`), all because they wait on
  the network for an unbounded time and a worker is shared between actors.
- `kqvm_net_socket_fd` (returns `PAL_SOCKET_INVALID` for an unknown or closed handle) and
  `kqvm_net_socket_drop` are the two entry points through which `net.tls` reaches this
  table.

## 14.27 `net.tls`

Range `0x1A01`–`0x1A1B`, `src/native/tls_natives.c`. Dependencies: OpenSSL, and
`net.socket`. State: two tables (contexts, sessions).

| id | name | role |
|---|---|---|
| `0x1A01` | `TLS_CONTEXT_CREATE` | create a context |
| `0x1A02` | `TLS_CONTEXT_SET_VERIFY` | peer verification mode |
| `0x1A03` | `TLS_CONTEXT_LOAD_CA` | load authorities |
| `0x1A04` | `TLS_CONTEXT_LOAD_CERT` | load certificate and key |
| `0x1A05` | `TLS_CONTEXT_SET_ALPN` | ALPN protocols |
| `0x1A06` | `TLS_CONTEXT_SET_CIPHERS` | cipher suites |
| `0x1A07` | `TLS_WRAP_SOCKET` | wrap a `net.socket` socket |
| `0x1A08` | `TLS_HANDSHAKE` | handshake, **reactor** |
| `0x1A09` | `TLS_SEND` | send, **reactor** |
| `0x1A0A` | `TLS_RECV` | receive, **reactor** |
| `0x1A0B` | `TLS_GET_PEER_CERT` | description of the peer's certificate |
| `0x1A0C` | `TLS_GET_ALPN` | negotiated protocol |
| `0x1A0D` | `TLS_GET_CIPHER` | negotiated suite |
| `0x1A0E` | `TLS_GET_VERSION` | negotiated version |
| `0x1A0F` | `TLS_SHUTDOWN` | TLS shutdown, **reactor** |
| `0x1A10` | `TLS_CLOSE` | free the session |
| `0x1A11` | `TLS_RECV_FAILED` | the last `recv` failed |
| `0x1A12` | `TLS_CONTEXT_SET_MIN_VERSION` | minimum version |
| `0x1A13` | `TLS_CONTEXT_CREATE_WITHOUT_ROOTS` | client context trusting only the anchors added to it |
| `0x1A14` | `TLS_CONTEXT_ADD_ANCHORS_PEM` | add PEM certificates as trusted authorities |
| `0x1A15` | `TLS_CONTEXT_USE_PEM` | the context's own certificate chain and key, from PEM bytes |
| `0x1A16` | `TLS_GET_PEER_CERT_DER` | the peer's certificate in DER |
| `0x1A17` | `TLS_IO_STATE` | whether the last call would have waited, and for what |
| `0x1A18` | `TLS_RECV_TEXT` | receive bytes that never end inside a UTF-8 character, **reactor** |
| `0x1A19` | `TLS_CONTEXT_ADD_CRL` | add a revocation list |
| `0x1A1A` | `TLS_CONTEXT_SET_CRL_CHECK` | revocation check: none, leaf or chain |
| `0x1A1B` | `TLS_VERIFY_ERROR` | why the peer's certificate was refused |

- `TLS_WRAP_SOCKET` receives the `net.socket` **handle**, not a descriptor. When the TLS
  layer closes the descriptor, it empties the entry with `kqvm_net_socket_drop`:
  otherwise `net.socket` would close a second time a number the process may have
  reassigned.
- `kqvm_tls_module_destroy` frees sessions and contexts, but does not close the sockets:
  they belong to `net.socket`.

## 14.28 `lang.ffi`

Range `0x1701`–`0x170D` (`0x1707` unassigned), `src/native/ffi_natives.c`.
Dependencies: `dlopen`/`dlsym` and **libffi**. State: the library table (`destroy`
closes everything).

| id | name | role |
|---|---|---|
| `0x1701` | `FFI_LOAD` | load a shared library; handle, `-1` on failure |
| `0x1702` | `FFI_IS_AVAILABLE` | the named library is allowed and loads (opened then closed again) |
| `0x1703` | `FFI_CLOSE` | unload |
| `0x1704` | `FFI_HAS` | the symbol exists |
| `0x1705` | `FFI_SYMBOL` | address of a symbol, 0 if absent |
| `0x1706` | `FFI_CALL` | call with converted arguments; returns a `CValue` |
| `0x1708` | `FFI_MARSHAL_STRUCT` | Koloq struct → C memory |
| `0x1709` | `FFI_UNMARSHAL_STRUCT` | C memory → Koloq struct |
| `0x170A` | `FFI_MARSHAL_ARRAY` | Koloq array → C array |
| `0x170B` | `FFI_UNMARSHAL_ARRAY` | C array → Koloq array |
| `0x170C` | `FFI_CALLBACK` | Koloq function exposed as a C function pointer |
| `0x170D` | `FFI_READ_BYTES` | read `length` bytes at a C address |

- **Allow list.** If the environment variable `KOLOQ_FFI_ALLOWLIST` is set and not
  empty, `FFI_LOAD` and `FFI_IS_AVAILABLE` accept only the names it lists (separated by
  commas, compared as the program passes them). Not set: everything is allowed.
- **Logical name.** `load("m")` must find libm, like Python's
  `ctypes.util.find_library` (`kqvm_ffi_open_logical`). A name that contains a separator
  is a path, taken as is. Otherwise, the system's patterns are tried in order
  (`pal_dynlib_name_patterns`: `lib%s.dylib`, `%s.dylib`, `lib%s.so`, `%s.so`, `%s` on
  macOS; `lib%s.so`, `%s.so`, `%s` on Linux; `%s.dll`, `lib%s.dll`, `%s` on Windows),
  then **the name under which the system installed it** (`pal_dynlib_open_installed`).
  Linux installs a library only under its versioned soname (`libm.so.6`,
  `libsqlite3.so.0`): the bare `.so` comes with the `-dev` package, and libm's is an ld
  script that `dlopen` refuses. The function therefore walks the dynamic loader's
  directories in its order (`LD_LIBRARY_PATH`, then `/etc/ld.so.conf` and its
  `include`s, then `/lib`, `/usr/lib`, `/lib64`, `/usr/lib64`) and opens
  `lib<name>.so.<N>` there: the soname itself (the fewest parts), then the highest
  major version. It returns NULL on macOS and Windows, whose patterns are enough.
- A failed call returns a `CValue` whose `_ctype` is `-1`.
- **Allocation order**: a `CValue` is written into the reply slot before its `string`
  field is allocated (`kqvm_ffi_write_cvalue`). `FFI_UNMARSHAL_STRUCT` builds the struct
  in a heap block that it first stores in its reply slot under the `OBJREF` tag,
  because filling a `string` field allocates; the final value replaces this temporary
  root once all the fields are written ([13.5](13-natives.md#135-writing-a-new-native)).
- A callback (libffi closure) runs the Koloq body through `kqvm_nested_call_hook`
  ([13.8](13-natives.md#138-calling-koloq-code-from-a-native)), on the CPU that created it. A fault or an exception in
  the body is cleared (the CPU goes back to `RUNNING`) and the callback returns a null
  value: no Koloq frame waits for it on the other side of the C code. **Called from a
  thread other than the one that created it, it is refused**: it writes a message to
  stderr and returns a null value, because a `kqvm_cpu_t` cannot be shared between
  threads.

## 14.29 `lang.dynlib` and `lang.reflect`

Facades over the `.kqd` loader and over the nested call. How they work is described in
[chapter 17](17-libraries.md).

**`lang.dynlib`**, `0x1201`–`0x1208`, `src/native/dynlib_natives.c`.

| id | name | role |
|---|---|---|
| `0x1201` | `DYNLIB_LOAD` | load a `.kqd` (init included); handle, `-1` on failure |
| `0x1202` | `DYNLIB_IS_LOADED` | loaded under this name |
| `0x1203` | `DYNLIB_NAME` | name |
| `0x1204` | `DYNLIB_PATH` | path |
| `0x1205` | `DYNLIB_EXPORTS` | array of `Export(name, kind)` |
| `0x1206` | `DYNLIB_HAS` | the symbol is exported |
| `0x1207` | `DYNLIB_TYPE_BY_NAME` | exported type; `MAX_UINT64` if unknown |
| `0x1208` | `DYNLIB_UNLOAD` | unload (fini included); `true` if really unloaded |

`LOAD` and `UNLOAD` go through `kqvm_cpu_dynlib_open` and `kqvm_cpu_dynlib_close`
(`runtime.c`), the paths through which `src/main.c` loads the dependencies of an
executable (`kqvm_bind_libraries`).

**`lang.reflect`**, `0x1501`–`0x1511` (`0x1503` absent), `src/native/reflect_natives.c`.

| id | name | role |
|---|---|---|
| `0x1501` | `REFLECT_BOX` | value → `Any` |
| `0x1502` | `REFLECT_UNBOX` | `Any` → value |
| `0x1504` | `REFLECT_TO_STRING` | text of an `Any` |
| `0x1505` | `REFLECT_GET_FIELD` | read a field by name |
| `0x1506` | `REFLECT_SET_FIELD` | write a field by name |
| `0x1507` | `REFLECT_HAS_FIELD` | the field exists |
| `0x1508` | `REFLECT_INVOKE` | call a method by name |
| `0x1509` | `REFLECT_INVOKE_VOID` | same, without a result |
| `0x150A` | `REFLECT_HAS_METHOD` | the method exists |
| `0x150B` | `REFLECT_CALL` | call a function by name |
| `0x150C` | `REFLECT_CALL_VOID` | same, without a result |
| `0x150D` | `REFLECT_HAS_FUNCTION` | the function exists |
| `0x150E` | `REFLECT_GET_GLOBAL` | read a global by name |
| `0x150F` | `REFLECT_SET_GLOBAL` | write a global by name |
| `0x1510` | `REFLECT_CREATE` | instantiate a type (vtable installed, constructor called) |
| `0x1511` | `REFLECT_GLOBAL_TYPE_BY_NAME` | identifier, in the program, of a named type |

- Resolution by **name and number of arguments**, never by argument type.
- Failure: an `Any` whose `_addr` is `MAX_UINT64`, or `false`.
- `INVOKE`, `CALL` and `CREATE` run Koloq code (`kqvm_nested_find_hook` then
  `kqvm_nested_call_hook`, [13.8](13-natives.md#138-calling-koloq-code-from-a-native)): never pure, and compaction is
  refused under them.
- Each intermediate result is stored in the reply slot, under the `OBJREF` tag, before
  the next allocation (the instance created by `CREATE`, the value returned by
  `INVOKE` before its `Any` is allocated).

## 14.30 `net.link`

Range `0x1D01`–`0x1D18`, `src/native/link_natives.c`, over `src/core/link.c` (the links) and
`src/core/rt_remote.c` (the identities). Class `process` of the mask (`kqvm.md` 7.1); an isolated
copy refuses the whole family. Only in a node: `kqvm --host` with its identity (`--node`), or a
participant, a program that gave itself one (`LINK_PARTICIPATE`); elsewhere `LINK_ADOPT`,
`LINK_BIND`, `LINK_REMOTE` and `LINK_MOVED` refuse.

| id | name | role |
|---|---|---|
| `0x1D01` | `LINK_ADOPT` | `(peer, control, data, tls) -> int64`: the two connections taken out of `net.socket`'s or `net.tls`'s table, the handshake made on a background thread; the link's handle, open or refused, `0` when nothing could be kept |
| `0x1D02` | `LINK_IS_OPEN` | `(h) -> bool` |
| `0x1D03` | `LINK_PEER` | `(h) -> string`: the peer's identity |
| `0x1D04` | `LINK_REASON` | `(h) -> string`: why it is refused or lost |
| `0x1D05` | `LINK_STATUS` | `(h) -> int32`: open, refused or lost |
| `0x1D06` | `LINK_CLOSE` | `(h) -> bool`: whether it was open |
| `0x1D07` | `LINK_WATCH` | `(h) -> bool`: the calling actor told when the link is lost |
| `0x1D08` | `LINK_IS_NODE` | `() -> bool`: a node or a participant |
| `0x1D09` | `LINK_BIND` | `(actor, url, epoch, since) -> int32`: `0` bound; `1` not a node; `2` the actor nil or not of this node; `3` the identity empty or too long; `4` another actor bound to it; `5` out of memory; `6` `since` > `epoch` |
| `0x1D0A` | `LINK_UNBIND` | `(url) -> bool`: whether an actor was bound to it |
| `0x1D0B` | `LINK_REMOTE` | `<I>(h, url, epoch, probe) -> I`: a reference typed by the contract `I`, the actor bound here or its proxy; throws `LinkException` |
| `0x1D0C` | `LINK_MOVED` | `(url, node) -> int32`: `0` noted; `1` not a node; `3` the identity empty or too long; `5` out of memory; `7` the node empty or too long; `8` the node is this one |
| `0x1D0D` | `LINK_DECLARE_LOST` | `(node, cause) -> int32`: `0` declared; `1` not a node; `5` out of memory; `7` the node empty or too long; `8` the node is this one |
| `0x1D0E` | `LINK_PARTICIPATE` | `(name) -> int32`: `0` the program holds links under `name` from now on; `1` a participant already; `2` `--node` gave it another identity; `3` the name empty, holding a NUL or a U+001F, or longer than 255 bytes |
| `0x1D0F` | `LINK_IDENTITY` | `(package, namespace) -> int32`: what this program writes as the package and the namespace of its messages' caller, once; `0` given; `1` given already; `3` a part longer than 255 bytes, or holding a NUL or a U+001F |
| `0x1D10` | `LINK_REMOTE_RAISING` | `<I, E>(h, url, epoch, probe, raises) -> I`: as `LINK_REMOTE`, and a call through the proxy whose actor cannot be reached raises `E`, a class from `ActorUnreachableException`; the first class given for a proxy stays; throws `LinkException`, also when `E` is not from `ActorUnreachableException` |
| `0x1D11` | `LINK_HOLD` | `(reference) -> int32`: the reference marked as held for the calling actor, told by its `__on_held(notice)`; the first holder of a proxy stays while it lives; `0` marked, or an actor of this node; `1` not a node; `2` the reference nil or forgotten, no `__on_held`, or out of memory |
| `0x1D12` | `LINK_HELD_TEXT` | `(notice, what) -> string`: what the notice of an identity held says, its URL (`what` `0`) or the node its reference went to (`1`); `""` for a notice unknown |
| `0x1D13` | `LINK_HELD_EPOCH` | `(notice) -> uint64`: the epoch of the identity the notice names, and the notice given back (read last); `0` for a notice unknown |
| `0x1D14` | `LINK_DELIVER` | `(url, h, epoch) -> int64`: the calls held for `url` sent by the link `h`, in order, for the actor at `epoch`, and its references held going there; how many are still held; `-1` not a node; `-2` the link not open; `-3` the identity empty or too long |
| `0x1D15` | `LINK_FAIL` | `(url, reason) -> int64`: the calls held for `url` failed, as unreachable (`1`), as a stale reference (`2`), because the actor's factory failed (`3`) or because no node accepts it (`4`; both raise as `1`, their `detail` says why); how many; `-1` not a node; `-3` the identity empty or too long; `-4` another reason |
| `0x1D16` | `LINK_DELIVER_LOCAL` | `(url, actor, epoch) -> int64`: the calls held for `url` sent, in order, to `actor`, an actor of this node bound to `url`, by the node's own loopback (`KQVM_REMOTE_LOOPBACK`, `rt_remote.c`: the frames of the link a node has to itself, read by a thread of its own), and its references held going there; how many are still held (the actor's mailbox full keeps the rest); `-1` not a node; `-3` the identity empty or too long; `-5` the actor nil, stopped or not of this node; `-6` the actor not bound to `url` |
| `0x1D17` | `LINK_SET_HELD_LIMIT` | `(bytes) -> int32`: the bound of the calls held for a node, from now on; `0` set; `1` not a node; `2` `bytes` 0 or less |
| `0x1D18` | `LINK_HELD_LIMIT` | `() -> int64`: that bound (the link queue's until set); `-1` not a node |

- `LINK_PARTICIPATE` claims the state by a compare-and-swap (`kqvm_link_participate`,
  `src/core/link.c`): two actors that call it at once, one wins, the other is told `1`. The
  identity is written before the state is published, so that `kqvm_link_is_participant` read
  as true implies the identity is set. A participant does not stop an actor alone when it
  fails (`actor_registry.fatal_stops_actor`, which `--host` sets): the program keeps its own
  rule.

## 14.31 `lang.vm`

Range `0x1F01`–`0x1F04`, `src/native/vm_natives.c`. Reads only; class `process` of the mask
(`kqvm.md` 7.1), as the administration of the actors.

| id | name | role |
|---|---|---|
| `0x1F01` | `VM_METRICS` | the program's heaps, collections, actors and mailboxes, then the process's links: 23 fields joined by `\|` |
| `0x1F02` | `VM_OWN` | the same 23 fields for the calling actor alone (`kqvm_vm_metrics_own`), the 14 of the links at 0 |
| `0x1F03` | `VM_PACKAGE` | the program's package, `name\nversion` of its first `package_data` record; `""` without one |
| `0x1F04` | `VM_BUS_NAMES` | the names the program declares on the bus, a line `name\tkind\tcontract,...` each, joined by `\n`, from its `bus_data` record; `""` without one |

- `VM_METRICS`: `heap_size | heap_used | gc_count | gc_time_total | gc_pause_max | actors |
  heaps_held | mailbox_total | mailbox_max`, the order `vm.kq` reads back; the two durations
  in seconds. `kqvm_vm_metrics_collect` (`src/core/rt_admin.c`) adds up the root's heap and
  each actor's, every actor read under its `mailbox_mutex` after a copy of the registry's
  list (the order of `heaps_held`'s reader).
- Then the links, 14 fields added at the end (a reader of the first nine ignores them),
  each counted since the start of the process: `link_sent | link_received |
  link_refused_right | link_refused_expired | link_refused_mailbox_full |
  link_refused_unknown_method | link_refused_too_large | link_refused_unreadable |
  link_refused_stale | link_refused_frozen_full | link_expired_dropped | link_late_dropped |
  link_opened | link_lost`. `kqvm_link_counts` (`src/core/link.c`) gives the frames queued by
  `kqvm_link_post` (sent) and given out whole on a data lane (received), the `REFUSAL`s
  `kqvm_link_send` wrote, by their reason (`frames.md`, 1 to 8: the refusals this node sent),
  the links held after both handshakes and those lost or closed, once each;
  `kqvm_remote_expired_dropped` and `kqvm_remote_late_dropped` the two drops
  (`src/core/rt_remote.c`).
- A collection is one stop of its heap (`kqvm_gc_stats_t.pause_*`, `src/gc/trace.c`): a young
  collection that goes on into the mature and old generations counts once, timed from its
  start to its end. An actor whose heap is given back keeps its statistics
  (`released_stats`): `gc_count` and `gc_time_total` never go down.
- `VM_PACKAGE` and `VM_BUS_NAMES` read what the loader kept of the program's metadata section
  (`kqvm_program_t.package_text`, `bus_text`, `src/core/program.c`; `kqx.md` §10), from the
  program, module 0, whatever module calls them.
## 14.32 `metrics`

Range `0x2001`–`0x200A`, `src/native/metrics_natives.c`. Class `service` of the mask
(`kqvm.md` 7.1), as `log`. The store of the whole process: the families (a name, a kind, its
help, its label names, a histogram's bounds) and their series (the label values and the
value). It lives outside every heap, so that every actor updates the same series: Koloq
holds only the number of a family or a series, plain data. One `pal_mutex_t`, made by the
first call (a compare-and-swap: two actors may race, the loser frees its own), guards the
whole store. Nothing is freed before the process ends: the store holds 4096 families and
65536 series.

| id | name | role |
|---|---|---|
| `0x2001` | `METRICS_REGISTER` | `(name, kind, help, label_names, bounds) -> int64`: the family, made if new; `-1` the name taken by another kind, other labels or other bounds, `-2` the store full |
| `0x2002` | `METRICS_SERIES` | `(family, label_values) -> int64`: the series, made if new; `-4` not one value per label |
| `0x2003` | `METRICS_ADD` | `(series, delta)`: a counter's or a gauge's value plus `delta` |
| `0x2004` | `METRICS_SET` | `(series, value)` |
| `0x2005` | `METRICS_OBSERVE` | `(series, value)`: a histogram's bucket, sum and count |
| `0x2006` | `METRICS_VALUE` | `(series) -> float64`: the value; a histogram's count |
| `0x2007` | `METRICS_TEXT` | `() -> string`: every family in the text exposition format 0.0.4 |
| `0x2008` | `HEALTH_SET` | `(probe, component, ok, reason)`: probe 0 readiness, 1 liveness; the last state set holds |
| `0x2009` | `HEALTH_REPORT` | `(probe) -> string`: one line per component, `1`/`0`, tab, component, tab, reason |
| `0x200A` | `METRICS_FIND` | `(name) -> int64`: the family `name`, `-1` when none; makes nothing (`text()` asks whether `register_vm` was called) |

- The names, label names and bounds are checked by `metrics.kq` before they come here; the C
  side trusts them. A series number no series has is ignored.
- `METRICS_TEXT` writes the families in the order they were registered, the series in the
  order they were made; a whole number under 2^53 in full, another in the shortest form that
  reads back the same. A histogram's buckets are kept per bound and cumulated when written.

## 14.33 Invariants to preserve

- **A published identifier never changes and is never reused**: an identifier without
  a native (`0x1707`, `0x0010`, `0x0204`) stays a hole.
- **A native added on the C side carries the identifier and the name from
  `natives.kq`**: the compiler emits the catalogue's identifier, without renumbering.
- **The `root` and `actor` natives have no module flag**, because the compiler emits
  them without the program importing anything.
- **Language equality (`ROOT_EQUALS`, `ROOT_ARRAY_INDEX_OF`) stays distinct from the
  `eq` instruction**: `EQR` compares references by address (strings by their text),
  `==` on arrays, structs or tuples compares contents.
- **A new native of a stateful module takes the module's mutex**: calls come from
  several workers.
- **Handle tables do not reuse their indices.** Reusing an index would make a stale
  handle act on a newer resource.
- **The order of `root_map_keys` and the format of joined strings (`|`, `\n`, `\t`) are
  contracts with the `.kq` modules** that split them: changing them on the C side
  requires changing the `.kq` module in the same change.
- **The Unicode tables and `unicode_names.dat` are generated**: regenerate them with
  `tools/gen_unicode_tables.py`, do not edit them. The version expected by
  `unicode_names.c` and the one `UNICODE_VERSION` returns stay identical.
- **A native contains no platform `#ifdef`**: whatever depends on the system is a PAL
  primitive, implemented in `pal_posix.c` and `pal_win32.c`.
- **A module that depends on an external library stays removable** by its flag, and its
  absence makes its identifiers fault cleanly.
