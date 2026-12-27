# RTTI — Koloq Run-Time Type Information Format

This document describes the **Run-Time Type Information** (RTTI) section of the Koloq binary formats. The RTTI section is embedded in `.kqx` executables and `.kqd` dynamic libraries. It carries everything the VM needs besides the code itself: the types, the globals, the functions with their frames, constants and exception tables, and the fields the instructions access.

An object file (`.kqo`) and a static library (`.kqs`) carry no RTTI section: the same tables live in their relocation block ([`kqo.md`](kqo.md) §10), with the type ids and indexes of the unit, and the linker builds the RTTI section from them.

## 1. Overview

The RTTI section is written by the linker and read by the VM, the linker (for a `.kqd` it links against) and the disassembler. It contains:

- a **string pool** shared by all the tables;
- a **type registry**: the user-defined types (structs, classes, actors, enums, variants, tuples, arrays, pointers, function types, ...);
- a table of the **global variables** of `.data` and `.bss`, with their types and offsets;
- a table of the **pool constants**;
- the **functions table**: each function's range of instruction words, its frame, parameters, locals, constants (`K[]`) and `try` clauses;
- the **fields table**: one entry per field access of the code;
- the **tagged blocks** (§9 bis): the **imports block** of an executable that imports functions from dynamic libraries ([`kqx.md`](kqx.md) §8.1), and the **receivers table** of the methods that receive a signal.

All integer values are encoded in **little-endian** byte order. There is no alignment between the tables. The section is written and read by `kqtc.format.rtti` (`toolchain/kqtc/format/rtti/rtti.kq`) and the type registry by `kqtc.format.types`; the C VM reads it in `vm/src/core/loader.c` (string pool, types, globals, pool constants) and `vm/src/core/program.c` (functions, fields, imports).

## 2. RTTI section layout

```text
+----------------------------------+
| Header (16 bytes)                |
+----------------------------------+
| String Pool                      |
+----------------------------------+
| Type Registry                    |
+----------------------------------+
| Globals Table                    |
+----------------------------------+
| Pool Constants Table             |
+----------------------------------+
| Functions Table                  |
+----------------------------------+
| Fields Table                     |
+----------------------------------+
| Tagged Blocks (§9 bis):          |
| IMPT (executable only, when it   |
| imports functions), RCVR         |
+----------------------------------+
```

## 3. Header

| Offset | Size | Field | Description |
|--------|------|-------|-------------|
| 0x00   | 4 bytes | `magic` | ASCII `RTTI` (`0x52545449`) |
| 0x04   | 4 bytes | `globals_count` | Number of entries of the globals table |
| 0x08   | 4 bytes | `functions_count` | Number of entries of the functions table |
| 0x0C   | 4 bytes | `pool_constants_count` | Number of entries of the pool constants table |

The fields table carries its own count (§9).

## 4. String Pool

```text
nb_strings (uint32)
for each string:
    length (uint32)           ; in bytes
    utf8 bytes
```

Every pool of the Koloq formats has this encoding (`kqtc.format.strings.StringPool`): the RTTI section's, the relocation block's and the debug section's of an object, and the string pool of a `.kqd`. A string is named by its index in the pool.

The RTTI string pool holds every name of the section: type names, field, method, parameter and local names, enum value names, global and function names, and, in an executable, the names the imports block uses.

## 5. Type Registry

The type registry follows the string pool. It describes every user-defined type of the program or library. Primitive types are **not** stored in it; they are named by their id directly (§10). User type ids start at `0x100` (`USER_TYPE_ID_START`).

```text
type_count (uint32)
for each type:
    kind (uint8)              ; TypeKind
    type_id (uint32)          ; >= 0x100
    name_idx (uint32)         ; string pool index of the type's name
    payload                   ; by kind, §5.2
```

### 5.1 Type kinds

The `TypeKind` enum (`kqtc.format.types.TypeKind`):

| Value | Kind | Description |
|-------|------|-------------|
| `0` | `PRIMITIVE` | Never stored: a reader refuses it |
| `1` | `TYPEDEF` | Type alias |
| `2` | `ARRAY` | Fixed or dynamic array |
| `3` | `POINTER` | Pointer to another type |
| `4` | `STRUCT` | Structure with named fields |
| `5` | `ENUM` | Enumeration |
| `6` | `TUPLE` | Anonymous tuple |
| `7` | `VARIANT` | Discriminated union |
| `8` | `CLASS` | Class with fields, methods and parents |
| `9` | `FUNCTION` | Function type (a signature) |
| `11` | `EXTERNAL` | A type another module defines, named only |
| `12` | `STRING` | String with a maximum length |
| `13` | `ACTOR` | Actor class (the layout of a class, a distinct kind) |
| `14` | `FUTURE` | `future<T>` handle |
| `15` | `INTERFACE` | Interface: methods and parents (other interfaces), no field; the layout of a class without fields |
| `16` | `ACTOR_INTERFACE` | Actor interface: methods, signals and parents (other actor interfaces) |
| `17` | `STREAM` | `stream<T>` handle, its payload as `FUTURE`'s; the virtual machine reads it as a `FUTURE` (kqvm.md section 13) -- the compiler does not write it yet |
| `18` | `FLAGS_ENUM` | An enum marked `#flags`: its values are sets of its members' bits; its payload as `ENUM`'s |

An unknown kind fails the load: the length of an entry is known only from its kind. Every kind the 1.0 knows is in this table: a kind added later is a change of the ABI identity.

### 5.2 Payloads

All ids are `uint32`; all names are string pool indexes (`uint32`).

#### `TYPEDEF`

```text
base_type_id
```

#### `ARRAY`

```text
element_type_id
size                    ; 0 for a dynamic array
```

An array value is a reference: 8 bytes.

#### `POINTER`, `FUTURE`

```text
element_type_id
```

A pointer and a `future<T>` handle are 8 bytes.

**A native address.** A pointer whose target is the type named `__ffi_native` -- `koloq_ffi___ffi_native` as `lang.ffi` declares it, its `NativeAddress`; a name reserved for it -- holds an address outside the VM's heap: a native library's. The collector does not follow it, the compaction does not move it, a copy -- `clone`, a message to an actor -- copies its 8 bytes as they are, and `serialize` refuses it, naming the field and its class (`` `_addr` of `lang_ffi_NativePtr` is a native address: it is not serialized ``). As an actor reference and a future, it holds a number, not a reference to the heap.

#### `STRING`

```text
max_size
```

A bounded string stores a 4-byte length followed by `max_size` 4-byte code points: `4 + max_size * 4` bytes. The VM reads the entry and does not register it.

#### `STRUCT`

```text
nb_fields
for each field:
    field_name_idx
    field_type_id
```

#### `ENUM`

```text
nb_values
for each value:
    value_name_idx
    value (int32)
```

An enum value is an `int32`: 4 bytes. A `FLAGS_ENUM` has the same payload.

#### `VARIANT`

```text
nb_arms
for each arm:
    tag_value
    arm_type_id
```

A variant's memory layout is a 4-byte discriminator (the arm's tag) followed by the largest arm, 4-aligned. The first tag value is 1 by convention; `0` means the variant is unset.

#### `TUPLE`

```text
nb_elements
for each element:
    element_type_id
```

#### `FUNCTION`

```text
nb_params
for each parameter:
    param_type_id
return_type_id
```

A function value is 8 bytes (a function reference, §8.5).

#### `CLASS` / `ACTOR` / `INTERFACE` / `ACTOR_INTERFACE`

```text
nb_fields
for each field:
    field_name_idx
    field_type_id
    nb_modifiers
    for each modifier:
        modifier (uint32)

nb_methods
for each method:
    method_name_idx
    method_type_id          ; the id of the method's FUNCTION type
    nb_modifiers
    for each modifier:
        modifier (uint32)
    nb_params
    for each parameter:
        param_type_id
    return_type_id

nb_parents
for each parent:
    parent_type_id
```

A method's signature is written inline; no separate `FUNCTION` entry is written for it, and the VM registers `method_type_id` as a function type named after the method. Each parent is a class, an interface, or an `EXTERNAL` placeholder for one: the VM refuses a class with a parent of another kind. An interface has no field (`nb_fields` is 0), and its parents are interfaces of its own kind; a class lists its class parents first, then the interfaces it implements, each placed as a parent (§5.3). A method entry with the modifier `signal` declares a signal: it has no code, its parameters are the signal's and its result `none`, and it takes no slot of the virtual method table (§8.6); the signals of a type are ranked in their order among its method entries.

The modifiers of a field or a method are a list of these values, combined by the VM into one bitmask:

| Value | Modifier |
|-------|----------|
| `1` | `virtual` |
| `2` | `static` |
| `4` | `private` |
| `8` | `public` |
| `16` | `protected` |
| `32` | `signal` (a method entry) |
| `64` | `transient` (a field): left out of a copy, re-evaluated after it |
| `128` | `abstract` (a method entry): a signature without code, of a class declared `abstract`; its slot is filled by the real class's redefinition, and a class whose table keeps such a slot unfilled is never created |

The compiler writes the visibility first (`private`, `protected`, else `public`), then `static`, then `virtual` for a virtual method or an override. The constructor of an actor class is marked `virtual` too, as its `__init_fields__` and its lifecycle hooks (`onStart`...) are: `spawn` finds them by their names in the actor's virtual method table.

#### `EXTERNAL`

An external type has the common header (`kind`, `type_id`, `name_idx`) and one byte:

```text
expected_kind (uint8)     ; the kind of the type it stands for (5.1): CLASS, ACTOR, INTERFACE,
                          ; ACTOR_INTERFACE, STRUCT, ENUM...; 0 when the writer does not know it
```

In an object's type table (an `.kqo` or an `.kqs`, [`kqo.md`](kqo.md) §10.1), an entry whose `expected_kind` is `TYPEDEF` -- an alias -- is followed by the type it names (`base_type_id`, `uint32`: a base type, or a type of the same table); the RTTI of an executable or a dynamic library does not carry it.

It is a placeholder for a type another module defines, matched by name: by the linker, which replaces it with the definition when a unit of the link has one, and by the VM, which maps a `.kqd`'s placeholder onto the program's type of that name ([`kqd.md`](kqd.md) §12). When `expected_kind` is not 0, the type found must be of that kind (an `ACTOR` for an `ACTOR`, an `INTERFACE` for an `INTERFACE`...), or the load is refused; 0 is matched by name alone.

**The names of an actor's messages are always there.** In the RTTI of every executable and
every dynamic library -- and in the relocation block an object or a static library carries
in its place ([`kqo.md`](kqo.md) §10) -- each method and each signal of an actor class and of an `actor interface` keeps its
entry, at its rank, with its name and its signature (`method_type_id`, the parameters and
the result). No compiler, linker or VM mode removes them or replaces them by a number:
another program reaches a message by the type's canonical name, the method's name and its
signature key (`kqo.md`), never by a rank or an index, which are the program's own.
*(tested by `vm/rtti_actor_names_kept`: an `.kqx` that declares its own types, one that links
a `.kqs`, a `.kqd` loaded)*

### 5.3 Memory layouts

The VM (`vm/src/core/rtti.c`) and the toolchain (`kqtc.format.types`) compute the layouts from the registry by one rule.

**Sizes.** A primitive has its size (§10). A struct or a tuple without fields (the case without data of a sum type) takes 1 byte, in the compiler as in the VM: a size of 0 means an unknown type. An enum is 4 bytes; an array, a pointer, a future, a function value and a sized string's reference are 8 bytes. A field or an element whose type is a class or an actor holds a reference: 8 bytes, whatever the class's size.

**Struct and tuple.** The fields (the elements) are placed in order, each at the running offset aligned to **4 bytes**; the size is the end of the last one, not padded. An 8-byte field is therefore 4-aligned: `struct Point { x : int32, y : int64 }` has `x` at 0, `y` at 4, and is 12 bytes.

**Class.** An object begins with an 8-byte **header word** at offset 0 that the VM fills when it creates the object (§8.6); the fields start at offset 8. The sub-objects of the class parents come first, in declaration order, then the class's own fields, each 4-aligned; the size is 4-aligned. A parent placed is a class or an interface of the table; a parent without fields takes no room but its hidden word, when it is not the first. The built-in `Actor` base, `koloq_actor`, is a class of the table without fields: it is the first parent of every actor class, so the first interface an actor class implements comes second and has a hidden word.

**Multiple inheritance.** The *first* parent's sub-object (a class or an interface) starts at offset 8 and shares the object's header word. Every *later* parent's sub-object is aligned to 8 bytes and preceded by a **hidden word** of 8 bytes: the offset of that word from the object's start, shifted left by one, with bit 0 set (`(offset << 1) | 1`; a header word is even). The parent's fields follow the word, so a method written for that parent, given the address of the word as `self`, finds its first field at `self + 8` as it always does. A reference to a hidden word is the object *seen as* that base (a view): the collector, the compactor and the copy between actors read the word to get back to the object, and a virtual call through it dispatches on the real class with `self` shifted. A class whose parents are all first or single has no hidden word. Nested parents are placed the same way inside their own sub-object, and a hidden word always holds its offset from the *whole* object's start.

**An interface implemented explicitly is never the first parent.** When a class implements a method of an interface explicitly (a method named `<interface>.<method>`, §8.6), that interface is not its first parent: the compiler places it later, with its hidden word, so that its calls go through its own secondary table. A first parent shares the class's own table, where one slot cannot hold both the class's method and the interface's explicit one. The VM refuses to load a class whose first parent is an interface it implements explicitly, naming the class and the interface.

Example: `class D extends A, B` with `A { a1 : int64; a2 : int64 }`, `B { b1 : int64 }`, `D { d1 : int64 }` — header word at 0, `a1` at 8, `a2` at 16, B's hidden word at 24 (value 49), `b1` at 32, `d1` at 40, size 48. Both the C VM (`kqvm_rtti_place_parent`, `rtti.c`) and `kqtc` (`format/types/types.kq`) compute this one rule.

**Variant.** A 4-byte discriminator, then the largest arm aligned to 4.

## 6. Globals Table

Each entry describes a global variable of the `.data` or `.bss` segment.

```text
for each global:
    offset (uint32)       ; offset within its segment
    type_id (uint32)      ; primitive or user type id
    size (uint32)         ; size in bytes
    segment (uint8)       ; 0 = DATA, 1 = BSS
    flags (uint8)         ; GlobalFlags (since f7)
    name_idx (uint32)
```

| Bit | Value | Name | Meaning |
|-----|-------|------|---------|
| `0` | `0x01` | `CONSTANT` | a `val` of a module: only the module's `__init__` writes it |
| `1` | `0x02` | `FROZEN` | its value is frozen by `__init__` (a `val` of plain data held by reference, language specification 10.6 rule 8) |

The VM reads a `CONSTANT` global without the globals' lock: nothing writes it once `__init__` has
run, and no actor reads it before. An actor reads a `FROZEN` global in place, without copying its
value into its own heap. The VM trusts the flags its producer wrote: `kqc` writes them, and KQA
by `.constant` and `.frozen` ([KQA guide](../asm/guide/25-linker-directives.md) 25.4 bis). The
load-time verifier refuses a `storeg` to a `CONSTANT` global outside a function whose name starts
with `__init__` (rule V-G1, [`kqx.md`](kqx.md)). A global whose value is not frozen but is marked
`FROZEN`, or one written through its address (`leag`) after `__init__`, reads undefined values.

The run-time address of a global is its segment's base plus its offset: DATA starts at 0 in an executable's memory, BSS at `data_size + pool_size` ([`kqx.md`](kqx.md) §11); a `.kqd`'s segments start at the address its block was placed at ([`kqd.md`](kqd.md) §10). A `string` global initialized with a constant is typed `pool` (14) by the linker: its datum is the address of the constant. The VM reads such a global as a `string` (its value may later be a heap string). `loadg`, `storeg` and `leag` name a global by its **index** in this table.

## 7. Pool Constants Table

Each entry describes a constant of the constant pool.

```text
for each pool constant:
    offset (uint32)       ; offset within the pool
    type_id (uint32)      ; 14 (pool): every constant is a string
```

The pool starts at address `data_size` in an executable. The VM reads the table and does not use it: the instructions reach a constant through `K[]` (§8.3), the data through the address the linker wrote.

## 8. Functions Table

`functions_count` records, one per function, in the order of the code: a function is named by its **index** in this table (`callk`, `callb`, `loadfn`, a function reference, an export of a `.kqd`). Every offset into the code is a **word index** in the text section ([`kqx.md`](kqx.md) §6).

```text
for each function:
    start (uint32)              ; word index of its first word
    end (uint32)                ; word index, exclusive
    name_idx (uint32)
    return_type_id (uint32)     ; 255 (none) for a function without a result
    param_count (uint8)         ; the parameter records below, not their slots
    frame_size (uint8)          ; slots the function touches, callee windows excluded
    flags (uint16)              ; bit 0: a by-value composite result
    field_base (uint32)         ; the function's block of the fields table (§9)
    for each parameter:
        name_idx (uint32)
        type_id (uint32)
        slot (uint8)            ; its first slot
    local_count (uint32)
    for each local:
        name_idx (uint32)
        type_id (uint32)
        slot (uint8)            ; its first slot
        block_start (uint32)    ; word index: live in [block_start, block_end)
        block_end (uint32)
    constant_count (uint16)
    for each constant (K[]):
        type_id (uint32)
        value                   ; the type's width (§8.3)
    try_count (uint16)
    for each try clause:
        start (uint32)          ; word indexes
        end (uint32)
        handler (uint32)
        finally (uint32)        ; 0xFFFFFFFF when none
        exception_type_id (uint32)  ; 0 catches everything
```

A record is at least 24 bytes. A function has at most 255 parameters (`self` of a method counted; the compilers refuse more, `KQC-E311`), 65 535 constants and 65 535 `try` clauses. The VM refuses a record whose `start` is after its `end`, whose `end` is past the text, or whose `frame_size` is smaller than its `param_count`; and an executable whose `entry_point` is the start of no function.

### 8.1 Frames and slots

A function runs in a **window** of `frame_size` consecutive **16-byte slots** on the VM stack. The instructions name the slots of the window by index (`A`, `B`, `C` of a word, 0..255):

```text
slot (16 bytes):   bytes 0..3   tag: the type id of the value
                   bytes 4..7   unused
                   bytes 8..15  the value: a scalar, or a reference (8-byte aligned)
```

A **by-value struct or tuple** occupies one tag slot followed by `ceil(width / 16)` **payload slots**: the tag slot carries the composite's type id (its value bytes are unused), the payload slots hold the composite's bytes laid out as in memory (§5.3), from the first payload slot. A payload slot has no tag of its own — its first bytes are the composite's — so the collector cannot tell it from a tag slot by looking at it: it reads the functions table, where **every slot holding a by-value struct or tuple is declared**, a parameter, or a local with its type and live range (the compiler and the assembler declare a composite temporary as a local). A 12-byte `Point` takes two slots. A **variant** lives in one slot: its current arm's value, tagged with the arm's type.

The parameters come first, from slot 0 (`self` is slot 0 of a method), each at the slot after the previous one's slots; locals follow, temporaries follow the locals. `param_count` counts the parameter records; the VM derives their **slot** count from their types once the registry is read (`dot(a : Vec, b : Vec)` with a two-slot `Vec`: `a` at 0, `b` at 2, four parameter slots).

A call `callk A, f` (and `callr`, `callm`, `callb`, `callx`) places the callee's window at slot `A + 1` of the caller's, where the caller has put the arguments, and zeroes the callee's window from the slot after the last parameter slot up to `frame_size`. The result is written back to slot `A` of the caller; a by-value composite result (flag bit 0) is written to `A` and the payload slots that follow it, so the caller reserves them. The return address, the caller's window and the callee's identity are **not** in slots: they live in the VM's call stack, outside the program's memory.

**What the collector and the debugger read.** The roots of a frame are its `frame_size` slots, by their tags (a slot whose tag is a reference type is a root), except the payload slots of the composites the table declares live at the current word. The debugger shows a parameter or a local at `window + slot * 16` while the current word is in `[block_start, block_end)` (a parameter is live in the whole function).

### 8.2 Locals

Each local carries its own live range, which is what the collector and the debugger read. A local's `slot` is its first slot: a by-value struct or tuple also uses the payload slots after it (§8.1).

### 8.3 Constants (`K[]`)

`K[]` is the function's own constant table: an instruction names entry `Bx` (`loadk`) or `B` (a type operand of an iABC word, an actor call's method). It holds the integers that do not fit `loadi`'s 16 bits, every float, every string, every type operand and every function reference the instructions need.

The `value` bytes follow the `type_id`, little-endian, on the width the type gives:

| `type_id` | Width | Value |
|-----------|-------|-------|
| `int8` … `uint64`, `bool`, `char` (0–7, 10, 11) | the type's size (1, 2, 4 or 8) | the number; the VM sign-extends the signed types and zero-extends the others to 64 bits |
| `float32`, `float64` (8, 9) | 4, 8 | IEEE-754 |
| `pool` (14) | 4 | the offset of a string in the constant pool; the VM loads it as a `string` slot holding the constant's absolute address |
| a user type id of kind `FUNCTION` | 4 | the index of a function in this functions table; the VM makes it a function reference of the module (§8.5) |
| any other user type id | 4 | 0: the `nil` of that type |

Any other type id (`string`, `str_value`, `address`, `wchar`, `actor_ref`, `future`, `none`) is refused: it has no width.

A **type operand** (`newobj`, `cast`, `istype`, `isfrom`, `newarr`, `actor_spawn`, `actor_spawn_pool`) is a `K[]` entry of type `uint32` (6) whose value is the type id. `newarr` names the **array type** (`array<T>` is a registered type, its element type and fixed size come from the registry), not the element type. (`narrow` holds its primitive type id in `C` directly.)

An **actor call** (`actor_call`, `actor_call_wait`, `actor_call_async`) names a `uint64` (7) entry in `B`: a value with **bit 63** set is a slot of a virtual method table; a value without it is a function reference. A virtual call names two consecutive entries: `K[B]` has **bits 63 and 59** set and holds the rank of the message in the table of the type named; `K[B + 1]` is a `uint32` (6) entry holding that type's id, relocated as every type operand -- an `actor interface`, or the class the reference is typed with. The message carries the rank and the type, and the receiver translates the rank into its real class: the same rank when the type named is that class or one on its chain of first bases, else the rank of the class's secondary table for that base (§8.6), as a call through a view does -- so a message sent through an interface or through a later base (an actor typed with its second base) runs the method of the actor's class. A rank with bit 63 alone is a slot of the target's own table. Bits 60 to 62 stay free in the constant: they are taken in the method identifier posted (a function reference, the runtime's code addresses).

### 8.4 Try clauses

The try table is what the VM raises through: there is no run-time try stack. The clauses of one `try` statement share `start` and `end` and follow each other in table order; a nested `try` lies strictly inside its enclosing one, so the innermost `try` guarding a word is the one with the greatest `start` among those containing it.

An exception raised at word `p` goes to the first clause, in table order, of the innermost `try` containing `p` whose `exception_type_id` is 0 (catch-all) or is or derives from the exception's class: the exception becomes the current one (`exc` reads it) and execution goes on at `handler`. A `try` with a `finally` but no accepting clause runs its `finally` first, the exception kept aside until `finally_end` raises it again towards the enclosing `try`s (those with a strictly smaller `start`); a `try` with neither goes on to the enclosing ones. A function without a handler is left, and the search goes on at its call site in the caller.

`try T` and `try_end` are markers for the debugger and the disassembler; `finally T` names the `try` (its index in the table) whose `finally` block starts, and the VM pairs it with the `finally_end` that follows.

### 8.5 Function references and modules

A running program is a set of **modules**: the executable is module 0, every dynamic library loaded beside it a later id, never reused ([`kqd.md`](kqd.md) §11). Each module has its own functions table, fields table and globals; the operands that index a table — `callk`, `callb`, `loadfn`, the field index of `getf`/`setf`, the global index of `loadg`/`storeg` — count in the table of the module the running function belongs to.

A **function reference** — the value `loadfn` makes, `callr` calls, a `K[]` entry of a function type holds once loaded — is an `address` slot holding a 64-bit value: **bit 60** set, the module's id in bits 32–59, the function's index in bits 0–31. A function reference is never 0, which is `nil`: `callr` on 0 throws `NullPointerException`. A library function received as a value runs in its own module wherever it is called from, and a program function handed to a library is called back the same way.

### 8.6 Virtual methods

The VM builds a class's **virtual method table** from the registry: its parents' virtual methods first, then its own, each slot resolved to the function named `Class@method` of the class that implements it, searched in the program then in each loaded module. The table holds functions, not code addresses, and lives in the VM's own memory: an object's header word holds the table's index plus one, shifted left by one (even and non-zero, so that bit 0 tells a hidden word from it, §5.3). `callm A, m` calls slot `m` (`Bx`) of the table of the object in `A + 1`; the linker writes `m` from the method's name ([`kqo.md`](kqo.md) §10.3).

Through a view (a reference to a hidden word), `callm` reads the object's own table and the class's *secondary table* for that base: for each slot of the base's table, the function the real class runs, the shift of `self` to the sub-object implementing it, and that sub-object's class. `cast` to a class gives the sub-object of that class (the object itself, or its view; a view cast to the real class gives the object back); `is`, `isfrom`, `isa` and `==` on references see the object through a view.

**An interface** is placed as a parent like a class without fields (§5.3): the first parent shares the header word, a later one has its hidden word. Its table has one slot per method, in its order of declaration after its own parents'. A call through an interface is a call through a view of it, or through the object itself when the interface is the first parent: each slot of the interface's table is filled with **the real class's virtual method of that name** — the slot the real class's own table has for it —, with the shift of `self` to the sub-object that implements it. A class method that holds an interface's method is virtual by rule (the compiler marks it `virtual`): the VM finds no method for a slot by any other path, and a slot that the real class does not fill faults when called. **An explicit implementation comes first**: the slot of method `m` in the table of interface `I` is filled by the real class's method named `<name of I>.m` when the class (or a parent) has one -- the interface's registry name, then `.`, then the method's own name with its signature key (`cart_api_v2_CartApi.total_s…`) -- and otherwise by its method `m`. The separator `.` appears in no other method name. The search is the same in the program and in each loaded module, for an object's view and for a message sent through an actor interface (its constant names the interface and the rank, so it reaches that interface's table). `cast`, `isfrom`, `isa` and `lang.rtti.type_of` through a view of an interface see the object, as through a view of a class.

## 9. Fields Table

The fields table follows the functions table, with its own count.

```text
field_count (uint32)
for each field:
    owner_type_id (uint32)      ; the class, struct or tuple
    name_idx (uint32)
    offset (uint32)             ; bytes from the start of the object or the composite
    type_id (uint32)            ; the field's storage type
```

The table describes **accesses**, not types. Each function has its own **block** of the table: the entries its instructions name, in order of first use, starting at its record's `field_base`; the blocks follow each other in the order of the functions, and an entry may appear in several blocks. `getf A, B, F` and `sgetf` read field `F` from `C`, `setf A, F, C` and `ssetf` from `B`, and `getfx`/`setfx`/`sgetfx`/`ssetfx` from the `Ax` of their extension word (for an index above 255): the entry read is `field_base + F`. The VM takes the offset and the type from the entry, never from the object.

The `offset` counts from the object's first byte: a class's first own field is at 8 (the header word occupies 0..7, §5.3) and a struct's at 0; `sgetf`/`ssetf` apply the offset to the payload of a by-value struct, from its first payload slot. An access whose type and offset match no declared field (an assembly `(T)[p + d]`) still has an entry. The VM refuses a `field_base` past the end of the table.

In an **object** or a **static library**, an entry may have the offset `0xFFFFFFFF`: a named field of a class that extends a class of another unit, whose layout the unit does not know (`[e.message]` in KQA, the inherited fields and the class's own). The link that defines the parent places it by its name in the merged registry and checks its type; a link that does not (a static library) keeps it unplaced. An executable or a dynamic library holds no unplaced entry.

## 9 bis. Tagged blocks

After the fields table, the section ends with a run of **tagged blocks**, up to its end:

```text
for each block:
    tag (4 bytes)             ; ASCII: "IMPT", "RCVR", ...
    length (uint32)           ; the bytes of the content, after this field
    content
```

A reader reads the blocks up to the end of the section. It **skips**, by its `length`, a block whose tag it does not know when that block is **optional**; it **refuses the section** for a **required** one. The first character of the tag tells which, as PNG's chunks do: an uppercase letter, required (it changes what the code means); a lowercase one, optional (information for a tool, for reflection). A known block is read within its length, and what its content holds past what the reader knows is skipped: a block may grow at its end. An addition to the format after the 1.0 is a block; a change that an older reader cannot skip is a change of the ABI identity.

The blocks of this version, in this order:

| Tag | Required | Content | Written |
|-----|----------|---------|---------|
| `IMPT` | yes | the imports of an executable ([`kqx.md`](kqx.md) §8.1) | in an executable that imports functions from dynamic libraries |
| `RCVR` | yes | the receivers table, below | in every executable and dynamic library, empty when no method receives a signal. A section without it has no receiver: a file written by hand, or by a test, may leave it out |
| `XCLS` | yes | the exclusive classes, below | in an executable or a dynamic library that has an exclusive class. A section without it has none |
| `OWNT` | yes | the types the library owns, below (from `f6`) | in every dynamic library, by the linker. A library without it is read as before `f6` |
| `fsig` | no | the signatures of the function values the types hold, below | in an executable or a dynamic library whose types hold a function value. A section without it has none |

**The receivers table** (`RCVR`): the methods that receive a signal (`handles`).

```text
count (uint32)
for each entry, sorted by class:
    class_type_id (uint32)      ; the class that receives
    function_index (uint32)     ; the function that receives, in this functions table
    signal_type_id (uint32)     ; the type that declares the signal: an interface, an actor interface or a class
    signal_rank (uint32)        ; the signal's rank among the signal entries of that type (§5.2)
```

The VM reads the table once, when it freezes the registry, and builds per class "this signal arrives in this function": a class without a receiver costs nothing. Its type ids are relocated when a `.kqd` is loaded, as those of the fields table ([`kqd.md`](kqd.md) §12). The section is written and read by `kqtc.format.rtti` (`Section.imports`, `Section.receivers`).

**The exclusive classes** (`XCLS`): the classes declared `exclusive class`, with those the
language's rule makes so, of the unit's link (the specification, chapter 8).

```text
count (uint32)
for each class:
    type_id (uint32)            ; the class, in this file's registry
    kind (uint8)                ; 1: exclusive -- the only kind of this version
```

- **What the VM does with it.**
  - It marks the classes listed, and recomputes the language's rule on its own at load,
    each time types enter the registry (the program, then each `.kqd`).
  - The rule: a class that extends an exclusive class, or that has a field, not
    `transient`, holding one -- directly, as an array's element, in a struct, a tuple or a
    variant -- is exclusive.
  - An actor class never is, even with such a field.
  - The VM does not see a `map`'s key and value types (a map is a typedef to its runtime
    pointer): a class exclusive through a map is so by the list the linker writes.
- **What it changes.**
  - `clone` refuses an exclusive object (`CloneException`, naming the class, and the field
    that makes it exclusive when it is so by the rule). The object may be reached through
    a field, an array, an interface view or a reflection box (`lang.reflect.Any`).
  - `serialize` refuses one by its exception.
  - The transfer of a value to an actor -- how `mov` gives it away -- copies it, then
    empties the original: its fields zero, a class's vtable word kept.
  - A field marked `transient` (the modifier `TRANSIENT`, 64, §5.3) is left zero by every
    copy (`clone`, the transfer to an actor, `serialize`). The class's
    `Class@__init_transient__` then runs on the copy, its parents' first, where the copy
    lives: after `clone`, before the handler of a message, when a reply is received, after
    `deserialize` has read the other fields.
- **Its type ids** are relocated when a `.kqd` is loaded, as those of the fields table
  ([`kqd.md`](kqd.md) §12).
- **A kind other than 1** refuses the section: it would change what a copy of such an
  object means.
- **The section** is written by `kqtc.format.rtti` from the classes whose class modifiers
  say `exclusive` in the objects' type tables (kqo.md §10.1).

**The types a dynamic library owns** (`OWNT`, from the revision `f6`): the entries of its type
registry that are its own, as opposed to the types it only names, which another module defines.

```text
count (uint32)
for each type, in increasing order:
    type_id (uint32)            ; a type of this file's registry the library owns
```

- **What it lists.** The linker writes it from what it links (`kqtc.linker.link.owned_types`):
  the types of the modules of the library's own units -- named `<module>_…`, a module's dots
  written `_` -- and the instances of a generic that take one of them among their arguments
  (`List<geo_Point>`). The modules are those of its metadata's `module_data` records; a library
  linked from objects without metadata (`kqa`'s) gives its own name. The types of the static
  libraries linked into it are not listed, nor the types it only names.
- **A limit: a type is recognized by its name's prefix.** A module's dots are written `_`, so the
  prefix `geo_` of a module `geo` is also the start of the names of a module `geo_x` -- or of
  `geo.x` -- linked statically into the same library: those types would be listed as the
  library's own, and given entries of their own at each load instead of being shared by name
  (they would still load, two versions apart). No library is built so today; a library that
  links a module whose name extends one of its own modules' names with `_` meets it.
- **What the VM does with it.** It reads it in place of the metadata and of the library's file
  name, which it reads for a library without the block (written before `f6`, or by hand). A
  type the library owns gets entries of its own at each load, never joined by name with another
  load's: two versions of one module loaded together are two sets of types. A type it does not
  own -- one of a static library linked into it, one it only names -- is joined by name to the
  type of the program or of a library already loaded, and compared by layout: two dynamic
  libraries that each link their own copy of one static library share its types, and the
  second is refused when the layouts differ (the specification, 14.6 rule 6).
- **Its type ids** are those of the file's registry, read before the library's types are
  imported; the block is not relocated. A list out of increasing order refuses the section.

**The signatures of function values** (`fsig`, optional). A function value (spec 7.5) is stored
as the tuple `__kq_funcobj` -- an environment's address, then a code --, the same type for every
signature: a member of a function type has that type, and the block gives it its signature.

```text
count (uint32)
for each entry, sorted by owner_type_id, then member:
    owner_type_id (uint32)      ; the type that holds the value: a struct, a class, a tuple, an
                                ;   array, a variant, the tuple of a map's key and value
    member (uint32)             ; which member: a field's rank among the fields the type's entry
                                ;   lists (its own, for a class), a tuple element's or a variant
                                ;   arm's rank, 0 for an array's element, 1 for a map's value
    function_type_id (uint32)   ; a type of kind FUNCTION: the value's parameters and result
```

- **One `FUNCTION` type per signature**, shared by every member of it: named `fnobj(T,...)->R`
  from the names of its types, so that the units' types of one signature merge by name.
- **A method's signature is named in the same form**: the name `fnobj(T,...)->R` of a method
  entry's parameter and result types (`self` the first, a `ptr`, for a method that is not
  `static`) is what its fingerprint between two nodes hashes (the specification, 14.2 rule 4).
  There, a type without a name of its own is named by what it is made of (`array<string>`),
  never by the registry's name (`array#2`), which is its rank in one binary: two programs compiled apart do not number their types alike.
- **Nothing reads it to run**: the storage and the code are those of `__kq_funcobj`; the image
  of an actor (`image.md`) compares a member's signature with it. A reader that does not know
  the block skips it (its tag is lowercase), and the ABI identity does not change.

**The written names of types** (`tnam`, optional). A type of a module is registered under its
canonical name, its module's dots written `_` (`net_TcpStream` for `net.TcpStream`), and the
module cannot be told back from the underscores (`my_mod_Type`: `my_mod.Type`, `my.mod_Type` or
`my.mod.Type`). The block gives the name the source writes, for display.

```text
count (uint32)
for each entry, in increasing type_id:
    type_id (uint32)            ; a class, an interface, a struct, an enum or a variant of the registry
    name_idx (uint32)           ; the name the source writes, in the string pool
```

- **What it lists**: the types whose written name differs from the canonical one -- those of a
  module, the instances of a generic that take one (`collections.List<geo.Point>`). A type that
  is not listed is shown by its canonical name; an alias is never listed.
- **Nothing joins or looks a type up by it**: the linker, the VM (its searches by name,
  `serialize`, the images, a `.kqd`'s types) and `lang.rtti` keep the canonical name. The VM's
  messages and the tools (`koloq-dbg`, `koloq-prof`, `kqdis`) show the written one. A reader that does not
  know the block skips it (its tag is lowercase), and the ABI identity does not change.
- **Where it comes from**: each object's block `tnam` ([`kqo.md`](kqo.md) §10.4), for the types
  the unit defines; the linker writes one entry per kept type, none for a type it drops.

## 10. Primitive type ids

Primitive types are not stored in the type registry; they are named by these ids (`vm/include/kqvm/types.h`, `kqtc.format.sections.VmType`):

| ID | Name | Size |
|----|------|------|
| `0` | `int8` | 1 |
| `1` | `int16` | 2 |
| `2` | `int32` | 4 |
| `3` | `int64` | 8 |
| `4` | `uint8` | 1 |
| `5` | `uint16` | 2 |
| `6` | `uint32` | 4 |
| `7` | `uint64` | 8 |
| `8` | `float32` | 4 |
| `9` | `float64` | 8 |
| `10` | `bool` | 1 |
| `11` | `char` | 1 |
| `12` | `string` | 8 (a reference) |
| `13` | `str_value` | 0 (the encoding of a string value in a pool, never a slot's tag) |
| `14` | `pool` | 8 (the address of a pool constant) |
| `15` | `ptr` / `address` | 8 |
| `16` | `wchar` | 4 |
| `17` | `actor_ref` | 8 |
| `18` | `future` | 8 |
| `255` | `none` | 0 |

User type ids start at `0x100`.

## 11. Usage

### In the linker

The linker builds the section from its units' relocation blocks ([`kqo.md`](kqo.md) §10): it merges their type tables (a named type defined in several units once, an `EXTERNAL` placeholder replaced by the definition), gives every unit's type ids their merged value in the records, constants and fields, concatenates the functions tables and the fields tables (moving each `field_base` by its unit's place in the merged table), and builds the globals table from the merged globals. An executable keeps only the types its live code reaches ([`kqx.md`](kqx.md) §12).

### In the VM

The VM reads the section when it loads an executable or a dynamic library: the registry gives the layouts, `newobj`'s initialisation, `cast`, `is`, `isfrom`, the virtual method tables and the collector's view of every object; the functions table gives the code ranges, the frames, the constants and the exception tables; the fields table the field accesses. A library's types are imported into the program's registry when it is loaded ([`kqd.md`](kqd.md) §12).

### Printing the layouts

`kqvm --layouts <program.kqx>` loads the program and prints the layouts its registry gives,
instead of running it: each named class, interface, struct and enum once, sorted by name.

```text
class Rect extends Shape
  field w : int32 @16
  field h : int64 @20
  virtual 0 area_sc938c42c37
  virtual 1 scale_s70bcb78fcd
struct Pair
  field a : int8 @0
  field b : int64 @4
enum Mode
  value FAST = 0
  value SLOW = 1
```

- A class (`class`, `interface`, `actor class`, `actor interface`) names its parents, then its own fields in
  order, each with its type and its byte offset in the object (the vtable word at 0, the
  parents' parts before its own; `transient` when the field is), then its virtual slots in
  order: the inherited ones first, then those it introduces.
- A struct names its fields with their offsets in the struct.
- An enum names its values.

The offsets are the VM's own, the same on every platform: a reference takes 8 bytes and a
field is aligned on 4. The gate compares the layouts of the standard library's exported
types with a reference, frozen at the first release candidate: a change there is a change of
what a 1.0 binary relies on. The step (`tests/frozen/check_layouts.sh`, in the gate's step 3b) builds probes that name every class, struct and enum the libraries' API indexes export, and one instance of each generic class or struct with every type parameter `int64`; it compares their layouts with `tests/frozen/layouts.txt`, and fails, naming it, on an exported type the probes do not have. A type the compiler numbers (`array#2`, `map#1`, `tuple#3`) is written by its structure (`array<uint8>`, `map<string, int32>`), so that the reference does not depend on the probe. *(tested by `vm/layouts_print`)*

### In the disassembler

`kqdis` uses the section to name the functions, parameters, locals, globals, types and fields of a listing, and to print each constant and type operand.

## 12. Relationships

- The **relocation block** of an `.kqo` / `.kqs` holds the same functions and fields tables with the unit's own ids and indexes, and the sites the linker patches ([`kqo.md`](kqo.md) §10).
- The **metadata section** holds the declarations a compiler imports, not the run-time types ([`kqo.md`](kqo.md) §5).
- The **debug section** maps word indexes to source lines and describes the scopes and variables ([`kqo.md`](kqo.md) §11).
- The opcodes and their operands are listed in [`opcodes.md`](opcodes.md).

## 13. References

- `toolchain/kqtc/format/rtti/rtti.kq` — the section, the functions table and the fields table, written and read
- `toolchain/kqtc/format/types/types.kq` — the type registry, the kinds and the layouts
- `toolchain/kqtc/format/strings/strings.kq` — the string pool
- `toolchain/kqtc/linker/link/link.kq` — the section of an executable or a dynamic library
- `toolchain/kqtc/linker/rtti/` — the merge of the type tables
- `vm/src/core/loader.c`, `vm/src/core/program.c` — the C VM reading it
- `vm/src/core/dynlib_load.c` — a dynamic library's types imported into the program's registry, by its block `OWNT`
- `vm/src/core/rtti.c`, `vm/include/kqvm/rtti.h` — the layouts and the virtual method tables
- `vm/include/kqvm/vm.h` — slots, functions, fields, function references

