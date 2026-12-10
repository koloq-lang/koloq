# Lesson 14: Classes and Instances

A struct (lesson 12) is a value: it lives in the slots of a frame and a copy is a new,
independent value. A **class** is the other kind of composite: its instances live on the
heap, and a slot holds only a *reference* to one. In this lesson you declare a class,
create instances with `newobj`, read and write their fields, share one object between two
slots, and handle the reference that points nowhere: `null`.

## What you will learn

- Declaring a class in `.type`: fields and their visibility.
- Creating an instance with `newobj`.
- Reading and writing fields by name (`[o.f]`) and by offset (`(T) [o + d]`).
- Why two slots can name the same object.
- `null`, `isnil`, `jnil` and `jnnil`, and who frees objects (the garbage collector).

## The idea

```
   main's frame                         the heap
 ┌───────────────┐
 │ ada   ───────────────────┐       ┌──────────────────────────┐
 ├───────────────┤          ├──────►│ header (class, 8 bytes)  │ +0
 │ alias ───────────────────┘       │ name    : string         │ +8
 ├───────────────┤                  │ score   : int32          │ +16
 │ bob   ──────────────────────┐    │ partner : Player ─────┐  │ +20
 └───────────────┘             │    └───────────────────────│──┘
                               │    ┌───────────────────────▼──┐
                               └───►│ header | "Bob" | 0 | null│
                                    └──────────────────────────┘
```

- A class is declared in `.type`, like a struct, with the keyword `class`. Each field has
  a visibility (`public`, `protected` or `private`); it is recorded in the type's metadata
  (what reflection shows).
- `newobj d, Class` allocates an instance, fills its fields with zeros (`0`, `false`, an
  empty reference) and writes the reference into `d`.
- A slot of a class type holds a reference. `mov alias, ada` copies the **reference**:
  afterwards both slots reach the same object, and a write through one is seen through
  the other.
- A reference may be `null`: it reaches no object. A field of a class type starts as
  `null`. Reading a field through a `null` reference throws a `NullPointerException`
  (lesson 17 shows how to catch exceptions).
- There is no instruction to free an object. The garbage collector reclaims an object once
  no slot, field, global or array element references it any more.

Every object starts with an 8-byte header (it identifies the object's class). The fields
follow in order, each starting at the next multiple of 4 bytes: in `Player`, `name` (a string reference, 8
bytes) is at offset 8, `score` at 16, `partner` at 20.

## Instructions of the day

| Form | Meaning |
|---|---|
| `Name : class { vis field : type, ... }` | in `.type`: a class and its fields (`vis` is `public`, `protected` or `private`) |
| `newobj d, Class` | `d` = a new, zeroed instance of `Class` |
| `mov d, [o.f]` | read field `f` of the object `o` references (`GETF`) |
| `mov [o.f], s` | write field `f` (`SETF`); `s` may be a slot or a constant |
| `mov d, (T) [o + d]` | read the field at byte offset `d`, of type `T` |
| `mov (T) [o + d], s` | write the field at byte offset `d` |
| `mov o, null` | make `o` reference nothing |
| `isnil d, s` | `d` = (`s` is null), a bool |
| `jnil s, label` / `jnnil s, label` | jump when `s` is null / is not null |

## The program

`team.kqa` creates two players, increases Ada's score through a second reference, links
Ada to Bob through a field, and checks whether Bob has a partner:

```kqa
; team.kqa -- objects on the heap: fields, shared references, null
.export main
.extern native io_println fn

.type
    Player : class {
        public name : string,
        public score : int32,
        public partner : Player
    }

.text
    .fn main()
    .local
        ada : Player
        bob : Player
        alias : Player
        p : Player
    .text
        ; two objects
        newobj ada, Player
        mov [ada.name], "Ada"
        mov [ada.score], 10
        newobj bob, Player
        mov [bob.name], "Bob"

        ; a second reference to Ada's object
        mov alias, ada
        mov r4, [alias.score]
        add r4, r4, 5
        mov [alias.score], r4           ; Ada's score is now 15

        mov (int32) r6, [ada.score]
        cast r6, string
        calln r5, io_println, 1         ; 15

        ; a field that holds a reference: Ada -> Bob
        mov [ada.partner], bob
        mov p, [ada.partner]
        mov (string) r6, [p.name]
        calln r5, io_println, 1         ; Bob

        ; Bob has no partner: the field starts as null
        mov p, [bob.partner]
        jnil p, alone
        mov (string) r6, "Bob has a partner"
        calln r5, io_println, 1
        jmp next
    alone:
        mov (string) r6, "Bob is alone"
        calln r5, io_println, 1
    next:
        ; dropping a reference: isnil gives a bool
        mov alias, null
        isnil r7, alias
        cast r7, string
        mov (string) r6, r7
        calln r5, io_println, 1         ; true
        mov (int32) r8, 0
        halt r8
    .end
```

Points to notice:

- The four locals `ada`, `bob`, `alias`, `p` take slots 0 to 3; the temporaries start at
  `r4`.
- `[alias.score]` is a named field: the assembler knows `alias` is a `Player`, so it knows
  the field's offset and type. `r4` takes the type `int32` from that first write.
- A field may hold a reference to another object of the same class: `partner : Player`.
- `r6` is used for several types in a row (an `int32`, then strings), so each new type is
  announced with a modifier: `mov (string) r6, ...`. The cast `cast r6, string` retypes
  the slot in place.
- `mov alias, null` drops one reference to Ada's object; the object stays alive, since
  `ada` still references it.

## Build and run

```bash
kqa -q -o team.kqo team.kqa && kql team.kqo -o team.kqx -l $KOLOQ_STD_LIB --libs base --libs actor && kqvm team.kqx
```

```text
15
Bob
Bob is alone
true
```

## Look inside with `kqdis`

```bash
kqdis team.kqo -o team.kqa
```

The start of `main`:

```kqa
    .fn main()
    .local
        ada : Player
        bob : Player
        alias : Player
        p : Player
    .frame 10
    .text
        newobj ada, Player                           ; 0: NEWOBJ
        mov r9, "Ada"                                ; 1: LOADK
        mov [ada.name], r9                           ; 2: SETF
        mov (int32) r9, 10                           ; 3: LOADI
        mov [ada.score], r9                          ; 4: SETF
        newobj bob, Player                           ; 5: NEWOBJ
        mov (string) r9, "Bob"                       ; 6: LOADK
        mov [bob.name], r9                           ; 7: SETF
        mov alias, ada                               ; 8: MOVE
        mov r4, [alias.score]                        ; 9: GETF
        add r4, r4, 5                                ; 10: ADDIK
        mov [alias.score], r4                        ; 11: SETF
```

- `SETF` stores a slot into a field. When you write a constant into a field
  (`mov [ada.name], "Ada"`), the assembler first loads it into a **scratch slot** above
  every slot the function names (`r9` here) and counts it in the frame size (10).
- `mov alias, ada` is a plain `MOVE`: one reference copied, no object copied.

## Fields by offset

When the type of the base is not declared in the file (for example a class another unit
defines, `.extern Shape type`, which has no layout here), you reach a field by its byte
offset and say its type with a modifier. Both forms below read and write the same field:

```kqa
        mov (int32) r2, (int32) [ada + 16]   ; same as  mov r2, [ada.score]
        mov (int32) [ada + 16], r3           ; same as  mov [ada.score], r3
```

The modifier is required: `mov r1, [a + 16]` is refused (see Pitfalls).

## Exercises

1. Read Ada's score by offset instead of by name.
2. Build a chain of three players, Ada → Bob → Cy, through their `partner` fields, then
   walk the chain from Ada and print every name, stopping at `null`.

<details>
<summary>Solutions</summary>

1. The header takes 8 bytes and `name` 8 more: `score` is at offset 16.

```kqa
.export main
.extern native io_println fn

.type
    Player : class {
        public name : string,
        public score : int32,
        public partner : Player
    }

.text
    .fn main()
    .local
        ada : Player
    .text
        newobj ada, Player
        mov [ada.score], 15
        mov (int32) r2, (int32) [ada + 16]  ; score: the header takes 8 bytes, name 8
        cast r2, string
        calln r1, io_println, 1
        mov (int32) r3, 0
        halt r3
    .end
```

```text
15
```

2. A loop that follows the reference until it is `null`:

```kqa
.export main
.extern native io_println fn

.type
    Player : class {
        public name : string,
        public score : int32,
        public partner : Player
    }

.text
    .fn main()
    .local
        a : Player
        b : Player
        c : Player
        p : Player
    .text
        newobj a, Player
        mov [a.name], "Ada"
        newobj b, Player
        mov [b.name], "Bob"
        newobj c, Player
        mov [c.name], "Cy"
        mov [a.partner], b
        mov [b.partner], c
        mov p, a
    walk:
        jnil p, done
        mov (string) r6, [p.name]
        calln r5, io_println, 1
        mov p, [p.partner]
        jmp walk
    done:
        mov (int32) r7, 0
        halt r7
    .end
```

```text
Ada
Bob
Cy
```

</details>

## Pitfalls

- **A field that does not exist** is caught by the assembler:

  ```text
  bad.kqa:10:14: error[KQA-E204]: Player has no field `points`
     10 |         mov [a.points], 3
        |              ^^^^^^^^
  ```

- **A field by offset without its type**:

  ```text
  bad.kqa:11:17: error[KQA-E109]: a field by offset needs its type: `(T) [p + d]`
     11 |         mov r1, [a + 16]
        |                 ^
  ```

- **Reading through `null`** stops the program when nothing catches the exception:

  ```text
  kqvm: nilread.kqx: uncaught NullPointerException: null reference
  kqvm: fault at opcode 0xB0 in main at word 1 (nilread.kqx)
  ```

  Test a reference with `jnil` or `isnil` when it may be empty.
- **Expecting `mov a, b` to copy an object**: it copies the reference. To get an
  independent copy of an object, use `clone d, s` (a deep copy).
- **Visibility is not checked by the assembler**: `private` and `protected` describe the
  class; nothing stops KQA code from writing such a field. Respect them yourself.

## Summary

- `Name : class { ... }` in `.type` declares a class; `newobj` creates a zeroed instance on
  the heap.
- A class-typed slot holds a reference; copying the slot shares the object.
- Fields are reached by name, `[o.f]`, or by offset with a type, `(T) [o + d]`; the first
  field sits after an 8-byte header.
- `null` references nothing; `isnil`, `jnil`, `jnnil` test it. The garbage collector frees
  objects nothing references.

Next, [lesson 15](15-methods-callm.md) gives the class behaviour: methods.
