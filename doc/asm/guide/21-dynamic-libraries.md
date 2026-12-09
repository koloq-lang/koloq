# 21. Dynamic Libraries

A dynamic library (`.kqd`) is a unit of code the VM loads at run time, in its own module:
its functions, its fields table and its globals stay its own, and its types join the
program's registry.

## 21.1 Building a dynamic library

```kqa
; mathlib.kqa: a library exporting one function
.export triple

.text
    .fn triple(n : int64) -> int64
    .text
        mul   r1, n, 3
        ret   r1
    .end
```

```bash
kqa -s -o mathlib.kqo mathlib.kqa
kql mathlib.kqo -D -o mathlib.kqd
```

| `kql` option | Effect |
|---|---|
| `-D`, `--dynamic` | produce a dynamic library |
| `--lazy` | lazy binding (the default) |
| `--bind-now` | resolve every symbol of the library when it is loaded |
| `--init F` | the function the library runs when it is loaded |
| `--fini F` | the function it runs when it is unloaded |

A dynamic library is self-contained: the static libraries it links with are copied into
it. Its exported functions are listed by name in its export table; a program reaches its
global variables through accessor functions the library exports (`__get_<name>`,
`__set_<name>`, and `__addr_<name>` for its address).

## 21.2 Loading a library at run time

The `dynlib_` natives load and inspect a library by its path:

| Native | Arguments | Result |
|---|---|---|
| `dynlib_load` | a path (`string`) | a handle (`int64`) |
| `dynlib_is_loaded` | a path | `bool` |
| `dynlib_name`, `dynlib_path` | a handle | `string` |
| `dynlib_has` | a handle, a symbol name | `bool` |
| `dynlib_exports` | a handle | the list of its exports |
| `dynlib_type_by_name` | a handle, a type name | a type id (`uint64`) |
| `dynlib_unload` | a handle | `bool` |

A function of a loaded library is called by name through the reflection natives
(`reflect_call`, `reflect_call_void`, which take the function's name and its arguments as
an array of boxed values); the standard modules `lang.dynlib` and `lang.reflect` wrap
both families for Koloq programs.

```kqa
; load.kqa: loads mathlib.kqd at run time and asks it for two symbols
.export main
.extern native io_println fn
.extern native dynlib_load fn
.extern native dynlib_has fn
.extern native dynlib_name fn
.extern native dynlib_unload fn

.text
    .fn yes_no(b : bool)
    .text
        mov   r2, "no"
        jz    b, print
        mov   r2, "yes"
    print:
        calln r1, io_println, 1
        ret
    .end

    .fn main()
    .local
        lib : int64
    .text
        mov   r2, "mathlib.kqd"
        calln r1, dynlib_load, 1
        mov   lib, (int64) r1
        mov   (int64) r2, lib
        calln r1, dynlib_name, 1
        mov   r4, (string) r1
        calln r3, io_println, 1
        mov   r2, lib
        mov   r3, "triple"
        calln r1, dynlib_has, 2
        mov   (bool) r5, (bool) r1
        callk r4, yes_no, 1
        mov   r2, lib
        mov   r3, "square"
        calln r1, dynlib_has, 2
        mov   (bool) r5, (bool) r1
        callk r4, yes_no, 1
        mov   r2, lib
        calln r1, dynlib_unload, 1
        mov   (int64) r6, 0
        halt  r6
    .end
```

Run in the directory that holds `mathlib.kqd`:

```text
mathlib.kqd
yes
no
```

## 21.3 Libraries a program imports

A program linked against a dynamic library calls its functions through the executable's
**imports table**: each imported function is an entry, called with `callx` (`CALLX`), and
the VM loads the libraries the executable names, then binds the entries, before `main`
runs. `kqc` links a program that way when it imports a dynamic library; `kql` does it for
`--libs NAME` when it finds `NAME.kqd` and no `NAME.kqs`. The NXA program declares the
function `.extern f fn` and calls it with `callk`: the linker turns the call into `callx`.

```bash
kql user.kqo -o user.kqx -L . -L $KOLOQ_STD_LIB --libs base --libs actor --libs mathlib
kqvm -l . user.kqx
```

## 21.4 Where the VM looks

| `kqvm` option | Effect |
|---|---|
| `-l DIR`, `--lib-dir DIR` | a directory where `.kqd` libraries are looked for (repeatable) |
| `--dynlib-size SIZE` | the memory region reserved for loaded libraries |
| `--dynlib-allow LIST` | the libraries a program may load |
| `--type-table N` | the entries of the program's type table, which the libraries' types share (1048576, the most, by default; at least 4096) ([`kqd.md`](../../format/kqd.md) §12) |
