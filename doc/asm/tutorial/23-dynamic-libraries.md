# Lesson 23: Dynamic Libraries (`.kqd`)

A static library (lesson 09) is copied into the executable when you link it. A **dynamic
library** stays a file of its own, a `.kqd`, that the virtual machine loads while the
program runs. In this lesson you build `geometry.kqd` from NXA, then write a program that
finds it, loads it, calls its functions by name, reads one of its globals, and unloads it.
You can rebuild the library without relinking the program: that is what plugins are made of.

## What you will learn

- How `kql -D` (`--dynamic`) turns objects into a `.kqd`, and what it puts inside.
- How a library runs code when it is loaded: the function `__init__<name>`.
- How a program loads a library at run time (`dynlib_load`, `dynlib_has`, `dynlib_unload`)
  and calls into it by name (`reflect_box`, `reflect_call`, `reflect_get_global`).
- Where the VM looks for a `.kqd`: the current directory, `kqvm -l DIR`, `KOLOQ_LIB_DIR`.

## The idea

```
 geometry.kqa ──kqa──► geometry.kqo ──kql -D──► geometry.kqd   (built once, replaced at will)
                                                    ▲
 shapes.kqa ──kqa──► shapes.kqo ──kql──► shapes.kqx │ dynlib_load("geometry")
                                            │       │ reflect_call("area", ...)
                                            └─ kqvm ─┘
```

- A `.kqd` is **self-contained**: besides your objects, `kql -D` links in the base
  libraries (`base`, `actor`, and the language runtime) it finds on the library path or in
  `$KOLOQ_STD_LIB`, keeping only what the library uses. Every function your objects
  export becomes an export of the `.kqd`; so does every exported global.
- A program can name the library's functions at link time (`kql ... --libs geometry` when
  only `geometry.kqd` is found: the calls go through the imports table, guide 21.3), or
  reach the library **while it runs**, through natives -- what this lesson does:
  - `dynlib_load(name : string) -> int64`: a handle, or `-1` when the library cannot be
    found or loaded;
  - `dynlib_has(handle : int64, symbol : string) -> bool`;
  - `dynlib_unload(handle : int64) -> bool`;
  - `reflect_call(name : string, args) -> Any`: calls an exported function of a loaded
    library by its name;
  - `reflect_get_global(name : string) -> Any`: reads an exported global.
- Values cross that border **boxed**: `reflect_box(v)` wraps any value in an object of the
  class `lang_reflect_Any`, which holds the address of the value and its type. The VM
  creates and reads these objects by that class name, so a program declares the class in
  its `.type` section with exactly these two fields:

  ```kqa
  lang_reflect_Any : class { private _addr : uint64, private _type_id : uint64 }
  ```

  The arguments of `reflect_call` are an array of these boxes; its result is a box whose
  `_addr` is the address of the returned value.
- When the VM loads a library, it runs the library's **load hook** once: the function
  named `__init__` followed by the library's name (the stem of the `.kqd` file name). For
  `geometry.kqd`, that is `__init__geometry`.

## Instructions of the day

| Form | Meaning |
|---|---|
| `kql -D a.kqo -o lib.kqd` | link a dynamic library (`--dynamic`) |
| `--lazy` / `--bind-now` | how the library's symbols are bound (lazy is the default); `kqdis` shows it under FLAGS |
| `.fn __init__lib()` | the function the VM runs when it loads `lib.kqd` |
| `calln d, dynlib_load, 1` | load a library: `d` = handle or `-1` |
| `calln d, reflect_box, 1` | box the value of `d+1` |
| `calln d, reflect_call, 2` | call the function named in `d+1` with the boxes of the array in `d+2` |
| `mov (ptr) p, a` then `(T) [p + 0]` | read the value of type `T` at the address `a` |
| `kqvm -l DIR prog.kqx` | add `DIR` to the library search path (repeatable) |

## The program

### The library: `geometry.kqa`

```kqa
; geometry.kqa -- a dynamic library: two functions, a global counter,
; and the function the VM runs once when it loads the library
.export area
.export perimeter
.export calls
.export __init__geometry
.extern native io_println fn

.data
    calls : int64 0

.text
    .fn __init__geometry()
    .text
        mov r1, "geometry: loaded"
        calln r0, io_println, 1
        ret
    .end

    .fn area(w : int32, h : int32) -> int32
    .text
        mov r2, [calls]
        add r2, r2, 1
        mov [calls], r2
        mul r3, w, h
        ret r3
    .end

    .fn perimeter(w : int32, h : int32) -> int32
    .text
        mov r2, [calls]
        add r2, r2, 1
        mov [calls], r2
        add r3, w, h
        mul r3, r3, 2
        ret r3
    .end
```

Nothing here is new: a library is ordinary NXA. Each function counts its calls in the
global `calls`.

### The program: `shapes.kqa`

```kqa
; shapes.kqa -- loads geometry.kqd while it runs and calls into it by name
.export main
.extern native io_println fn
.extern native dynlib_load fn
.extern native dynlib_has fn
.extern native dynlib_unload fn
.extern native reflect_box fn
.extern native reflect_call fn
.extern native reflect_get_global fn

.type
    ; how the VM hands over a value of any type: its address and its type
    lang_reflect_Any : class { private _addr : uint64, private _type_id : uint64 }
    Args : array<lang_reflect_Any, 0>

.text
    ; prints a label and an int64
    .fn show(label : string, n : int64)
    .text
        mov r2, n
        cast r2, string
        str_cat r2, label, r2
        mov r4, r2
        calln r3, io_println, 1
        ret
    .end

    ; calls the library function `name` with two int32 and returns its int32 result
    .fn call2(name : string, a : int32, b : int32) -> int32
    .local
        args : Args
        result : lang_reflect_Any
    .text
        mov (int64) r5, 0
        newarr args, Args, r5
        mov r7, a
        calln r6, reflect_box, 1            ; box a
        push args, (lang_reflect_Any) r6
        mov r7, b
        calln r6, reflect_box, 1            ; box b
        push args, (lang_reflect_Any) r6
        mov r9, name
        mov r10, args
        calln r8, reflect_call, 2           ; name(a, b), its result boxed
        mov result, (lang_reflect_Any) r8
        mov r11, [result._addr]             ; the address of the int32 result
        mov (ptr) r12, r11
        mov r13, (int32) [r12 + 0]
        ret r13
    .end

    .fn main()
    .local
        lib : int64
        box : lang_reflect_Any
    .text
        mov r3, "geometry"
        calln r2, dynlib_load, 1            ; a handle, or -1
        mov lib, (int64) r2
        jlt lib, 0, missing

        mov (int64) r3, lib
        mov (string) r4, "area"
        calln r2, dynlib_has, 2             ; does it export `area`?
        jz (bool) r2, missing

        mov r9, "area"
        mov r10, 6
        mov r11, 7
        callk r8, call2, 3
        mov (string) r6, "area: "
        mov (int64) r7, (int32) r8
        callk r5, show, 2                   ; area: 42

        mov r9, "perimeter"
        mov r10, 6
        mov r11, 7
        callk r8, call2, 3
        mov (string) r6, "perimeter: "
        mov (int64) r7, (int32) r8
        callk r5, show, 2                   ; perimeter: 26

        mov (string) r3, "calls"
        calln r2, reflect_get_global, 1     ; the library's global, boxed
        mov box, (lang_reflect_Any) r2
        mov r12, [box._addr]
        mov (ptr) r13, r12
        mov (string) r6, "calls: "
        mov r7, (int64) [r13 + 0]
        callk r5, show, 2                   ; calls: 2

        mov (int64) r3, lib
        calln r2, dynlib_unload, 1
        mov (int32) r14, 0
        halt r14
    missing:
        mov (string) r3, "geometry.kqd: not found, or no area"
        calln r2, io_println, 1
        mov (int32) r14, 1
        halt r14
    .end
```

The parts worth a second look:

- **`call2`** is the bridge. It builds an `Args` array, boxes each argument with
  `reflect_box` (the box records the slot's type, `int32` here) and pushes the boxes.
  `reflect_call` finds the exported function by name among the loaded libraries, checks
  the argument count, runs it, and boxes its result. A native's result is untyped
  (lesson 22), so each `push` and the `mov result, …` read it with a modifier.
- **Reading through an address.** `[result._addr]` is a `uint64`. `mov (ptr) r12, r11`
  makes it a reference slot, so that `(int32) [r12 + 0]` reads the four bytes there as an
  `int32`. The global `calls` is read the same way, as an `int64`.
- **Checking before calling.** `dynlib_load` answers `-1` when nothing is found, and
  `dynlib_has` tells whether a symbol is exported; the program stops with a message
  instead of calling into nothing.
- The library is named `"geometry"`: the VM adds the `.kqd` extension.

## Build and run

Build the library, then the program, and put the library in a directory of its own:

```bash
kqa -s -o geometry.kqo geometry.kqa
kql -D geometry.kqo -o geometry.kqd
mkdir -p plugins && mv geometry.kqd plugins/
kqa -s -o shapes.kqo shapes.kqa
kql shapes.kqo -o shapes.kqx -L $KOLOQ_STD_LIB --libs base --libs actor
```

Run it without telling the VM where the library is:

```bash
kqvm shapes.kqx; echo rc=$?
```

```text
geometry.kqd: not found, or no area
rc=1
```

The VM looks for a `.kqd` in the current directory and in its library search path: the
directories given with `-l` (as many as you like), or else those listed in the
environment variable `KOLOQ_LIB_DIR`, or else `./lib`. Point it at `plugins`:

```bash
kqvm -l plugins shapes.kqx; echo rc=$?
```

```text
geometry: loaded
area: 42
perimeter: 26
calls: 2
rc=0
```

The first line comes from `__init__geometry`, run by the VM inside `dynlib_load`, before
the program's next instruction. `KOLOQ_LIB_DIR=plugins kqvm shapes.kqx` gives the same
output.

## Look inside with `kqdis`

`kqdis` reads a `.kqd` like any other binary. It starts with a header:

```bash
kqdis plugins/geometry.kqd -o geometry.kqa
```

```text
KQD Dynamic Library Disassembly
Data size: 8 bytes
Pool size: 20 bytes
BSS size: 16 bytes
Text size: 240 bytes
GOT size: 0 bytes
PLT size: 0 bytes
Exports: 22
Imports: 0
Init function: 0x00000001

┌───────┐
│ FLAGS │
└───────┘
LAZY_BINDING
```

- **Init function** is set because the library has a function named `__init__geometry`.
- **Exports** counts your three functions and your global, plus the functions of the base
  libraries linked in (the standard exception classes' methods, the actor root class's
  handlers): the library carries everything it needs.
- **FLAGS** says how the symbols are bound. Link with `--bind-now` and it reads
  `BIND_NOW`.

After the header comes an NXA listing, with your code in it:

```kqa
    .fn area(w : int32, h : int32) -> int32
    .frame 4
    .text
        mov r2, [calls]                              ; 4: LOADG
        add r2, r2, 1                                ; 5: ADDLK
        mov [calls], r2                              ; 6: STOREG
        mul r3, w, h                                 ; 7: MULI
        ret r3                                       ; 8: RET
    .end
```

The `.data` section is there too, with `calls : int64 0`.

A Koloq program compiled by `kqc` against a module built as a `.kqd` calls the module's
functions with the instruction `callx`, through a table of imports that the VM binds when
it loads the library. You will meet `callx r2, import0, 0` in the `kqdis` listing of such a
program; the NXA programs of this lesson use the run-time route above.

## Exercises

1. Make `area` print `area called` each time it runs. Rebuild **only** the library and run
   `shapes.kqx` again, without assembling or linking it.
2. Link the same object as `geo.kqd` (`kql -D geometry.kqo -o geo.kqd`) and load `"geo"`
   in the program. What disappears from the output, and why?

<details>
<summary>Solutions</summary>

1. Add two lines at the top of `area`'s body (its slots 2 and 3 are taken further down,
   so the call uses 4 and 5):

   ```kqa
       .fn area(w : int32, h : int32) -> int32
       .text
           mov r5, "area called"
           calln r4, io_println, 1
           mov r2, [calls]
   ```

   Then `kqa -s -o geometry.kqo geometry.kqa && kql -D geometry.kqo -o plugins/geometry.kqd`
   and `kqvm -l plugins shapes.kqx`:

   ```text
   geometry: loaded
   area called
   area: 42
   perimeter: 26
   calls: 2
   ```

2. The line `geometry: loaded` disappears:

   ```text
   area: 42
   perimeter: 26
   calls: 2
   ```

   The load hook is the function named `__init__` plus the **library's** name. The library
   is now `geo`, and it has no `__init__geo`.

</details>

## Pitfalls

- **Using the result of `dynlib_load` without testing it.** A missing library gives `-1`;
  calling into it gives nonsense. Test the handle, and `dynlib_has` the symbols you need.
- **Reading a box field from an untyped slot.** `[r2._addr]` needs `r2` to have a known
  class: copy the native's result into a typed slot first
  (`mov box, (lang_reflect_Any) r2`). A modifier inside the brackets is not allowed.
- **Declaring the box class with other fields or another name.** The VM builds and reads
  `lang_reflect_Any` by name and by field position: `_addr`, then `_type_id`.
- **Naming the load hook after the source file.** Without `--init`, it follows the output
  file: for `-o plugins/geometry.kqd`, `__init__geometry`. `kql -D --init f --fini g` names
  the hooks instead; the VM runs the fini when the last `dynlib_unload` of the library comes.

## Summary

- `kql -D` builds a self-contained `.kqd` whose exports are your exported functions and
  globals; `kqdis` shows its header, flags and code.
- A program loads it at run time with `dynlib_load` and calls into it by name with
  `reflect_call`, passing and receiving values boxed in `lang_reflect_Any`.
- The VM runs `__init__<library>` when it loads the library, and searches the current
  directory, then `-l` directories, `KOLOQ_LIB_DIR` or `./lib`.

Next, [lesson 24](24-ffi-c-interop.md) goes one step further out: calling functions
written in C.
