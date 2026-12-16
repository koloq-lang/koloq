/* Copyright (c) 2026 Koloq contributors
 * SPDX-License-Identifier: MIT OR Apache-2.0 */
#ifndef KQVM_RTTI_H
#define KQVM_RTTI_H

#include <stddef.h>
#include <stdio.h>

#include "kqvm/types.h"

/* RTTI: the type descriptor table (every type kind the loader parses --
 * see kqvm_type_desc_kind_t), plus per-function local/parameter
 * (offset -> type_id) tables. Confirmed against a real
 * kqc-compiled program (not just the docs): only values that flow
 * through PUSH/POP/RESV on the true operand stack carry an inline type
 * tag (the compiler has no way to know, ahead of time, what a runtime
 * push will hold) -- named local variables and parameters do NOT: they
 * live in a raw, tightly-packed FP-relative frame (`SUB SP,SP,N`, no
 * tag, no alignment padding beyond the type's own size) and their
 * declared type is described entirely by RTTI, resolved by (containing
 * function, FP-relative byte offset). MOV_REG_MEM's "no override" case
 * is this lookup, not a rare/deferred edge case -- it is how every
 * local-variable read compiles: a kqc-compiled program faults without
 * it. See doc/format/rtti.md section 8 for the Functions Table this is
 * parsed from.
 *
 * Struct, class, enum, tuple and variant descriptors (field lists,
 * parents, methods) are registered by the loader through
 * kqvm_rtti_set_struct / kqvm_rtti_set_class / etc. (see loader.c).
 */

/* Which of kqvm_type_desc's kind-specific fields are populated. Needed
 * once a single type-id space holds more than one registered kind
 * (ARRAY and CLASS/ACTOR share the same flat `entries[]` table, indexed
 * by type_id) -- without it, a class-typed register's field-access path
 * could misinterpret an array descriptor's `element_type_id` as a
 * parent/field list, or vice versa.
 */
typedef enum kqvm_type_desc_kind {
    KQVM_TDK_NONE = 0,
    KQVM_TDK_ARRAY,
    KQVM_TDK_CLASS,
    KQVM_TDK_TYPEDEF,
    KQVM_TDK_STRUCT,
    KQVM_TDK_TUPLE,
    KQVM_TDK_VARIANT,
    KQVM_TDK_FUTURE,
    KQVM_TDK_ENUM,
    KQVM_TDK_POINTER,
    KQVM_TDK_FUNCTION
} kqvm_type_desc_kind_t;

typedef struct kqvm_field_desc {
    kqvm_type_id_t type_id;

    /* Name (string pool index) and modifier bitmask (KQVM_MODIFIER_*,
     * declared below alongside kqvm_method_desc_t, which already uses the
     * same convention) -- both 0/unset by default (kqvm_rtti_set_struct/
     * _set_class leave every field this way; only a REAL class/struct
     * field parsed by the loader gets real values, via the separate
     * kqvm_rtti_set_field_meta setter below). Used by `lang.rtti`'s own
     * field introspection -- a caller of kqvm_rtti_set_struct/_set_class
     * (hand-built test RTTI, which never needs a field's own name) can
     * leave them unset, since these two are genuinely optional metadata,
     * not load-bearing for anything else in this struct (field
     * WIDTH/OFFSET resolution uses `type_id` alone).
     */
    uint32_t name_idx;
    uint32_t modifiers;
} kqvm_field_desc_t;

/* One arm of a VARIANT (`variant<0:int32, 1:float32, 2:bool>`):
 * `tag_value` is the discriminant value that selects it, `type_id` the
 * type stored when active.
 */
typedef struct kqvm_variant_arm {
    uint32_t tag_value;
    kqvm_type_id_t type_id;
    /* A case that is a struct or a tuple, resolved once by kqvm_rtti_freeze, or by the import of
     * the library that brings the variant: what a read of the case takes. `boxed_pointer`, the
     * tag of the pointer to its bytes, 0 when it is none, or is not resolved (the read then
     * computes the three: a pointer type a later library brings). Read with facts_valid only. */
    kqvm_type_id_t boxed_pointer;
    kqvm_type_id_t boxed_type;    /* the case's type through typedefs */
    uint32_t boxed_size;
} kqvm_variant_arm_t;

/* One member of an ENUM: its name (a string index) and value. */
typedef struct kqvm_enum_member {
    uint32_t name_idx;
    int32_t value;
} kqvm_enum_member_t;

/* A class method entry, as listed in the CLASS/ACTOR type's own RTTI
 * method table (doc/format/rtti.md section 5.3) -- `name_idx` is the
 * method's OWN name (e.g. "area_sc938c42c37", a compiler-mangled
 * identifier that must be treated as an opaque string, never
 * reconstructed or guessed), NOT the "ClassName@methodName" form a
 * Functions Table entry's own name carries -- that combined symbol is
 * built at vtable-construction time from a resolved class's name_idx
 * plus a method's name_idx (kqvm_rtti_resolve_virtual_impl /
 * kqvm_rtti_virtual_method_slots).
 */
#define KQVM_MODIFIER_VIRTUAL 1u
#define KQVM_MODIFIER_STATIC 2u
#define KQVM_MODIFIER_PRIVATE 4u
#define KQVM_MODIFIER_PUBLIC 8u
#define KQVM_MODIFIER_PROTECTED 16u
/* A method entry that declares a signal: no code, and no slot in the virtual method table. */
#define KQVM_MODIFIER_SIGNAL 32u
/* A field left out of a copy, and evaluated again after it. */
#define KQVM_MODIFIER_TRANSIENT 64u
/* A method entry without code, of an abstract class: its slot is filled by a subclass's redefinition. */
#define KQVM_MODIFIER_ABSTRACT 128u

typedef struct kqvm_method_desc {
    uint32_t name_idx;
    uint32_t modifiers; /* bitmask of KQVM_MODIFIER_* */
    /* The method's own FUNCTION type -- `fn(params) -> ret`, allocated its
     * own type id by the compiler, and what
     * `lang.rtti.signature(MethodInfo)` hands back. 0 when the producing
     * toolchain wrote none. Read-and-discarded by the loader until the
     * FUNCTION kind existed to point it at. */
    kqvm_type_id_t signature_type_id;
} kqvm_method_desc_t;

typedef struct kqvm_type_desc {
    kqvm_type_desc_kind_t kind;
    /* A type imported from a `.kqd` since unloaded (dynlib_load.c, doc/vm/
     * dev/15, 15.14): still described -- objects of it may outlive the
     * library, and the GC must still trace them -- but no longer found by
     * name. */
    uint8_t retired;
    /* An ACTOR class, as the file's own kind byte distinguishes it
     * (TypeKind.ACTOR, "reuses the class layout, distinct kind").
     *
     * A FLAG rather than a separate `kind`, precisely because the layout IS
     * the class layout: fields, methods, vtable, inheritance and the GC's own
     * field walk all treat the two identically, and 44 places in this VM ask
     * `kind == KQVM_TDK_CLASS`. Only one consumer needs to tell them apart --
     * `clone`, which must never duplicate an actor identity -- so the
     * distinction is carried beside the kind instead of splitting it.
     */
    uint8_t is_actor;
    /* A FUTURE that is a `stream<T>`'s handle (the file's kind 17, STREAM): read and handled as a
     * future; a call whose result it is opens a stream, held until its first read. */
    uint8_t is_stream;
    /* An ENUM marked `#flags` (the file's kind 18, FLAGS_ENUM): read and handled as an enum; its
     * values are sets of its members' bits, and RTTI reports its own kind. */
    uint8_t is_flags;
    /* An INTERFACE or an ACTOR_INTERFACE (the file's kinds 15 and 16; the second
     * has is_actor as well): a class without fields, loaded as one so that it is
     * placed, traced and dispatched as a class parent. */
    uint8_t is_interface;
    /* A class of an `exclusive class` (doc/format/rtti.md section 9 bis, `XCLS`): what the unit's
     * block lists, then what rule 4 makes so at load (kqvm_rtti_mark_exclusive). Never an actor
     * class. `clone`, a copy to an actor and `serialize` refuse such an object. */
    uint8_t exclusive;
    /* A placeholder's (EXTERNAL, kind NONE) expected kind: the file's kind byte of
     * the type it stands for, 0 when the writer did not know it. */
    uint8_t expected_kind;
    /* The reclaim of an unloaded library's entries (dynlib_load.c, doc/vm/dev/17): the last release
     * cycle of the frozen region that reached the type (its epoch's low 32 bits: a marker met an
     * object or a typed value of it, a copy made one), how many values in transit hold it, and
     * how many times the entry was freed (TypeInfo carries it, kqvm_rtti_census_*). Written by
     * the markers and the copies of every thread: relaxed atomics. */
    uint32_t census;
    uint32_t held;
    uint32_t generation;
    /* The load whose own type this is (its handle id, kqvm_dynlib_t.id), 0 for a type of the
     * program or one shared by name: two classes of one name are one class, unless they are
     * the own types of two loads (two versions of one module loaded together). */
    uint32_t owner_load;
    uint32_t name_idx; /* this type's own name (string pool index) */
    /* The name the source writes (`net.TcpStream` for `net_TcpStream`), from the RTTI's `tnam`
     * block (rtti.md section 9 bis), 0 when the block gives none: for display only -- every
     * search by name keeps `name_idx`. */
    uint32_t written_idx;

    kqvm_type_id_t element_type_id; /* ARRAY, FUTURE (the T of future<T>, rtti.md section 5.3's FUTURE payload), or POINTER (the T of pointer<T>) */
    uint32_t fixed_size;           /* ARRAY only: 0 = dynamic, >0 = fixed element count */

    /* CLASS/ACTOR only. Object layout (doc/format/rtti.md section 5.3,
     * "Class layout"): an 8-byte vtable pointer at offset 0, then parent
     * sub-objects (each recursively laid out the same way, own vtable
     * slot excluded -- see kqvm_rtti_class_field_at_offset), then this
     * class's own fields, each 4-byte aligned. A field's own storage
     * size is kqvm_rtti_field_storage_size: primitive-sized for a
     * primitive field, 4 bytes for an enum, the full inline size for a
     * struct/tuple/variant field (value semantics) or a typedef to one,
     * and 8 bytes (a plain ADDRESS) for a class/array/future or any other
     * reference-typed field (an object is never stored inline).
     */
    /* TYPEDEF (`Name : base_type`) reuses this same field: exactly one
     * entry, the aliased type -- unifying TYPEDEF's single-parent chain
     * and CLASS's `extends` list under one generic ancestor-walk
     * (kqvm_rtti_is_from): a single recursive walk shared by both kinds,
     * so a typedef of a class and the class itself answer IS_FROM
     * through the same code.
     */
    kqvm_type_id_t* parent_type_ids;
    uint32_t parent_count;
    /* STRUCT reuses this too: field list only, no vtable slot and no
     * parent_count (plain structs don't inherit) -- see
     * kqvm_rtti_struct_field_at_offset for the (different, no-vtable-
     * prefix) layout rule this implies.
     */
    kqvm_field_desc_t* fields;
    uint32_t field_count;
    kqvm_method_desc_t* methods;
    uint32_t method_count;

    /* VARIANT only: the discriminant/arm list, resolved dynamically by
     * the CURRENT tag value at read/write time -- see
     * kqvm_rtti_variant_type_by_tag and its caller for why this can't be
     * a static field-offset table like STRUCT/TUPLE/CLASS.
     */
    kqvm_variant_arm_t* variant_arms;
    uint32_t variant_arm_count;

    /* ENUM only: its members, in declaration order -- not needed to run a
     * program (an enum value is a plain int32), but `serialize` folds them
     * into a type's schema hash, so renaming or reordering them invalidates
     * a stream. */
    kqvm_enum_member_t* enum_members;
    uint32_t enum_member_count;

} kqvm_type_desc_t;

typedef struct kqvm_local_desc {
    int32_t offset;        /* FP-relative byte offset, matches a MEM operand's displacement */
    kqvm_type_id_t type_id;
    /* Bytecode PC range [block_start, block_end] this declaration is
     * ACTUALLY live for, BOTH BOUNDS INCLUDED: block_end is the offset of
     * the block's last byte, as the assembler writes it (end address - 1),
     * so a pc is in the block when `block_start <= pc <= block_end`.
     * {0, UINT32_MAX} for a parameter or a
     * function-top-level local (always in scope). A nested block's own
     * local carries its owning block's real range (`block_offset`/
     * `block_end_offset`, doc/format/rtti.md section 8, parsed but
     * previously discarded by the loader -- see kqvm_rtti_resolve_local's
     * own doc comment for why this matters: the compiler's own stack-
     * slot allocator reuses the SAME FP-relative offset across sibling
     * (non-overlapping) blocks, so `offset` alone can name more than one
     * local -- only the range disambiguates which one is actually live
     * at a given PC: a lookup by stack address must match both the
     * offset and the PC range.
     */
    uint32_t block_start;
    uint32_t block_end;
    uint32_t name_idx; /* its compiled (mangled) name, string pool index -- the debugger's */
} kqvm_local_desc_t;

typedef struct kqvm_function_desc {
    uint32_t start_offset; /* text-section-relative byte range [start, end], end = the function's last byte */
    uint32_t end_offset;
    uint32_t name_idx;        /* this function's own compiled name (string pool index) --
                                * "ClassName@methodName" for a method, a mangled plain
                                * name otherwise. */
    kqvm_local_desc_t* locals; /* params + locals + all block-locals, flattened */
    uint32_t local_count;
    /* How many of `locals`' FIRST entries are parameters (doc/format/
     * rtti.md section 8's own `param_count` wire field, parsed by the
     * loader for ACTOR_SPAWN:
     * capturing a constructor call's arguments needs to know how
     * many explicit params a target method takes -- `param_count - 1`
     * for an instance method, since `locals[0]` is always the implicit
     * `self`). 0 for a hand-built RTTI table that never sets it
     * (kqvm_rtti_reserve_functions zero-initializes every entry), which
     * degrades safely to "0 explicit params known" rather than reading
     * garbage.
     */
    uint32_t param_count;
    /* This function's declared return type, or KQVM_TYPE_NONE (255) for
     * a void method -- doc/format/rtti.md section 8's own
     * `return_type_id` wire field, likewise parsed by the loader for
     * ACTOR_CALL_WAIT: a blocking
     * actor call's caller must reserve a correctly-sized/-typed reply
     * slot (RESV) BEFORE the callee runs, exactly like an ordinary
     * value-returning call's own caller-reserves-the-slot convention
     * (kqvm_rtti_type_size/kqvm_primitive_slot_size already size it from
     * this same tag). 0 for a hand-built RTTI table that never sets it
     * is numerically INT8, not NONE -- callers that care about the
     * void case must set this explicitly to KQVM_TYPE_NONE, not rely on
     * zero-initialization the way param_count safely can.
     */
    uint32_t return_type_id;
} kqvm_function_desc_t;

/* A global variable, keyed by its fully-resolved runtime address (the
 * loader adds the segment base -- 0 for DATA, data_size+pool_size for
 * BSS, per doc/format/rtti.md section 6 -- to the RTTI globals table's
 * per-entry offset once, at load time). This is the SAME absolute
 * address a MOV_REG_MEM/MOV_MEM_REG operand's "address base" bytes
 * encode directly on the wire for a global read/write (confirmed against
 * a real kqc-compiled program: `[__initialized__nxroot]` encodes address
 * 0, exactly the first DATA-segment global).
 */
/* A global's flags (doc/format/rtti.md section 6). */
#define KQVM_GLOBAL_CONSTANT 0x01u  /* a module's `val`: only its `__init__` writes it */
#define KQVM_GLOBAL_FROZEN   0x02u  /* its value is frozen by `__init__`: every actor reads it in place */

typedef struct kqvm_global_desc {
    uint64_t address;
    kqvm_type_id_t type_id;
    uint32_t size;
    uint32_t name_idx; /* its name, string pool index -- the debugger's */
    uint8_t flags;     /* KQVM_GLOBAL_CONSTANT, KQVM_GLOBAL_FROZEN */
} kqvm_global_desc_t;

/* Per-type answers that are pure functions of the type table and were
 * being recomputed on every single use. Three call sites made this worth
 * a table: the tagged-stack codec asks kqvm_rtti_is_value_composite on
 * EVERY push and pop of a non-primitive, and the GC's field walk asks
 * both kqvm_rtti_field_storage_size and "is this field a reference?" once
 * per field per live object per collection. A sampling profile of the
 * `map` row attributed ~5 % to kqvm_rtti_is_value_composite alone and
 * another ~4 % to the two size helpers.
 *
 * Filled ONCE, eagerly, by kqvm_rtti_freeze (the loader calls it after the
 * RTTI section is parsed) -- never lazily from a getter. The table is
 * shared by every actor CPU across worker threads, so a getter that wrote
 * to it would be a data race; this way the hot paths only ever read.
 * Every kqvm_rtti_set_* drops `facts_valid` back to 0, and each getter
 * falls back to computing the answer exactly as it always did, so a
 * table that is never frozen (every unit test that builds RTTI by hand)
 * behaves identically -- just uncached.
 */
typedef struct kqvm_type_facts {
    uint8_t value_composite;  /* kqvm_rtti_is_value_composite */
    uint8_t reference_field;  /* laid out as an 8-byte handle -> the GC must trace it */
    uint32_t storage_size;    /* kqvm_rtti_field_storage_size */
    uint32_t type_size;       /* kqvm_rtti_type_size */
    /* The id of a registered `pointer<T>` whose pointee is this
     * type, or 0 -- the tag `alloc R, T` gives R for a by-value T. */
    kqvm_type_id_t pointer_to;
    uint8_t is_enum;          /* kqvm_rtti_is_enum (through typedefs) */
    uint8_t holds_id;         /* kqvm_rtti_holds_id: 8 bytes that are a number, not an address */
    uint8_t holds_arrays;     /* kqvm_rtti_holds_arrays: a value composite with an array inside */
    /* What kqvm_array_load makes of an array header that stores this id -- its type
     * through typedefs, the element type and the element size; `array_ok` 0 when the id names
     * no type the load can read an array of (kqvm_array_load then computes it, and refuses) */
    uint8_t array_ok;
    kqvm_type_id_t array_type;
    kqvm_type_id_t array_element_type;
    uint32_t array_elem_size;
} kqvm_type_facts_t;

/* P8.2: what the collector does at one offset of an object or a by-value
 * composite -- the field walk of trace.c (kqvm_gc_scan_class /
 * kqvm_gc_scan_struct_fields), answered once per type at freeze instead of
 * once per field of every live object of every collection. `inline_type` 0:
 * an 8-byte reference to read and follow (a field that is a reference and
 * not an id); otherwise the value composite laid out in place there, scanned
 * as that type. A field that is neither has no entry. */
typedef struct kqvm_trace_slot {
    uint32_t offset;
    kqvm_type_id_t inline_type;
} kqvm_trace_slot_t;

/* P8.2: where a type's trace list sits in the table's `trace_slots`.
 * Kept out of kqvm_type_facts_t, which every push and pop of a user-typed
 * slot reads: a larger fact cost cmp_struct 4 % of cycles. */
typedef struct kqvm_trace_range {
    uint32_t first;
    uint32_t count; /* KQVM_TRACE_NONE: no list, walk the fields */
} kqvm_trace_range_t;
#define KQVM_TRACE_NONE UINT32_MAX

/* The signature of a function value a type holds (`fsig`, doc/format/rtti.md section 9 bis): the
 * member `member` of `owner` -- a field's rank among its type's own fields, a tuple element's or a
 * variant arm's rank, 0 for an array's element -- has the FUNCTION type `function_type`. */
typedef struct kqvm_fsig {
    kqvm_type_id_t owner;
    uint32_t member;
    kqvm_type_id_t function_type;
} kqvm_fsig_t;

typedef struct kqvm_rtti_table {
    kqvm_type_desc_t* entries;
    size_t capacity; /* number of user type ids representable, starting at KQVM_USER_TYPE_ID_START */
    /* Past the highest entry any setter reserved: every entry from here to `capacity` is
     * zero. A walk over the types stops here, so a large table (`kqvm --type-table`) is
     * never read whole. */
    size_t used;
    /* Entries [0, committed) have memory behind them: all of them for a table from the
     * heap; for a reserved one (`reserved`, a large table: kqvm_rtti_init) the pages its
     * types were written to, the rest only address space, as the VM's arena (pal.h). At
     * least `used`; nothing reads at or past it -- kqvm_rtti_get answers a zero entry. */
    size_t committed;
    int reserved;            /* `entries` and `facts` come from pal_mem_reserve */

    kqvm_type_facts_t* facts; /* `capacity` entries (`committed` backed), or NULL -- see kqvm_type_facts_t */
    int facts_valid;         /* 0 until kqvm_rtti_freeze, and again after any kqvm_rtti_set_* */
    /* How many entries (from index 0) have their facts computed. The cache
     * answers only below it: kqvm_rtti_freeze sets it just past the highest
     * registered type, and a `.kqd` import raises it once it has computed
     * the facts of the types it added above (kqvm_rtti_compute_facts_range),
     * so a type being imported is never answered from a stale slot. */
    size_t facts_count;
    size_t frozen_used;      /* the types of the program: those past it were imported at run time */
    /* The program's types by name, built by kqvm_rtti_freeze: an open-addressing table of
     * `name_index_size` (a power of two, 0 when there is none) entries, each 0 or an index of
     * `entries` plus one. Of two types of one name it holds the first. It answers only while
     * `facts_valid`, and only for the types below `frozen_used`, whose names never change. */
    uint32_t* name_index;
    size_t name_index_size;
    /* P8.2: every frozen type's trace list, one block (kqvm_trace_slot_t),
     * and per type its range there -- built by kqvm_rtti_freeze only, NULL
     * until then. A type at or above `trace_range_count` (one a `.kqd`
     * import added) has no list: the collector walks its fields. */
    kqvm_trace_slot_t* trace_slots;
    size_t trace_slot_count;
    kqvm_trace_range_t* trace_ranges;
    size_t trace_range_count;
    /* Model B (kqvm_rtti_place_parent): every frozen class's hidden words, as
     * absolute offsets, one block and per type its range -- built with the
     * trace lists; a range of count 0 is the common case (no later parent),
     * KQVM_TRACE_NONE a type without a list (kqvm_rtti_hidden_words walks it). */
    uint32_t* hidden_words;
    kqvm_trace_range_t* hidden_ranges;
    size_t hidden_range_count;

    /* Names beyond `string_count`: a `.kqd` library's own strings, reached
     * through its registry (dynlib_load.c) without growing -- and so
     * without ever reallocating -- this table's array while other actors
     * read it. NULL for every table but a program's that loaded one. */
    const char* (*string_ext)(const void* ctx, uint32_t idx);
    const void* string_ext_ctx;

    /* `lang.reflect.Any` and the offset of its `_box`, the handle of the VM's box of its value
     * (reflect_boxes.h): a copy of an Any gets a box of its own (deepcopy.c). Located once by
     * kqvm_rtti_freeze; 0 when the program has no such class. */
    kqvm_type_id_t reflect_any_class;
    uint32_t reflect_any_addr_offset;

    /* base/map.kqa's `__koloq_map_buckets`, the array of a map's slots, located
     * once by kqvm_rtti_freeze (0 when the program links no map). A slot's
     * `value` word is declared `ptr` but holds the value ITSELF -- a reference
     * or a plain number, told apart by the `val_kind` beside it -- and a slot
     * counts only when its `meta` says it is used (map_layout.h): the
     * collector reads the array by those rules, never as a plain array of
     * structs. */
    kqvm_type_id_t map_buckets_type_id;
    /* base/map.kqa's `__koloq_map_header`: the collector marks its entries array
     * and its index by map_layout.h's offsets, not by its declared fields. */
    kqvm_type_id_t map_header_type_id;

    /* `pointer<T>` for a primitive T (`alloc R, int32`), filled
     * by kqvm_rtti_freeze; 0 where the program registers none. */
    kqvm_type_id_t prim_pointer_to[KQVM_USER_TYPE_ID_START];

    kqvm_function_desc_t* functions;
    size_t function_count;

    kqvm_global_desc_t* globals;
    size_t global_count;

    /* The RTTI section's string pool (doc/format/rtti.md section 4),
     * shared by every name_idx above -- owned, null-terminated C
     * strings (the raw .kqx file buffer they're decoded from doesn't
     * outlive the loader call, so each string is copied out).
     */
    /* The signatures of the function values the types hold, the program's then each library's,
     * in this table's ids (kqvm_rtti_add_fsigs). */
    kqvm_fsig_t* fsigs;
    uint32_t fsig_count;
    uint32_t fsig_cap;

    char** strings;
    uint32_t string_count;
} kqvm_rtti_table_t;

int kqvm_rtti_init(kqvm_rtti_table_t* table, size_t capacity);

/* `committed` read by any actor while a `.kqd` import raises it. It only grows, and an actor
 * reads only the entries of types it already knows, below either value: the answer is right,
 * but a plain access is a data race. Relaxed atomics, a volatile access under MSVC (as
 * KQVM_HEAP_USED, memory.h). */
/* A type's `written_idx`, which a `.kqd` import may set on a program's type while actors read it
 * (it only goes from 0 to a name, once): relaxed atomics, as `committed` below. */
#if defined(_MSC_VER)
#define KQVM_RTTI_WRITTEN(d) (*(volatile const uint32_t*)&(d)->written_idx)
#define KQVM_RTTI_WRITTEN_SET(d, v) ((void)(*(volatile uint32_t*)&(d)->written_idx = (uint32_t)(v)))
#else
#define KQVM_RTTI_WRITTEN(d) __atomic_load_n(&(d)->written_idx, __ATOMIC_RELAXED)
#define KQVM_RTTI_WRITTEN_SET(d, v) __atomic_store_n(&(d)->written_idx, (uint32_t)(v), __ATOMIC_RELAXED)
#endif

#if defined(_MSC_VER)
#define KQVM_RTTI_COMMITTED(t) (*(volatile const size_t*)&(t)->committed)
#define KQVM_RTTI_COMMITTED_SET(t, v) ((void)(*(volatile size_t*)&(t)->committed = (size_t)(v)))
#else
#define KQVM_RTTI_COMMITTED(t) __atomic_load_n(&(t)->committed, __ATOMIC_RELAXED)
#define KQVM_RTTI_COMMITTED_SET(t, v) __atomic_store_n(&(t)->committed, (size_t)(v), __ATOMIC_RELAXED)
#endif

/* `facts_count`, read by any actor (the facts getters, on every allocation and slot of a user
 * type) while a `.kqd` import moves it. An actor asks only about types it already knows: below
 * the value it reads, the facts are those the load that made the type computed, and above it the
 * getter computes them from the descriptors -- the answer is right, but a plain access is a data
 * race. Relaxed atomics, as `committed`: a plain load on x86-64 and ARM64. */
#if defined(_MSC_VER)
#define KQVM_RTTI_FACTS(t) (*(volatile const size_t*)&(t)->facts_count)
#define KQVM_RTTI_FACTS_SET(t, v) ((void)(*(volatile size_t*)&(t)->facts_count = (size_t)(v)))
#else
#define KQVM_RTTI_FACTS(t) __atomic_load_n(&(t)->facts_count, __ATOMIC_RELAXED)
#define KQVM_RTTI_FACTS_SET(t, v) __atomic_store_n(&(t)->facts_count, (size_t)(v), __ATOMIC_RELAXED)
#endif

/* The census of the types imported at run time (doc/vm/dev/17): `type_id` was reached in the release
 * cycle `epoch` -- a marker met an object or a typed value of it, or a copy made one. A type of the
 * program (below `frozen_used`) is never freed, and not noted; one store when the epoch changes. */
static inline void kqvm_rtti_census_note(const kqvm_rtti_table_t* rtti, kqvm_type_id_t type_id, uint32_t epoch) {
    if (rtti == NULL || epoch == 0 || type_id < KQVM_USER_TYPE_ID_START) {
        return;
    }
    size_t i = (size_t)type_id - KQVM_USER_TYPE_ID_START;
    if (i < rtti->frozen_used || i >= KQVM_RTTI_COMMITTED(rtti)) {
        return;
    }
    uint32_t* census = &rtti->entries[i].census;
#if defined(_MSC_VER)
    if (*(volatile const uint32_t*)census != epoch) *(volatile uint32_t*)census = epoch;
#else
    if (__atomic_load_n(census, __ATOMIC_RELAXED) != epoch) __atomic_store_n(census, epoch, __ATOMIC_RELAXED);
#endif
}

/* A value in transit (a message's argument, a reply: rt_actors.c) holds (`delta` 1) or lets go of
 * (-1) a type imported at run time: an entry held is never freed, as no marker walks a transfer. */
void kqvm_rtti_census_hold(const kqvm_rtti_table_t* rtti, kqvm_type_id_t type_id, int delta);
/* Whether `type_id` is a type imported at run time, one the census follows. */
static inline int kqvm_rtti_census_follows(const kqvm_rtti_table_t* rtti, kqvm_type_id_t type_id) {
    if (rtti == NULL || type_id < KQVM_USER_TYPE_ID_START) {
        return 0;
    }
    size_t i = (size_t)type_id - KQVM_USER_TYPE_ID_START;
    return i >= rtti->frozen_used && i < KQVM_RTTI_COMMITTED(rtti);
}

/* A type id as a value of `lang.rtti` (TypeInfo._id, FieldInfo and MethodInfo._owner_id): the
 * generation of an imported entry freed and taken again in the high 32 bits -- 0 until it is, the
 * value then the id itself -- so that a value kept from before names no other type (doc/vm/dev/17). */
static inline uint64_t kqvm_rtti_id_value(const kqvm_rtti_table_t* rtti, uint64_t id) {
    if (id > UINT32_MAX || !kqvm_rtti_census_follows(rtti, (kqvm_type_id_t)id)) {
        return id;
    }
    uint32_t generation = rtti->entries[(size_t)id - KQVM_USER_TYPE_ID_START].generation;
    return generation == 0 ? id : ((uint64_t)generation << 32) | id;
}

/* The type a `lang.rtti` value names: its low 32 bits; for an imported entry whose generation is not
 * the one the value carries -- freed since, perhaps another type now --, an id past the table, which
 * every getter answers as no type (as the natives' NOT_FOUND). */
static inline kqvm_type_id_t kqvm_rtti_value_id(const kqvm_rtti_table_t* rtti, uint64_t v) {
    kqvm_type_id_t id = (kqvm_type_id_t)v;
    if (!kqvm_rtti_census_follows(rtti, id)) {
        return id;
    }
    uint32_t generation = rtti->entries[(size_t)id - KQVM_USER_TYPE_ID_START].generation;
    return (uint32_t)(v >> 32) == generation ? id : (kqvm_type_id_t)UINT32_MAX;
}

/* Gives entries [0, count) (at most `capacity`) and their facts memory to write to, before a
 * writer fills them in place (a `.kqd` import). 1, or 0 when the system is out of memory. */
int kqvm_rtti_commit(kqvm_rtti_table_t* table, size_t count);

/* Precomputes the per-type facts above for every registered type id and
 * marks them valid. Idempotent, and safe to skip entirely -- skipping
 * only costs speed. Call it once, after the last kqvm_rtti_set_*.
 */
void kqvm_rtti_freeze(kqvm_rtti_table_t* table);

/* The id of a registered `pointer<T>` for `type_id`, or 0 when
 * the table holds none -- `alloc R, T` then keeps the tag T (hand-written
 * KQA that declares no pointer type). Read from the frozen facts; computed
 * by a scan for a table never frozen. */
kqvm_type_id_t kqvm_rtti_pointer_to(const kqvm_rtti_table_t* table, kqvm_type_id_t type_id);

/* Computes the facts of entries [lo, hi) (0-based indexes) and raises
 * `facts_count` to `hi` -- for types added to an already frozen table,
 * above everything it held before (a `.kqd` import). The caller makes sure
 * no other thread can ask about those ids yet. */
void kqvm_rtti_compute_facts_range(kqvm_rtti_table_t* table, size_t lo, size_t hi);

/* The index of a string equal to `s` in this table's own pool, or
 * UINT32_MAX. Linear; load-time only. */
uint32_t kqvm_rtti_find_string(const kqvm_rtti_table_t* table, const char* s);

/* True when `type_id`'s field storage is an 8-byte reference handle, so
 * a field of this type holds an address the GC must follow. Derived from
 * kqvm_rtti_field_storage_size's own rule: ENUM and STRUCT/TUPLE/VARIANT
 * are the only user-type kinds laid out at anything else.
 */
int kqvm_rtti_is_reference_field(const kqvm_rtti_table_t* table, kqvm_type_id_t type_id);
void kqvm_rtti_destroy(kqvm_rtti_table_t* table);

/* Registers `array_type_id` (>= KQVM_USER_TYPE_ID_START) as an array type
 * with the given element type and fixed size (0 = dynamic).
 */
void kqvm_rtti_set_array(kqvm_rtti_table_t* table, kqvm_type_id_t array_type_id,
                         kqvm_type_id_t element_type_id, uint32_t fixed_size);

/* Records `name_idx` (string-pool index) as an already-registered type's
 * own name, so kqvm_rtti_find_type_by_name can find it. The loader calls
 * this for the kinds whose setter takes no name (ARRAY, FUTURE), which
 * are registered nameless (name_idx 0) until it does: the map natives
 * look up base/map.kqa's `array<ptr,0>` bucket type by name (map_layout.h).
 */
void kqvm_rtti_set_type_name(kqvm_rtti_table_t* table, kqvm_type_id_t type_id, uint32_t name_idx);
/* The written name of a registered type, from the `tnam` block: 0 (nothing set) for a type the
 * table does not hold or a name outside its string pool -- the block is for display, and a
 * wrong entry is dropped rather than refusing the program. */
int kqvm_rtti_set_written_name(kqvm_rtti_table_t* table, kqvm_type_id_t type_id, uint32_t name_idx);

/* Registers `future_type_id` (>= KQVM_USER_TYPE_ID_START) as a FUTURE type
 * (rtti.md section 5.3: `future<T>`, payload is just `element_type_id`) --
 * the inner T that `actor_await_all`/`_any`(`_timeout`) (CALN natives) read
 * to know what element type to build their `array<T>` result as, given only
 * the INPUT `array<future<T>>`'s own type id.
 */
void kqvm_rtti_set_future(kqvm_rtti_table_t* table, kqvm_type_id_t future_type_id,
                          kqvm_type_id_t element_type_id);
/* As kqvm_rtti_set_future, the descriptor flagged a stream's (`is_stream`). */
void kqvm_rtti_set_stream(kqvm_rtti_table_t* table, kqvm_type_id_t stream_type_id, kqvm_type_id_t element_type_id);

/* Registers `type_id` as a POINTER (`pointer<T>`, rtti.md section 5.3:
 * payload is just the pointee's type id).
 *
 * The loader must register this entry, not just read it: without it a
 * `pointer<T>` type id in compiled code names nothing in the table. Two
 * consequences, both silent: a cast whose source register carries that tag
 * matches no branch and faults (`cast<string>(@p)` in vm/lang/07_pointer),
 * and a bare `[Rn]` dereference has no pointee type to resolve the read
 * with -- this entry is the only place the pointee type is recorded, and
 * the dereference recovers it from here.
 *
 * The pointee goes in `element_type_id`, shared with ARRAY and FUTURE:
 * all three are "a type with one type parameter", and nothing reads that
 * field without first checking `kind`.
 */
void kqvm_rtti_set_pointer(kqvm_rtti_table_t* table, kqvm_type_id_t pointer_type_id,
                           kqvm_type_id_t pointee_type_id);

/* NULL if `table` is NULL, type_id is out of range, or was never
 * registered.
 */
const kqvm_type_desc_t* kqvm_rtti_get(const kqvm_rtti_table_t* table, kqvm_type_id_t type_id);

/* Reverse lookup of kqvm_rtti_get: the type id whose own `name_idx`
 * decodes to exactly `name`, or 0 (never a valid user type id, always
 * >= KQVM_USER_TYPE_ID_START) if none matches. A program's own type
 * is found through `name_index`; one that a library brought, by a scan of the
 * entries past the program's, as is every type before kqvm_rtti_freeze.
 */
kqvm_type_id_t kqvm_rtti_find_type_by_name(const kqvm_rtti_table_t* table, const char* name);

/* Finds the function whose [start_offset, end_offset] range (inclusive) contains
 * pc_offset (a byte offset into the text section), or NULL.
 */
const kqvm_function_desc_t* kqvm_rtti_find_function(const kqvm_rtti_table_t* table, uint32_t pc_offset);

/* Reserves `count` global-variable slots for the caller (the loader) to
 * fill in directly via table->globals[i]; returns 0 on allocation
 * failure. table->globals is NULL / global_count is 0 until this is
 * called.
 */
int kqvm_rtti_reserve_globals(kqvm_rtti_table_t* table, size_t count);

/* Registers `class_type_id` (>= KQVM_USER_TYPE_ID_START) as a CLASS/ACTOR
 * type. `parent_type_ids`/`field_type_ids`/`methods` are copied (the
 * caller's arrays need not outlive the call); any may be NULL when its
 * count is 0. `name_idx` is this class's own name (0/absent is fine if
 * the caller never needs symbol construction -- e.g. a hand-built RTTI
 * table for a test that doesn't exercise vtables). Returns 0 on
 * allocation failure.
 */
int kqvm_rtti_set_class(kqvm_rtti_table_t* table, kqvm_type_id_t class_type_id, uint32_t name_idx,
                        const kqvm_type_id_t* parent_type_ids, uint32_t parent_count,
                        const kqvm_type_id_t* field_type_ids, uint32_t field_count,
                        const kqvm_method_desc_t* methods, uint32_t method_count);

/* Fills in a single OWN field's name/modifiers after kqvm_rtti_set_class/
 * _set_struct has already registered `type_id` (both leave every field's
 * name_idx/modifiers at 0/unset) -- separate from the bulk setters above
 * so every EXISTING caller (hand-built test RTTI, which has no use for a
 * field's own name) stays untouched; only the loader (a REAL field
 * parsed from a compiled program's own RTTI section) calls this, once
 * per field. Returns 0 if `type_id` isn't registered or `field_index` is
 * out of range for it.
 */
int kqvm_rtti_set_field_meta(kqvm_rtti_table_t* table, kqvm_type_id_t type_id, uint32_t field_index,
                             uint32_t name_idx, uint32_t modifiers);

/* Total heap allocation size for a fresh instance of `class_id`: the
 * 8-byte vtable pointer plus every field, inherited (recursively, via
 * parents) and own. 0 if `class_id` isn't a registered CLASS/ACTOR type.
 */
uint32_t kqvm_rtti_class_size(const kqvm_rtti_table_t* table, kqvm_type_id_t class_id);

/* Multiple inheritance: where the class parents of a class sit in an
 * instance. The
 * FIRST class parent's fields start right after the vtable word, at 8, and it
 * shares that word; every LATER class parent is 8-aligned and preceded by a
 * HIDDEN WORD holding its own offset from the object's start, shifted left by
 * one, with bit 0 set (KQVM_HIDDEN_WORD(offset)). A reference to that word is
 * the object seen as that base (a view): a virtual call through it dispatches
 * on the real class with `self` shifted, and the collector, the compactor and
 * the actor copy read the word to get back to the object. A parent that is not
 * a registered class (the built-in Actor base) takes no room and is skipped by
 * every caller, so `later` counts the class parents placed before this one.
 *
 * Advances `*current` (the end of what came before, 8 for the first) past the
 * parent's fields, 4-aligned, and returns the offset of its first field (8 for
 * a first parent, as a class addresses its own first field); *out_hidden, if
 * given, is the hidden word's offset, 0 for the first parent. Every layout
 * walk of the VM (sizes, field offsets, the tracer's lists, the compactor,
 * the serializer, reflection) places parents through this one rule, and kqtc
 * computes the same (format/types.kq, format/rtti.kq; doc/format/rtti.md). */
uint32_t kqvm_rtti_place_parent(const kqvm_rtti_table_t* table, kqvm_type_id_t parent_id, int later,
                               uint32_t* current, uint32_t* out_hidden);
#define KQVM_HIDDEN_WORD(offset) ((((uint64_t)(offset)) << 1) | 1u)
#define KQVM_HIDDEN_WORD_OFFSET(word) ((uint32_t)((word) >> 1))
#define KQVM_IS_HIDDEN_WORD(word) (((word) & 1u) != 0)

/* The hidden words of an instance of `class_id`, as absolute offsets from the
 * object's start (nested parents included), at most `cap` of them; returns
 * how many there are. A class without a later class parent anywhere in its
 * ancestry has none: the common case costs one walk at instantiation. */
size_t kqvm_rtti_hidden_words(const kqvm_rtti_table_t* table, kqvm_type_id_t class_id, uint32_t* out, size_t cap);

/* Resolves the field at byte `offset` within an instance of `class_id`
 * (including inherited parent fields, and offset 0..7 for the leading
 * vtable slot itself). Returns 0 if nothing starts there.
 */
int kqvm_rtti_class_field_at_offset(const kqvm_rtti_table_t* table, kqvm_type_id_t class_id,
                                    uint32_t offset, kqvm_type_id_t* out_type);

/* Byte offset of `ancestor`'s sub-object inside `derived` (rtti.c has the
 * full story). Answers 8 for `derived == ancestor`, so callers subtract 8
 * to obtain the C++-style `this`-adjustment DELTA -- zero for a class's
 * own methods and for the first-parent chain, non-zero for a method
 * inherited from a second or later parent. Returns 0 if unreachable.
 */
int kqvm_rtti_subobject_offset(const kqvm_rtti_table_t* table, kqvm_type_id_t derived,
                               kqvm_type_id_t ancestor, uint32_t* out_offset);

/* Generic `sizeof(type_id)`, one rule per type kind
 * -- used by ALLOC_REG_IMM/ALLOC_REG_REG, which allocate
 * heap space for ANY type id, not just classes: a primitive's own wire
 * size; a CLASS/ACTOR's full object layout (kqvm_rtti_class_size, vtable
 * + every field); an ARRAY's size AS A VALUE, i.e. the 8-byte ADDRESS
 * handle arrays are always referenced through (an array's size as a
 * value is the size of an ADDRESS, NOT element_size*capacity+header --
 * that fuller sizing is ARRAY_CREATE_*'s own concern, a different
 * operation from a generic ALLOC); a STRUCT/TUPLE's fields summed with
 * 4-byte align-then-add; a VARIANT's 4-byte discriminant plus its largest
 * arm, 4-byte aligned; 4 for an ENUM; a TYPEDEF to one of those, its
 * target's size; 8 for a POINTER (the address it holds). Returns 0 for an
 * unregistered type id or any other kind (FUTURE/FUNCTION/...).
 */
uint32_t kqvm_rtti_type_size(const kqvm_rtti_table_t* table, kqvm_type_id_t type_id);

/* Storage size (bytes) a FIELD of `type_id` occupies INLINE within its
 * containing class/struct/tuple -- as opposed to kqvm_rtti_type_size(),
 * which for a CLASS returns the full object layout size (correct for
 * allocating a fresh instance, wrong for a field: class instances are
 * manipulated BY REFERENCE, so a class-typed field is always 8 bytes,
 * the same as an array/future field, never the referenced object's own
 * full size). Every other kind (ENUM included -- 4 bytes, its own
 * int32 backing, not 8) matches kqvm_rtti_type_size() exactly. The
 * distinction also stops the infinite recursion a self-referencing
 * class field (`class Node { Node next; }`) would cause if a field
 * were sized by its class's full layout, which contains that same
 * field. Every per-field size computation in this file (class/struct/
 * tuple own-fields-size, field-at-offset, own-field-offset) MUST use
 * this, never kqvm_primitive_size() or kqvm_rtti_type_size() directly --
 * kqvm_primitive_size()'s table-less default branch gives an ENUM field
 * a wrong 8-byte size, which silently shifts every LATER field's own
 * offset in the same class.
 */
uint32_t kqvm_rtti_field_storage_size(const kqvm_rtti_table_t* table, kqvm_type_id_t type_id);

/* Reserves `count` string slots for the caller (the loader) to fill in
 * via kqvm_rtti_set_string; returns 0 on allocation failure.
 */
int kqvm_rtti_reserve_strings(kqvm_rtti_table_t* table, uint32_t count);

/* Copies `len` bytes at `utf8` as string `idx`'s value (null-terminated
 * on storage). Returns 0 on allocation failure or an out-of-range idx.
 */
int kqvm_rtti_set_string(kqvm_rtti_table_t* table, uint32_t idx, const uint8_t* utf8, uint32_t len);

/* NULL if `table` is NULL, idx is out of range, or was never set. */
const char* kqvm_rtti_string(const kqvm_rtti_table_t* table, uint32_t idx);

/* Finds the function whose own name (kqvm_function_desc_t.name_idx,
 * resolved) exactly equals `name`, or NULL. Used to resolve a
 * "ClassName@methodName" symbol to its text offset when building a
 * vtable slot.
 */
const kqvm_function_desc_t* kqvm_rtti_find_function_by_name(const kqvm_rtti_table_t* table, const char* name);

/* The ordered list of virtual-method NAME INDICES `class_id` exposes,
 * one per vtable slot, in this order:
 * every virtual method inherited from a
 * parent (parent list order, first parent first, recursive, deduped by
 * name), THEN every NEWLY-introduced virtual method this class declares
 * itself (declaration order, skipping names already present -- an
 * `override`, not a new slot). Returns a newly pal_alloc'd array (the
 * caller frees it) of `*out_count` entries, or NULL if `class_id` isn't
 * a registered CLASS/ACTOR type (with *out_count left at 0) or on
 * allocation failure.
 */
uint32_t* kqvm_rtti_virtual_method_slots(const kqvm_rtti_table_t* table, kqvm_type_id_t class_id,
                                         uint32_t* out_count);

/* The name of the method that fills slot `method_name_idx` of base `base` (an interface) in class
 * `class_id`: the class's explicit implementation for that base, named `<base's name>.<method>`
 * (rtti.md section 8.6), when the class or a parent has one as a virtual method; else
 * `method_name_idx` itself. */
uint32_t kqvm_rtti_slot_name(const kqvm_rtti_table_t* table, kqvm_type_id_t class_id, kqvm_type_id_t base,
                            uint32_t method_name_idx);

/* Prints the layouts of the named classes, interfaces, structs and enums of `table`, sorted
 * by name: a class's parents, its fields (name, type, offset) and its virtual slots in
 * order; a struct's fields; an enum's values (`kqvm --layouts`, the gate's layouts reference). */
void kqvm_rtti_print_layouts(const kqvm_rtti_table_t* table, FILE* out);

/* Which class ACTUALLY implements the virtual method named
 * `method_name_idx`, when `class_id` is the instantiated (most-derived)
 * class -- mirrors _resolve_virtual_impl exactly: check class_id's OWN
 * methods first (an `override` -- or the original `virtual` declarer --
 * wins outright), else recurse into its parents in order, first match
 * wins. Returns 0 (not found -- leaves an unresolved, 0/null vtable
 * slot rather than failing: a well-formed program never has one)
 * or 1 with *out_impl_class_id set.
 */
int kqvm_rtti_resolve_virtual_impl(const kqvm_rtti_table_t* table, kqvm_type_id_t class_id,
                                   uint32_t method_name_idx, kqvm_type_id_t* out_impl_class_id);

/* Registers `type_id` as a TYPEDEF (`Name : base_type`) -- stored as a
 * single-entry parent_type_ids list (see kqvm_type_desc_t's own comment).
 * Returns 0 on allocation failure or out-of-range type_id.
 */
int kqvm_rtti_set_typedef(kqvm_rtti_table_t* table, kqvm_type_id_t type_id, uint32_t name_idx,
                          kqvm_type_id_t base_type_id);

/* Registers `type_id` as a STRUCT: field list only, no vtable, no
 * inheritance. `field_type_ids` is copied (the caller's array need not
 * outlive the call). Returns 0 on allocation failure or out-of-range
 * type_id.
 */
int kqvm_rtti_set_struct(kqvm_rtti_table_t* table, kqvm_type_id_t type_id, uint32_t name_idx,
                         const kqvm_type_id_t* field_type_ids, uint32_t field_count);

/* Generic IS_FROM ancestry check: "is data_type_id equal to, or
 * derived from, target_type_id", the same answer for a TYPEDEF and a
 * CLASS (each kind's ancestry is walked by the same code, below)
 * -- exactly IS_FROM's own meaning:
 * true if data_type_id == target_type_id, or if any of data_type_id's
 * own parent_type_ids (recursively) is_from target_type_id. Works
 * uniformly for TYPEDEF (single-entry chain) and CLASS/ACTOR (multi-
 * entry `extends` list) since both store their ancestry the same way.
 * A primitive or unregistered data_type_id (kqvm_rtti_get returns NULL)
 * has no ancestry, so only the exact-match case can succeed.
 */
int kqvm_rtti_is_from(const kqvm_rtti_table_t* table, kqvm_type_id_t data_type_id,
                      kqvm_type_id_t target_type_id);

/* Registers `type_id` as a TUPLE (`tuple<t1, t2, ...>`): unnamed,
 * positional elements laid out exactly like a STRUCT's own fields
 * (align-then-add, no vtable, no inheritance -- a tuple and a struct
 * with the same field types have the same layout byte for byte).
 * Reuses the same field storage as
 * kqvm_rtti_set_struct; only the `kind` differs.
 */
int kqvm_rtti_set_tuple(kqvm_rtti_table_t* table, kqvm_type_id_t type_id, uint32_t name_idx,
                        const kqvm_type_id_t* element_type_ids, uint32_t element_count);

/* Registers `type_id` as a VARIANT (`variant<tag:type, ...>`): a
 * discriminated union, [4-byte tag][payload], resolved dynamically by
 * the CURRENT tag value (see kqvm_rtti_variant_type_by_tag). `arms` is
 * copied. Returns 0 on allocation failure or out-of-range type_id.
 */
int kqvm_rtti_set_variant(kqvm_rtti_table_t* table, kqvm_type_id_t type_id, uint32_t name_idx,
                          const kqvm_variant_arm_t* arms, uint32_t arm_count);

/* Registers `type_id` as an ENUM: a named type whose runtime storage IS
 * a plain int32 (an enum's own
 * value-name pairs are compile-time/introspection metadata only, never
 * needed by the VM at runtime, so unlike STRUCT/TUPLE/VARIANT this
 * stores no field/arm list at all -- just enough to mark the type_id so
 * value decode/encode/cast can treat it as int32-shaped, see
 * kqvm_val_decode_scalar_aware in runtime.c). Returns 0 on out-of-range
 * type_id.
 */
int kqvm_rtti_set_enum(kqvm_rtti_table_t* table, kqvm_type_id_t type_id, uint32_t name_idx);

/* Marks the ENUM `type_id` (already set by kqvm_rtti_set_enum) a `#flags` enum. */
void kqvm_rtti_set_enum_flags(kqvm_rtti_table_t* table, kqvm_type_id_t type_id);

/* The members of the ENUM `type_id` (already set by kqvm_rtti_set_enum),
 * copied. Returns 0 on allocation failure or an out-of-range type_id. */
int kqvm_rtti_set_enum_members(kqvm_rtti_table_t* table, kqvm_type_id_t type_id, const kqvm_enum_member_t* members,
                              uint32_t count);

/* Registers `type_id` as a FUNCTION type (`fn(params) -> ret`). Only the
 * kind and the name are kept (a method's parameters and result are set
 * apart, kqvm_rtti_set_function_signature). What this does buy is a
 * function type that RESOLVES: before it, every method signature id named
 * an unregistered slot, so lang.rtti.signature(...).name() answered
 * "unknown" for every method of every class.
 */
int kqvm_rtti_set_function(kqvm_rtti_table_t* table, kqvm_type_id_t type_id, uint32_t name_idx);
/* The parameters and the result of the FUNCTION type `type_id` (a method's: its entry gives them),
 * kept as its fields' types and its element type (KQVM_TYPE_NONE for none): a call between two nodes
 * names the method's signature by them. 0 on allocation failure or a type that is not FUNCTION. */
int kqvm_rtti_set_function_signature(kqvm_rtti_table_t* table, kqvm_type_id_t type_id, const kqvm_type_id_t* params,
                                    uint32_t param_count, kqvm_type_id_t result);

/* True if `type_id` is a registered ENUM -- used wherever a value's
 * declared type must be treated as int32-shaped rather than the
 * generic 8-byte-reference default every other user type id gets.
 */
int kqvm_rtti_is_enum_slow(const kqvm_rtti_table_t* table, kqvm_type_id_t type_id);
/* The frozen fact read in line (asked on every pop of a slot tagged with a
 * user type -- a class-tagged `self` among them). Defined below, after
 * the table type. */
static inline int kqvm_rtti_is_enum(const kqvm_rtti_table_t* table, kqvm_type_id_t type_id);

/* True if a value of `type_id` is an 8-byte IDENTIFIER and not an address:
 * a `future<T>` (a correlation id) or a value of an actor class (an actor
 * id), through typedefs. It is laid out as a reference
 * (kqvm_rtti_is_reference_field) but designates no object: the collector
 * must not follow it, as the compaction does not rewrite it
 * (kqvm_walk_classify, kqvm_root_classify). */
int kqvm_rtti_holds_id_slow(const kqvm_rtti_table_t* table, kqvm_type_id_t type_id);
static inline int kqvm_rtti_holds_id(const kqvm_rtti_table_t* table, kqvm_type_id_t type_id);

/* True if `type_id` is a VALUE COMPOSITE (struct, tuple, variant) that holds
 * an array, in a field or an arm, directly or through another value
 * composite, at any depth. Copying such a value copies those arrays too
 * (an array is a value wherever it sits); a
 * class, a map, a string held inside stay shared. */
int kqvm_rtti_holds_arrays_slow(const kqvm_rtti_table_t* table, kqvm_type_id_t type_id);
static inline int kqvm_rtti_holds_arrays(const kqvm_rtti_table_t* table, kqvm_type_id_t type_id);

/* Byte offset of the `field_index`-th OWN field of `desc` (a CLASS --
 * parent-size-prefixed, a parent with no real RTTI entry of its own
 * (the built-in `Actor` base, doc/vm/dev/03-types-and-rtti.md part 3.9)
 * contributing 0, matching kqvm_rtti_class_field_at_offset's own fix
 * exactly -- or a STRUCT/TUPLE, no vtable prefix). Returns 0
 * (`*out_offset` untouched) if `desc` is NULL, not such a kind, or
 * `field_index` is out of range. Declared here (not static to any one
 * src/native/ file) since more than one module needs it: `lang.rtti`'s
 * own `rtti_field_offset` AND the placement of its wrapper objects'
 * `_id`/`_owner_id`/`_index` fields, `serialize`'s own field walk when
 * encoding/decoding a CLASS/STRUCT/TUPLE value.
 */
int kqvm_rtti_own_field_offset(const kqvm_rtti_table_t* table, const kqvm_type_desc_t* desc, uint32_t field_index,
                               int64_t* out_offset);

/* Like kqvm_rtti_get, but follows a TYPEDEF chain transparently down to
 * the aliased type at its end -- NULL for a primitive
 * (type_id < KQVM_USER_TYPE_ID_START, no desc object exists for one at
 * all in this RTTI) or a genuinely unregistered id, same as
 * kqvm_rtti_get. Shared by `lang.rtti` and `serialize`, both
 * of which need "the STRUCTURAL kind of a type, resolved through any
 * typedef aliasing it" uniformly.
 */
const kqvm_type_desc_t* kqvm_rtti_get_true(const kqvm_rtti_table_t* table, kqvm_type_id_t type_id);

/* The ID a (possibly chained) TYPEDEF ultimately names -- the id counterpart
 * of kqvm_rtti_get_true, for callers that STORE a type id rather than just
 * read its descriptor. */
/* Strips ONE trailing compiler-mangling suffix (`_<digits>` or
 * `_s<10 hex>`), or copies `name` unchanged. Truncates, never overflows. */
void kqvm_rtti_demangle_name(const char* name, char* out, size_t out_cap);

/* The name the source writes for the type `d` (its `tnam` entry), or NULL when the binary gives
 * none -- an older binary, a type that is not a module's. */
const char* kqvm_rtti_written_name(const kqvm_rtti_table_t* table, const kqvm_type_desc_t* d);

/* A type's name for a message or a tool: the name the source writes when the binary gives it,
 * else its canonical name without its mangling suffix; "?" for no type. Truncates, never
 * overflows. Never for a search: every lookup by name keeps the canonical name. */
void kqvm_rtti_display_type(const kqvm_rtti_table_t* table, const kqvm_type_desc_t* d, char* out, size_t out_cap);

/* Records whether a class registered by kqvm_rtti_set_class is an ACTOR one, an
 * interface, or both (an actor interface). */
void kqvm_rtti_set_class_kind(kqvm_rtti_table_t* table, kqvm_type_id_t type_id, int is_actor, int is_interface);
/* The kind byte a file writes for this type (doc/format/rtti.md section 5.1); 0 for a
 * placeholder or an empty entry. */
uint8_t kqvm_rtti_file_kind(const kqvm_type_desc_t* desc);
/* Records the kind byte an EXTERNAL placeholder expects of the type it stands for (0: any). */
void kqvm_rtti_set_expected_kind(kqvm_rtti_table_t* table, kqvm_type_id_t type_id, uint8_t file_kind);

/* Whether `type_id` names an ACTOR class (as opposed to a plain one). False
 * for anything that is not a class at all. */
int kqvm_rtti_is_actor_class(const kqvm_rtti_table_t* table, kqvm_type_id_t type_id);

/* Marks exclusive the classes `ids` (an `XCLS` block's, in this table's ids), then every class of
 * the table's entries [lo, hi) that rule 4 of the exclusive classes makes so: a class that extends
 * one, or has a field that is not `transient` holding one -- directly, as an array's element, in a
 * struct, a tuple or a variant (a map's key and value are not described: the compiler's list
 * covers them). An actor class is never exclusive. */
void kqvm_rtti_mark_exclusive(kqvm_rtti_table_t* table, const kqvm_type_id_t* ids, uint32_t n, size_t lo, size_t hi);

/* Adds `n` signatures of function values (`fsig`), already in this table's ids. 0 when memory
 * runs out. */
int kqvm_rtti_add_fsigs(kqvm_rtti_table_t* table, const kqvm_fsig_t* fsigs, uint32_t n);
/* The FUNCTION type of the member `member` of `owner`, 0 when no `fsig` entry names it. */
kqvm_type_id_t kqvm_rtti_member_signature(const kqvm_rtti_table_t* table, kqvm_type_id_t owner, uint32_t member);
/* Whether `type_id` is an exclusive class. */
int kqvm_rtti_is_exclusive(const kqvm_rtti_table_t* table, kqvm_type_id_t type_id);
/* Whether the class `type_id`, or one of its parents, has a `transient` field (a copy gives it
 * again with the class's `Class@__init_transient__`). */
int kqvm_rtti_class_has_transient(const kqvm_rtti_table_t* table, kqvm_type_id_t type_id);
/* Why the class `type_id` is exclusive, when it is through a field of its own (rule 4): " (it holds
 * `File` in `Shelf.file`)" written to `out`; empty when declared so. */
void kqvm_rtti_exclusive_reason(const kqvm_rtti_table_t* table, kqvm_type_id_t type_id, char* out, size_t cap);

/* The offset of a class field by NAME (parents first), or 0 if absent. */
int kqvm_rtti_field_offset_by_name(const kqvm_rtti_table_t* table, kqvm_type_id_t type_id,
                                   const char* name, int64_t* out_offset);

kqvm_type_id_t kqvm_rtti_true_type_id(const kqvm_rtti_table_t* table, kqvm_type_id_t type_id);

/* The arm type selected by `tag_value` within VARIANT `variant_id`, or
 * 0 (not found) if no arm declares that tag; the first arm declaring
 * the tag wins.
 */
int kqvm_rtti_variant_type_by_tag(const kqvm_rtti_table_t* table, kqvm_type_id_t variant_id,
                                  uint32_t tag_value, kqvm_type_id_t* out_type);

/* True for STRUCT/TUPLE/VARIANT -- the "byte sequence" TypeKinds
 * read and written as raw bytes: these are manipulated
 * BY VALUE (their full bytes moved/copied), unlike CLASS/ARRAY/POINTER
 * (manipulated by an 8-byte reference). Used to decide whether a MOV
 * into a register needs the value-composite "snapshot" path (a fresh
 * heap copy, register holds tag+address of the copy) instead of a
 * plain scalar decode, and whether a downstream consumer (ARRAY_SET,
 * a MOV back out to memory) must dereference the register's value as a
 * source address rather than use it directly.
 */
int kqvm_rtti_is_value_composite_slow(const kqvm_rtti_table_t* table, kqvm_type_id_t type_id);

/* The frozen fact read in line: asked on every push, pop and `drop` of a
 * slot tagged with a user type (a class-tagged `self` after every `calc`),
 * and per field by the collector -- the out-of-line call cost ~5 %
 * on cmp_class. The slow path answers a table never frozen or an id above
 * the computed facts. */
static inline int kqvm_rtti_is_enum(const kqvm_rtti_table_t* table, kqvm_type_id_t type_id) {
    if (type_id < KQVM_USER_TYPE_ID_START) {
        return 0;
    }
    if (table != NULL && table->facts_valid) {
        size_t idx = (size_t)type_id - KQVM_USER_TYPE_ID_START;
        if (idx < KQVM_RTTI_FACTS(table)) {
            return table->facts[idx].is_enum;
        }
    }
    return kqvm_rtti_is_enum_slow(table, type_id);
}

static inline int kqvm_rtti_holds_id(const kqvm_rtti_table_t* table, kqvm_type_id_t type_id) {
    if (type_id < KQVM_USER_TYPE_ID_START) {
        return 0;
    }
    if (table != NULL && table->facts_valid) {
        size_t idx = (size_t)type_id - KQVM_USER_TYPE_ID_START;
        if (idx < KQVM_RTTI_FACTS(table)) {
            return table->facts[idx].holds_id;
        }
    }
    return kqvm_rtti_holds_id_slow(table, type_id);
}

static inline int kqvm_rtti_holds_arrays(const kqvm_rtti_table_t* table, kqvm_type_id_t type_id) {
    if (type_id < KQVM_USER_TYPE_ID_START) {
        return 0;
    }
    if (table != NULL && table->facts_valid) {
        size_t idx = (size_t)type_id - KQVM_USER_TYPE_ID_START;
        if (idx < KQVM_RTTI_FACTS(table)) {
            return table->facts[idx].holds_arrays;
        }
    }
    return kqvm_rtti_holds_arrays_slow(table, type_id);
}

static inline int kqvm_rtti_is_value_composite(const kqvm_rtti_table_t* table, kqvm_type_id_t type_id) {
    if (type_id < KQVM_USER_TYPE_ID_START) {
        return 0;
    }
    if (table != NULL && table->facts_valid) {
        size_t idx = (size_t)type_id - KQVM_USER_TYPE_ID_START;
        if (idx < KQVM_RTTI_FACTS(table)) {
            return table->facts[idx].value_composite;
        }
    }
    return kqvm_rtti_is_value_composite_slow(table, type_id);
}

/* The per-element storage size an ARRAY of `element_type_id` uses,
 * the element's own size as used by array creation,
 * ARRAY_INSERT/ARRAY_REMOVE/etc.: a value-composite
 * element (STRUCT/TUPLE/VARIANT) is embedded INLINE at its own full
 * size, NOT the 8-byte-reference default kqvm_primitive_size uses for
 * every other user type id (CLASS/ARRAY elements, which stay
 * reference-sized). Falls back to kqvm_primitive_size for every other
 * case (primitives, and reference-kind user types).
 */
size_t kqvm_rtti_array_element_size(const kqvm_rtti_table_t* table, kqvm_type_id_t element_type_id);

/* An array instance's on-heap layout: INLINE
 * (fixed-size arrays) is a 16-byte header immediately followed by
 * elements; INDIRECT (dynamic arrays, `layout` byte @13 == 1) is a
 * 24-byte header whose @16 field points at a separately-allocated,
 * independently-growable element buffer (initially inline at
 * header+24). The header/handle address itself never moves on growth --
 * only the INDIRECT case's separate element buffer gets reallocated and
 * re-pointed-to. Shared between cpu.c's array opcodes and gc/trace.c's
 * mark phase, so the byte offsets live in exactly one place.
 */
#define KQVM_ARR_OFF_SIZE 0
#define KQVM_ARR_OFF_CAPACITY 4
#define KQVM_ARR_OFF_TYPE_ID 8            /* uint32, the array's type id */
#define KQVM_ARR_OFF_IS_DYNAMIC 12
#define KQVM_ARR_OFF_LAYOUT 13
#define KQVM_ARR_OFF_ELEMENTS_PTR 16
#define KQVM_ARR_INLINE_HEADER_SIZE 16
#define KQVM_ARR_INDIRECT_HEADER_SIZE 24
#define KQVM_ARR_LAYOUT_INLINE 0
#define KQVM_ARR_LAYOUT_INDIRECT 1

typedef struct kqvm_array_header_view {
    uint32_t size;
    uint32_t capacity;
    kqvm_type_id_t array_type;
    kqvm_type_id_t element_type;
    size_t elem_size;
    uint64_t elements_off;
    int is_indirect;
} kqvm_array_header_view_t;

/* Reads the array header at `header_addr` (an absolute offset into
 * `buf`, the flat VM memory buffer) into `out_view`. Returns 0 if
 * `array_type` (read from the header itself) isn't a registered array
 * type or its element type doesn't resolve to a nonzero size. Callers
 * needing a `kqvm_cpu_t` context (cpu.c's own opcode handlers) may keep
 * using their own thin wrapper; this is the cpu_t-independent core both
 * that and gc/trace.c's mark phase share.
 */
int kqvm_rtti_array_read_header(const kqvm_rtti_table_t* table, const uint8_t* buf,
                                uint64_t header_addr, kqvm_array_header_view_t* out_view);

#endif /* KQVM_RTTI_H */
