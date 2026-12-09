# Koloq C99 VM (`kqvm`) — developer documentation

This documentation explains **how the C99 VM works**: its structures, its mechanisms and
the invariants to preserve when you change it. It is written for anyone who has to fix,
understand or extend the VM (`koloq/vm`).

It describes the VM **as it is**: a single view, up to date with the code. The expected
behaviour of a program is defined by the VM's functional specification, the instruction
set and the file formats by `koloq/doc/format/`, the assembler by `koloq/doc/asm/`.

## The VM on one page

```mermaid
flowchart LR
    SRC[".kq"] -->|"kqc"| KQX[".kqx<br/>RTTI, DATA, TEXT, DEBUG"]
    KQX -->|"loader (04)"| ARENA
    subgraph VM["kqvm"]
        ARENA["Arena (02)<br/>globals, heap, stack region"]
        RTTI["Type table (03)<br/>functions, fields (04)"]
        CPU["VM (05-06)<br/>slot windows, 32-bit words,<br/>call stack"]
        GC["Managed memory (10-12)<br/>allocator, collection, compaction"]
        NAT["Natives (13-14)"]
        ACT["Actors (15-16)<br/>one heap and one VM per actor"]
        CPU --> ARENA
        CPU --> RTTI
        CPU --> NAT
        CPU --> ACT
        GC --> ARENA
        GC --> RTTI
    end
    DBG["kqvm-dbg (18)<br/>DAP server"] -.-> CPU
    LIB[".kqd (17)"] -->|"dynamic loading:<br/>one more module"| ARENA
```

Four ideas carry everything else:

1. **A single arena.** Globals, heap and stack region are one buffer; an address is an
   offset into that buffer ([02](02-memory.md)).
2. **Every value carries its type.** A frame slot has a tag; a heap object has a header;
   a memory read takes its type from a table: fields, globals, array header
   ([02](02-memory.md), [03](03-types-and-rtti.md)).
3. **A function runs in a slot window.** Its instructions name slots; a call at `A`
   finds its arguments at `A+1…`, where the callee's window starts; the return address
   lives in the call stack, in C memory. A struct or a tuple by value occupies a tag
   slot followed by its bytes ([05](05-execution.md), [06](06-calls.md)).
4. **The collector reads the roots by their type.** Frame slots, exceptions in flight
   and globals are traced according to their tag or their declaration, and compaction
   rewrites these same references when it moves an object
   ([11](11-garbage-collector.md), [12](12-compaction.md)).

## Vocabulary

| Term | Meaning in these chapters |
|---|---|
| **slot** | a typed 16-byte location of a window (`kqvm_slot_t`): a tag and a value; by extension, any location that holds a value: field, element, global |
| **window** | the `frame_size` consecutive slots of a running function |
| **frame** | a running function: its window, its current word and, for a caller, its `callinfo` entry |
| **`callinfo`** | an entry of the VM's call stack (`kqvm_ci_t`): resume word, caller's window and function, result slot |
| **word** | a 32-bit instruction, or its extension word; a word index is a code address |
| **`K[]`** | the constants of a function |
| **module** | the executable (module 0) or a loaded library, with its tables of functions, fields and imports |
| **function reference** | a value that designates a function of a module: `KQVM_FNREF(module, index)` |
| **tag** | the type identifier a slot or a value carries |
| **reference** | the address of the start of a heap object, carried with its type |
| **address** (`address`) | a raw offset into the arena, without a type: a slot, a global |
| **composite by value** | struct, tuple or variant, stored in place in its slot or its field |
| **root** | a value the collection starts from: a frame slot, an exception in flight, a global, a root held by C code |
| **pin** | forbid compaction to move an object |
| **native** | a C function called by `calln`; it receives its arguments on the native stack, following the runtime's convention |
| **gate** | the VM's verification, `tests/run_verification.sh`; `tests/run_checks.sh` runs it with the native suite and gives the verdict |

## Contents

**I. Foundations**

| # | Chapter | What it covers |
|---|---|---|
| 01 | [Overview](01-overview.md) | what `kqvm` is, code layout, from source to execution, binaries |
| 02 | [Memory and values](02-memory.md) | the single arena, the frame slot, the stack region, the object header, typed memory, the shared globals |
| 03 | [Types and RTTI](03-types-and-rtti.md) | type identifiers, RTTI table, composites by value or by reference |
| 04 | [Loading a program](04-loading.md) | reading a `.kqx`, ABI identity, function and field tables, imports, modules |
| 05 | [Execution](05-execution.md) | the VM's state, the instruction word, the dispatch loop, `K[]`, the opcode families, the safe points |
| 06 | [Calls and frames](06-calls.md) | the window, `callinfo`, the call forms, the return, the natives, function references |

**II. Data and objects**

| # | Chapter | What it covers |
|---|---|---|
| 07 | [Strings and arrays](07-strings-and-arrays.md) | representation, the two array layouts, growth |
| 08 | [Classes and vtables](08-classes.md) | instance layout, multiple inheritance and views, method tables, `callm`/`callb`/`callk` |
| 09 | [Exceptions](09-exceptions.md) | `try` table, raising, unwinding, `finally`, stack trace |

**III. Managed memory**

| # | Chapter | What it covers |
|---|---|---|
| 10 | [Allocator](10-allocator.md) | blocks, free lists, growth in place |
| 11 | [Garbage collector: collection](11-garbage-collector.md) | generations, roots, marking, sweeping |
| 12 | [Garbage collector: compaction](12-compaction.md) | pinning, PLAN, PATCH, MOVE, when it runs |

**IV. Runtime**

| # | Chapter | What it covers |
|---|---|---|
| 13 | [Natives and syscalls](13-natives.md) | `calln` and `syscall`, the natives' convention, blocking natives, nested calls |
| 14 | [Native catalogue](14-native-catalogue.md) | reference, module by module |
| 15 | [Actors: model and messages](15-actors.md) | isolation, sending, reply, scheduling, timers, shutdown |
| 16 | [Actors: supervision](16-supervision.md) | restart, strategies, `onError`, administration, configuration |
| 17 | [Dynamic libraries and reflection](17-libraries.md) | loading a `.kqd` as a module, imports, relocations, `lang.dynlib`, `lang.reflect` |
| 18 | [Debugger `kqvm-dbg`](18-debugger.md) | DAP server, breakpoints, stepping, actors |

**V. Working on the VM**

| # | Chapter | What it covers |
|---|---|---|
| 19 | [Tests and verification](19-tests.md) | unit tests, conformance sweeps, stress binaries, the gate, `run_checks.sh` |

## Where to start

- **Discovering the VM**: 01, 02, 03, 05, 06, in this order.
- **Looking for a subsystem**: each chapter reads on its own and states its prerequisites.

## Conventions of these chapters

Every chapter follows the same plan:

1. **In short**: what the subsystem does, in a few lines.
2. A **Code / Prerequisites** box.
3. The mechanisms, illustrated: Mermaid for flows and sequences, ASCII diagrams for
   memory layouts.
4. **Invariants to preserve**: what a change must not break, and why.
5. Where needed, how to test it.

They state what is true of the code, in the present tense. A chapter does not tell how
the VM was built: no date, no step name, no defect story. A lasting trap becomes an
invariant ("never…, because…"); a limit of the code is stated as a present fact.

Any change to the VM that alters a mechanism described here updates the matching chapter
in the same commit.
