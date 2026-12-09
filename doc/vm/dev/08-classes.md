# 8. Classes and vtables

> **In short.** A class instance is a heap block that starts with an 8-byte **vtable
> word**, followed by the inherited fields and then the class's own fields. This word holds
> no address: it is the index, in the executing VM, of a function table stored in C
> memory (`kqvm_vm_vtable_t`), built on first demand. A virtual call (`callm`) reads this
> word, takes the slot of the table and enters the function like an ordinary call. A parent
> that is not the first one occupies a subobject preceded by a **hidden word**: a reference
> to this word is a **view** of the object seen as that parent. A constructor is an
> ordinary method called on a block that `newobj` has just allocated. An actor is a class
> like any other, marked `is_actor`.

| | |
|---|---|
| **Code** | `src/core/cpu.c` (`kqvm_vm_vtable_index`, `kqvm_vm_object_vtable_word`, `kqvm_vm_secondary`, `kqvm_vm_base_at`, `kqvm_vm_find_fn`, `kqvm_vm_self_view`, `kqvm_vm_dynamic_type`, `kqvm_vm_ref_equal`, blocks `L_NEWOBJ`, `L_CALLM`, `L_CALLB`, `L_CALLK`, `L_GETF`/`L_SETF`, `L_CAST`, `L_ISTYPE`, `L_ISFROM`, `L_ISA`); `include/kqvm/vm.h` (`kqvm_vm_vtable_t`, `kqvm_vm_secondary_t`, `KQVM_VTABLE_WORD`, `KQVM_VTABLE_INDEX1`); `src/core/runtime.c` (`kqvm_cpu_new_class_instance`, `kqvm_cpu_write_hidden_words`, `kqvm_cpu_get_or_build_vtable`); `src/core/rtti.c` (`kqvm_rtti_class_size`, `kqvm_rtti_place_parent`, `kqvm_rtti_hidden_words`, `kqvm_rtti_subobject_offset`, `kqvm_rtti_class_field_at_offset`, `kqvm_rtti_field_storage_size`, `kqvm_rtti_virtual_method_slots`, `kqvm_rtti_resolve_virtual_impl`); `include/kqvm/rtti.h` (`KQVM_HIDDEN_WORD`) |
| **Prerequisites** | [03 Types and RTTI](03-types-and-rtti.md), [04 Loading](04-loading.md) (field table), [06 Calls](06-calls.md), [10 Allocator](10-allocator.md) |

---

## 8.1 Layout of an instance

```
class A            { a1: int32; a2: string }
class B extends A  { b1: float64 }

instance of B (block payload, type_id = B)
 +0              +8        +12            +20         +28
 ┌───────────────┬─────────┬──────────────┬───────────┐
 │ vtable word   │ a1      │ a2           │ b1        │
 │ 8 bytes       │ int32 4 │ reference 8  │ float64 8 │
 └───────────────┴─────────┴──────────────┴───────────┘
 ◄── 8 ─────────►◄── fields of A: size(A) - 8 ────────►◄─ B's own ─►
```

`kqvm_rtti_class_size(table, id)` computes the size:

```
size(C) = 8                                             the vtable word
        + parents P, in extends order, placed by kqvm_rtti_place_parent
        + Σ own fields f:  field_storage_size(f), rounded to 4 after each addition
```

Here `size(A) = 8 + 4 + 8 = 20` and `size(B) = 8 + 12 + 8 = 28`.

- There is only one vtable word at the head of the object. The **first** parent brings its
  fields without its own word, hence the `size(P) - 8`, and shares the object's word.
- The size of a field comes from `kqvm_rtti_field_storage_size`: a primitive at its size,
  an enum on 4 bytes, a struct/tuple/variant in place at its real size, everything else
  (class, array, future, function type, map) an 8-byte reference
  ([11.4](11-garbage-collector.md#114-marking)).
- `kqvm_rtti_class_field_at_offset` goes the other way: offset → field type. Offsets 0
  to 7 designate the vtable word (type `ADDRESS`).
- A parent that is not a class for the RTTI (8.7) occupies nothing: every layout function
  skips it.

The VM never computes a field offset at run time. `getf`/`setf` read the offset and the
type in the entry `field_base + F` of the module's **field table**, which the compiler
filled ([4.7](04-loading.md#47-the-field-table)). The offset is counted from the first byte of the
object: a first own field is at 8.

## 8.2 Multiple inheritance: views

With several parents, the first one is placed at 8, on the chain of the vtable word; each
**following** parent is aligned on 8 and preceded by a **hidden word**
(`kqvm_rtti_place_parent`). The hidden word holds `KQVM_HIDDEN_WORD(offset)`,
`(offset << 1) | 1`, where `offset` is its own position from the start of the object.

```
class A  { a1: int32 }          size 12
class P2 { t: int32 }           size 12
class D extends A, P2 { }       size 28

instance of D
 +0             +8          +12      +16                  +24         +28
 ┌──────────────┬───────────┬────────┬────────────────────┬───────────┐
 │ vtable word  │ a1 (of A) │ (pad.) │ hidden word (16<<1)|1│ t (of P2) │
 └──────────────┴───────────┴────────┴────────────────────┴───────────┘
 ▲                                   ▲
 │                                   └─ view of D as P2 = object + 16
 └─ D, and D seen as A = object         subobject_offset(D, P2) = 24
```

A **view** is a reference that points to a hidden word. It behaves like an object of the
parent class: its first word stands in place of a vtable word, and the fields of `P2` are
at the same offsets as in an instance of `P2` (`t` at `view + 8`). A method of `P2`,
compiled against `P2` alone, therefore reads `[self.t]` without knowing that it works on a
`D`.

- `kqvm_cpu_write_hidden_words` writes the hidden words of every new instance, from
  `kqvm_rtti_hidden_words` (the list is computed when the RTTI is frozen; a class without a
  following parent has none).
- Bit 0 tells a hidden word (odd) from a vtable word (`KQVM_VTABLE_WORD`, even, 8.4):
  `KQVM_IS_HIDDEN_WORD` tests it without consulting the RTTI.
- **Producing a view**: `cast` of a reference to a parent class returns the subobject of
  that class (`kqvm_rtti_subobject_offset`: start + offset - 8), that is, the object itself
  for the chain of first parents, the view otherwise. The compiler emits this `cast` for an
  assignment `var p : P2 = d` as for the call `super<P2>.init()`:

  ```
  mov   r1, self
  cast  r1, P2                    ; r1 = the view, object + 16
  mov   r3, r1
  callk r2, P2@init, 1            ; self of P2@init = the view
  ```

- **Finding the object again**: `kqvm_heap_object_start` returns the start of the object a
  reference designates, views included; `kqvm_vm_dynamic_type` reads its class in the
  header. `cast` of a view to the real class returns the object; `istype`, `isfrom`, `isa`
  and `eq`/`ne` on references see the object through the view (`kqvm_vm_ref_equal`
  compares object starts).
- The collector, the compactor and the copy between actors also read the hidden word to
  get back to the object ([11](11-garbage-collector.md), [12](12-compaction.md)).

## 8.3 Creating an instance

`var d : D = D()` compiles to:

```
newobj (D) r6, D                  ; zeroed block, vtable word, hidden words; r6 tagged D
mov    r8, r6                     ; self, first argument of the r7 window
callk  r7, D@init, 1              ; the constructor
mov    d, r6                      ; r6 still holds the instance
```

```mermaid
sequenceDiagram
    participant Code as Koloq code
    participant VM as L_NEWOBJ
    participant RT as runtime.c
    Code->>VM: newobj r6, K[Bx] = D
    VM->>VM: SYNC (a collection may run)
    VM->>RT: kqvm_cpu_new_class_instance
    RT->>RT: kqvm_cpu_heap_alloc(size(D)), word 0 = 0,<br/>kqvm_cpu_write_hidden_words
    RT-->>VM: address
    VM->>VM: word 0 = KQVM_VTABLE_WORD(kqvm_vm_vtable_index(D))
    VM-->>Code: r6 = {D, address}
    Code->>VM: callk r7, D@init, 1
    Note over Code: init calls __init_fields__, the parents' init, then its body
```

**`newobj`** (`L_NEWOBJ`) reads the type in `K[Bx]`. For a class, it goes through
`kqvm_cpu_new_class_instance` and then writes the VM's vtable word; for another type
(struct, tuple allocated in the heap), it allocates `kqvm_rtti_type_size` bytes. The slot
receives the tag `kqvm_cpu_alloc_tag(t)`: the class itself, or `pointer<T>` for a
by-value composite. An exhausted heap goes through compaction and the replay of the
instruction ([7.8](07-strings-and-arrays.md#78-allocation-and-replay)).

**The constructor returns nothing.** `init` is an ordinary method with no return value.
The caller keeps the instance in the `newobj` slot, **below** the call window: this slot
belongs to the caller's frame, and it is the one that holds the instance during the whole
constructor ([6.1](06-calls.md#61-the-window)).

**The initialisation order is in the compiled code, not in the VM:**

```
A@init(self : A)                     D@init(self : D)
  mov   r2, self                       mov   r2, self
  callk r1, A@__init_fields__, 1       callk r1, A@init, 1      ; super<A>.init()
  ret                                  mov   r1, self
                                       cast  r1, P2             ; the view of P2
A@__init_fields__(self : A)            mov   r3, r1
  mov   r1, 1                          callk r2, P2@init, 1     ; super<P2>.init()
  mov   [self.a1], r1                  ret
  ret
```

`init` starts by calling `__init_fields__` of its own class (the declared initial values
of the fields), and it is the source that calls the parents' `init`. The fields hold 0
until the initialisers have written them: every allocation returns zeros
([10.5](10-allocator.md#105-allocation-kqvm_heap_alloc)).

A native that makes an instance (`lang.rtti`, `lang.reflect`, the `serialize` decoder,
the FFI, `lang.dynlib`) calls `kqvm_cpu_new_class_instance`. Under the VM (`cpu->vm`
set), the function leaves the vtable word at 0: the VM fills it at the first virtual call
(8.4). The creation of an exception by the VM (`kqvm_vm_throw_named`) and the spawn of an
actor (`kqvm_vm_actor_spawn`) write the word right after the allocation.

## 8.4 The VM's method tables

Each `kqvm_vm_t` (the root, each actor) holds its own tables, in C memory:

```c
typedef struct kqvm_vm_vtable {
    kqvm_type_id_t class_id;
    const kqvm_fn_t** fns;            /* one per virtual slot; NULL: no implementation */
    uint32_t count;
    kqvm_vm_secondary_t* secondaries; /* one per following parent crossed by a view (8.5) */
    uint32_t secondary_count;
} kqvm_vm_vtable_t;
```

`vm->vtables[vtable_count]` is an array that grows by doubling (16 at the start). The
vtable word of an object holds `KQVM_VTABLE_WORD(i + 1)`, that is `(i + 1) << 1`: even and
non-zero. `KQVM_VTABLE_INDEX1(word)` returns `i + 1`; 0 means "no table".

```
vtable word of the object = (i+1) << 1
            │
            ▼
vm->vtables[i]   class_id = Sq
                 fns[0] ──► kqvm_fn_t of Sq@area      (program module)
                 fns[1] ──► kqvm_fn_t of Shape@name
                 fns[2] ──► kqvm_fn_t of Sq@extra     (or a function of a .kqd)
```

`kqvm_vm_vtable_index(vm, class_id)` returns the index + 1 of the class's table, and builds
it at the first call:

1. `kqvm_rtti_virtual_method_slots` gives the list of slots (8.6);
2. for each slot, `kqvm_rtti_resolve_virtual_impl` finds the class that implements it;
3. the function is looked up under the symbol `Class@method` by `kqvm_vm_find_fn`: in the
   program module, then in each loaded module (`prog->modules`, or the libraries of the
   `prog->dynlibs` registry). A method of a class of a `.kqd` is therefore reached by
   `callm` like any other ([6.9](06-calls.md#69-function-references-and-modules)).

**Why an index, not an address.** A table in the heap would have to be rooted and moved by
compaction. In C memory, it costs the collector nothing, and the object's word is not a
heap address: nothing to follow, nothing to rewrite.

**The word belongs to the VM that wrote it.** Each VM numbers its tables in the order it
builds them. An object copied to the heap of another actor (message argument, reply,
forwarded exception) arrives with its first word reset to 0 by the copy (`deepcopy.c`).
`kqvm_vm_object_vtable_word` reads the word; if it is 0, it reads the class in the block
header, takes this VM's index and writes it into the object.

**The heap vtables.** `kqvm_cpu_get_or_build_vtable` also builds, in the CPU's heap, a
vtable of code addresses, kept in the CPU's cache (`vtable_cache_*`, `vtable_index_*`, a
root of collection and compaction). Only two users remain:
`kqvm_cpu_throw_exception_with_message` (an exception raised by a native), and
`kqvm_cpu_new_class_instance` on a CPU without a VM (unit tests). The address it writes at
word 0 of an exception is replaced by the VM's word when the exception is re-raised in
the VM (`kqvm_vm_reraise_uncaught`, [9.8](09-exceptions.md#98-stack-trace-and-cause)).

## 8.5 Method calls

| Instruction | Form | Function called |
|---|---|---|
| `callk d, f` | iABx | function `Bx` of the current module, without dispatch: non-virtual method, constructor, `super<B>.m()`; this is the form the compiler emits for a direct call |
| `callb d, f` | iABx | the same thing (`mod->fns[Bx]`); assembler mnemonic for a base method |
| `callm d, m` | iABx | slot `Bx` of the table of the object `R[d+1]` |

All three enter the function through `ENTER_CALL`: the callee's window starts at slot
`d + 1`, `self` is its slot 0, the result comes back in `R[d]`
([6.3](06-calls.md#63-the-call-forms)). The linker writes the method's slot number into `Bx` of
`callm`; an actor call names an entry of `K[]` that holds the slot, bit 63 set
([15](15-actors.md)).

`L_CALLM`:

```mermaid
flowchart TB
    S(["callm d, slot"]) --> N{"R[d+1] null?"}
    N -->|yes| NPE(["koloq_null_pointer_exception"])
    N -->|no| W["word = kqvm_vm_object_vtable_word<br/>(rebuilt if 0)"]
    W --> H{"bit 0 of the word?"}
    H -->|"0: object"| T["table = vtables[INDEX1(word) - 1]<br/>function = fns[slot]"]
    H -->|"1: view"| V["off = word >> 1 ; start = self - off<br/>table of the real class (word at the start)<br/>secondary = kqvm_vm_secondary(table, off)"]
    V --> SH["self = start + shifts[slot]<br/>tag of self = self_types[slot]<br/>function = fns[slot] of the secondary"]
    T --> E{"function NULL or<br/>slot outside the table?"}
    SH --> E
    E -->|yes| F(["fault"])
    E -->|no| C(["ENTER_CALL"])
```

**The secondary table** (`kqvm_vm_secondary_t`). A virtual call through a view names a slot
of the **parent's** table (the compiler only knows the type `P2`).
`kqvm_vm_secondary(vm, vt, off)` builds once, for the real class and the parent whose
hidden word is at `off` (`kqvm_vm_base_at`), and stores in `secondaries`:

| Field | For each slot of the parent's table |
|---|---|
| `fns[j]` | the function the real class executes for this slot |
| `shifts[j]` | the shift of `self` from the start of the object to the subobject that implements the method (`kqvm_rtti_subobject_offset - 8`); by default the hidden word itself |
| `self_types[j]` | the class of this subobject, the tag `self` receives |

Thus `p.tag()` on a `P2` view of a `D` that does not override `tag` calls `P2@tag` with
`self` = the view; if `D` overrode `tag`, it would call `D@tag` with `self` = the object,
tagged `D`.

**A walk-through.** `var g : int32 = d.get(2)`:

```
mov   r7, d                       ; self in the window that starts at r7
mov   (int32) r8, 2               ; k
callm r6, slot0                   ; r6 = the result
mov   g, r6
```

In `D@get(self : D, k : int32)`, `self` is slot 0 and `k` slot 1 of its own window, which
are slots 7 and 8 of `main`'s window. The return copies the callee's `R[A]` into the
caller's `R[6]` ([6.4](06-calls.md#64-the-return)).

**Method and function values.** A function taken as a value is a function reference
(`loadfn`, `KQVM_FNREF`) and is called through `callr` ([6.9](06-calls.md#69-function-references-and-modules)).

## 8.6 Order of virtual methods

Only the methods marked `KQVM_MODIFIER_VIRTUAL` in the RTTI have a slot. The slot number is
fixed by `kqvm_rtti_virtual_method_slots`; the linker writes the same number into the
operand of `callm`, and both must follow the same order:

1. first the virtual methods of the parents, in `extends` order, recursively;
2. then the virtual methods the class introduces, in declaration order.

A name already present does not create a slot: an `override` reuses the parent's slot. The
comparison is made on the **text** of the name (mangled name included). The number of
slots of a hierarchy is not bounded: the list grows as needed.

```
class Shape           { virtual fn area() ; virtual fn name() }
class Sq extends Shape { override fn area() ; virtual fn extra() }

slots of Shape: 0 = area, 1 = name
slots of Sq   : 0 = area (Sq@area), 1 = name (Shape@name), 2 = extra (Sq@extra)
```

For each slot, `kqvm_rtti_resolve_virtual_impl` finds the class that implements it: the
virtual methods of the instantiated class first, then its parents in order, depth first;
the first one found wins. The function is then looked up under the symbol
`Class@method`. A slot with no function found stays `NULL`: the call faults.

## 8.7 The actor, a class like any other

An actor uses exactly the layout of a class: `kind` is `KQVM_TDK_CLASS`, and an `is_actor`
flag tells it apart (`kqvm_rtti_is_actor_class`).

| Point | Behaviour |
|---|---|
| Built-in parent of actors | It is not a class for the RTTI (no entry, or an entry of another kind). Size, field offsets, subobjects and virtual methods **skip** it: it brings nothing. |
| Instance | Allocated by `kqvm_vm_actor_spawn` in the **actor's** heap (`kqvm_cpu_new_class_instance`), its vtable word written from the actor's VM, and kept in `actor->instance_addr`. |
| Lifecycle methods | `__init_fields__`, `init`, `onStart`: `kqvm_actor_lifecycle_slot` looks up the slot by its (demangled) name, then `kqvm_vm_lifecycle_fn` reads the function in the table of the actor's VM. |
| `self` of a message | Set by the VM in slot 0 of the window, tagged `ADDRESS`; for a method of a following parent, it is the view of that parent (`kqvm_vm_self_view`). The instance is held by `actor->instance_addr`. |
| Reference | The caller's slot carries `KQVM_TYPE_ACTOR_REF` and the actor's identifier, not an address. `istype`/`isfrom` test it as the class the actor was created with (`kqvm_actor_class_of`); `cast<Peer>(a)` checks this class and raises `koloq_type_cast_exception` otherwise. |
| `clone` and copy between heaps | Never duplicate an actor: it is an identity, not a value. |
| Compaction | A field of actor type holds an identifier, not an address: it is neither followed nor rewritten ([12.4](12-compaction.md#124-heap-slots-precise-or-ambiguous)). |

Sending, scheduling and supervision: [15](15-actors.md) and [16](16-supervision.md).

## 8.8 `cast`, `istype`, `isfrom`, `isa` on classes

| Instruction | On a class reference |
|---|---|
| `cast d, T` (`L_CAST`) | dynamic type read in the header (`kqvm_vm_dynamic_type`); if it is neither `T` nor derived from `T`, `koloq_type_cast_exception` ("class cast failed"); otherwise the slot receives the subobject of `T` and the tag `T`. A null reference stays null. |
| `istype d, T` | true if the dynamic class **is** `T` |
| `isfrom d, T` | true if it is `T` or derives from it (`kqvm_rtti_is_from`) |
| `isa d, s, t` | like `isfrom`, the type being the value of `R[t]` |

A `cast` of an `ADDRESS` slot to a class (the `self` of an actor message) returns the view
of that class (`kqvm_vm_self_view`) and retags the slot, except for an actor class, whose
slot stays an address. The other conversions of `cast` are described in
[03](03-types-and-rtti.md).

## 8.9 Invariants to preserve

- **The vtable word is an index of the executing VM**, never an address: every copy of an
  object to another heap resets it to 0, and `kqvm_vm_object_vtable_word` rebuilds it from
  the header. An address written there would be read as an index.
- **A vtable word is even, a hidden word odd.** `KQVM_VTABLE_WORD` shifts one bit to the
  left; changing this rule breaks the distinction made by `callm`, `cast` and the
  collector.
- **A single layout rule.** Size, offsets, subobjects, hidden words and the GC walk all go
  through `kqvm_rtti_place_parent` and `kqvm_rtti_field_storage_size`; the compiler computes
  the same thing. Never recompute a field offset by hand.
- **The slot order is a contract with the compiler and the linker**: parents first, then
  new methods, with no duplicate name.
- **A parent that is not a class contributes nothing.** Subtracting 8 from its size (0)
  would overflow the computation and shift every field.
- **Every new instance receives its hidden words** (`kqvm_cpu_write_hidden_words`):
  without them, a view would read as an object with no table.
- **A view is made by `cast`**, never by an addition: only `cast` (or
  `kqvm_vm_self_view`) computes the subobject from the dynamic class.
- **An instance held by C code across an allocation is rooted** (`kqvm_cpu_root_push`): the
  GC ignores the C stack.
- **Everything that unloads code** changes `unload_generation`, which
  `kqvm_cpu_get_or_build_vtable` compares to empty the CPU's cache.

## 8.10 Testing

| Test | What it covers |
|---|---|
| `tests/test_vm_objects.c` | `newobj`, fields through the field table, constructor and virtual method on hand-written programs |
| `tests/test_vm_views.c` | views: `cast` to a following parent and back, virtual call through a view (secondary table, shifted `self`), `isfrom` and `==` through a view |
| `tests/test_vm_modules.c` | methods and functions of loaded modules |
| `tests/test_vm_actors*.c` | actor instance, lifecycle methods |
| conformance programs `12_classes`, `13_inheritance`, `14_polymorph` (`tests/vm/lang/programs`) | constructors, multiple inheritance, polymorphism on compiled code |
