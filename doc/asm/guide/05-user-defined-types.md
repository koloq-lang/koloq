# 5. User-Defined Types

Types are declared in the `.type` section, one per line (a declaration in braces or angle
brackets may span several lines). A type must be declared before it is used; `forward`
declares a struct, a class, an interface, an actor class or an actor interface ahead of its
definition.

```
type_decl := name ":" type_spec
           | "forward" name ":" ( "struct" | [ "actor" ] ( "class" | "interface" ) )
```

The type of every slot, field, parameter and global is a primitive type
([Chapter 4](04-data-types.md)), a type of this section, or an external type
(`.extern Name type`).

## 5.1 Aliases

```kqa
.type
    UserId : int32
    Score  : UserId
```

An alias stands for the type it names: an `int32` slot and a `UserId` slot are of the same
class for every instruction.

## 5.2 Sized strings

```kqa
.type
    Name : string<32>
```

`string<N>` is a string of at most `N` characters. Only `string` takes a size
(`KQA-E105`).

## 5.3 Structs

```kqa
.type
    Point  : struct { x : int32, y : int32 }
    Circle : struct {
        center : Point,
        radius : float32
    }
```

A struct is a value: a local or a parameter of a struct type holds it in its slots
([3.2](03-frames-and-slots.md#32-composites-by-value)), an assignment copies it.

### Layout

Fields follow each other in declaration order; **each field starts at the next multiple
of 4 bytes**. A struct's size is the end of its last field.

| Field type | Bytes |
|---|---|
| `int8`, `uint8`, `bool`, `char` | 1 |
| `int16`, `uint16` | 2 |
| `int32`, `uint32`, `float32`, `wchar`, an enum | 4 |
| `int64`, `uint64`, `float64`, `string`, `ptr`, an array, a future, a function | 8 |
| a class or an actor class | 8 (a reference) |
| a struct or a tuple | its size, inline |
| a variant | its size, inline |

```kqa
.type
    Mixed : struct { a : int32, b : char, c : int32, d : int64, e : int8, f : string }
```

| Field | Offset | Note |
|---|---|---|
| `a` | 0 | |
| `b` | 4 | one byte, then 3 bytes of padding |
| `c` | 8 | |
| `d` | 12 | an `int64` is aligned to 4 bytes too |
| `e` | 20 | |
| `f` | 24 | size 32: a tag slot and two payload slots |

## 5.4 Forward declarations

```kqa
.type
    forward Node : struct
    NodeRef : ptr<Node>
    Node : struct { value : int32, next : NodeRef }
```

A `forward` type must be defined later in the section (`KQA-E216`), as what it was
declared: `forward Worker : actor class` is defined `Worker : actor class …` (an actor
class whose methods take an `array<Worker>`).

## 5.5 Enums

```kqa
.type
    Level : enum { Debug = 0, Info = 1, Warning = 2, Error = 3 }
    Ordering : enum { LESS = -1, EQUAL = 0, GREATER = 1 }
```

Every constant gives its value, an integer that fits in `int32`, negative ones included
(as the language allows them: `root.Ordering`); names and values are unique
(`KQA-E213`). An enum value is held as a 32-bit integer and written as
its number in code (`mov level, 2`); the names describe the type for reflection.

An enum marked `#flags` in Koloq is a `flags enum`: its values are sets of its members' bits,
and its type entry has its own kind (`FLAGS_ENUM`), which reflection reports.

```kqa
.type
    Access : flags enum { READ = 1, WRITE = 2, EXEC = 4, ALL = 7 }
```

It is written and held as any enum; `flags` before another word than `enum` is `KQA-E105`.
The disassembler writes every type of that kind so, and an external one is declared
`.extern Access type flags enum`.

## 5.6 Pointers

```kqa
.type
    IntRef  : ptr<int32>
    NodeRef : ptr<Node>
```

`ptr<T>` names a reference to a `T`. Written in place (not as a named type of `.type`), it
can type a field of a struct or a class, or a parameter in a method's signature; anywhere
else, declare it as a named type (`KQA-E105`). The untyped reference is the primitive
`ptr`.

## 5.7 Tuples

```kqa
.type
    Pair : tuple<int32, string>
```

A tuple lays its elements out as a struct lays out its fields: 4-byte aligned, in order.
`Pair` takes 12 bytes (`int32` at 0, `string` at 4).

## 5.8 Variants

```kqa
.type
    Value : variant<1: int32, 2: float64, 3: string>
```

Each alternative has an explicit tag, a non-negative integer that fits in `uint32`, unique
in the variant (`KQA-E213`). A variant holds a 4-byte tag followed by room for its largest
alternative, rounded to 4 bytes: `Value` takes 12 bytes. Tag 0 means "no value".

## 5.9 Arrays

```kqa
.type
    Ints   : array<int64, 0>        ; a dynamic array
    Three  : array<int32, 3>        ; a fixed-size array of 3 elements
```

The size is required: 0 makes a dynamic array (it grows with `push` and `insert`), any
other value a fixed-size one. An array is a heap object: a slot holds a reference to it.
[Chapter 16](16-arrays.md) gives the instructions.

## 5.10 Function types

```kqa
.type
    BinaryOp : fn(int32, int32) -> int32
    Handler  : fn(ptr)
```

A function type lists at least one parameter type. A slot of a function type holds a
reference to a function, called with `callr` ([14.4](14-calls.md#144-callr-a-function-value)).

### Function values: `fnobj`

A function value of the language -- a closure: its environment and its code -- is stored as the
tuple `__kq_funcobj`, the same for every signature. Where a type holds one, its member is
written with the value's signature:

```kqa
.type
    __kq_funcobj : tuple<ptr, int64>
    Rule  : struct { name : string, check : fnobj(int32) -> bool }
    Steps : array<fnobj(int32) -> int32, 0>
```

`fnobj(T, ...) -> R` goes where a member's type goes -- a field, an array's element, a tuple's
element, a variant's arm -- and stands for `__kq_funcobj` (declared in `.type`, or made by the
assembler when it is not). The signature goes into the object's block `fsig`
([`kqo.md`](../../format/kqo.md) §10.4): a `FUNCTION` type named `fnobj(int32)->bool`, the one a
`.type` line of that name declares (`kqdis` lists it so), or a new one. `fn(...)` keeps its sense:
a reference to a function, one word.

## 5.11 Futures

```kqa
.type
    IntFuture : future<int32>
```

The result of an asynchronous actor call ([Chapter 19](19-actors-concurrency.md)).
`future` alone, without `<T>`, is the future of any result (type 18): the compiler gives it
to a variable that goes over an `array<future<T>>`.

A stream is declared the same way, and named as the result of an actor method that gives one:

```kqa
.type
    IntStream : stream<int32>
```

Its handle is the slot of the `actor_call_async` to that method; the method gives its values
with `stream_yield` and ends with a bare `ret`, and the reader takes them with `stream_next`
([Chapter 19](19-actors-concurrency.md); the VM's `kqvm.md` section 13). `stream` is a reserved
word, and `stream` alone is no type: a handle whose element is not said is a `future` alone,
as the compiler types every stream it holds (a listing of its code writes them so).
`stream_next` reads it too, and leaves the value untyped: it is read with a modifier
([7.4](07-slot-types.md#74-results-the-assembler-cannot-type)), `mov v, (int32) r8`.

## 5.12 Classes

```kqa
.type
    Shape : class {
        protected side : int64,
        public virtual @area : fn(ptr) -> int64,
        public @describe : fn(ptr) -> string
    }
    Square : class extends Shape {
        public virtual @area : fn(ptr) -> int64
    }
```

A member is a field (`name : type`) or a method (`@name : fn(...)`), preceded by its
visibility, `public`, `private` or `protected`, then by any of `static`, `virtual`,
`transient` (a field left out of a copy) and `signal` (a method entry without code, 19.6),
in the order written, which the type table keeps: `public static virtual @m : fn(ptr)`,
`private transient t : int32`. A member without a visibility has no modifier, as the members
the compiler gives the classes it makes (an iterator's state, a generator's frame); a
listing of its code writes them so. A method's signature lists `self` first, usually as
`ptr`.

A class extends one or more classes (`extends A, B`) and implements interfaces
(`implements I, J`, after its parents). Each name is a type declared before it, by `.type`
or `.extern`, and a name that is none is refused at its own line (`KQA-E214`); a class
cannot extend a struct or itself (`KQA-E214`). Field and method names are unique within a
class (`KQA-E213`).

### Methods

A method is implemented by a function named `Class@method` whose first parameter is
`self`:

```kqa
    .fn Square@area(self : Square) -> int64
    .text
        mov   r1, [self.side]
        mul   r1, r1, r1
        ret   r1
    .end
```

A `virtual` method is dispatched on the object's class by `callm`; the VM builds each
class's table of virtual methods from the type registry: the parents' virtual methods
first, then the class's own, each slot holding the `Class@method` function of the most
derived class that implements it. A non-virtual method is called directly with `callk
d, Class@method, n`. [Chapter 15](15-objects-and-fields.md) shows both.

### Interfaces

An interface lists methods without functions: a call through it runs the method of the
object's class. A class that implements two interfaces declaring a method of the same name
can give each its own body: the member `@I.m` is the method `m` of the interface `I`, and
the function that implements it is named `Class@I.m`. It is called through a view of the
interface (`cast` to `I`, then `callm I.m`), or directly by its name with `callk`:

```kqa
.type
    Left : interface { @side : fn(ptr) -> int64 }
    Right : interface { @side : fn(ptr) -> int64 }
    Square : class implements Left, Right { public n : int64, public virtual @Left.side : fn(ptr) -> int64, public virtual @Right.side : fn(ptr) -> int64 }
.text
    .fn Square@Left.side(self : Square) -> int64
    .text
        mov   (int64) r1, [self.n]
        add   r1, r1, r1
        ret   r1
    .end

    .fn Square@Right.side(self : Square) -> int64
    .text
        mov   (int64) r1, [self.n]
        ret   r1
    .end
```

A subclass that declares neither inherits the slots its parent filled. The whole program,
with the calls, is `tests/vm/kqa/programs/28_interfaces.kqa`.

### Layout of an object

An object starts with an 8-byte word the VM uses to find the class's table of virtual
methods. The fields of the classes it extends follow, then its own, each at the next
multiple of 4 bytes. The first own field of a class without parents is at offset 8.

```kqa
.type
    Obj : class { public a : int32, public b : int64, public c : bool }
    Sub : class extends Obj { public d : int32 }
```

`Obj`: `a` at 8, `b` at 12, `c` at 20. `Sub`: the same, then `d` at 24.

## 5.13 Actor classes

```kqa
.extern koloq_actor type

.type
    Counter : actor class extends koloq_actor {
        private value : int32,
        public virtual @onStart : fn(ptr),
        public virtual @increment : fn(ptr, int32)
    }
```

An actor class extends only actor classes (`KQA-E215`), and a plain class cannot extend
one. `koloq_actor`, from the base library, is the root of actor classes.
[Chapter 19](19-actors-concurrency.md) describes actors.

## 5.14 An example: a layout checked by offsets

The program writes the fields of `Mixed` by name and reads them back by offset
([15.3](15-objects-and-fields.md#153-fields-by-offset)):

```kqa
; layout.kqa: the offsets of section 5.3
.export main
.extern native io_println fn
.extern native convert_to_radix fn

.type
    Mixed : struct { a : int32, b : char, c : int32, d : int64, e : int8, f : string }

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

    .fn main()
    .local
        m : Mixed
        p : ptr
    .text
        mov   [m.c], 3
        mov   (int64) r10, 40000000000
        mov   [m.d], r10
        mov   [m.e], -5
        lea   p, m                          ; the address of m's bytes
        mov   r11, (int32) [p + 8]          ; c
        mov   (int64) r21, (int32) r11
        callk r20, show, 1
        mov   r21, (int64) [p + 12]         ; d
        callk r20, show, 1
        mov   r12, (int8) [p + 20]          ; e
        mov   (int64) r21, (int8) r12
        callk r20, show, 1
        mov   (int64) r22, 0
        halt  r22
    .end
```

```text
3
40000000000
-5
```

## 5.15 The rank of the type table

The object's type table lists the unit's types in one order, and a type's id is its rank
in it, from `0x100`:

1. the external types first, in the order of their `.extern … type` lines
   ([15.2](15-objects-and-fields.md#152-fields-by-name));
2. then the types of `.type`, in the order of their first line: a `forward` type at its
   `forward` line ([5.4](#54-forward-declarations));
3. right after a definition, the types it makes and no line declares: the pointers written
   in place in it (`ptr<T>` in a field, then in a method's parameters), then the function
   type of each of its methods, in their order; a method of the same name and signature in
   a later class reuses the first one's.

`kqdis` lists a table in that order: each definition after the types it names, a struct or a
class that a definition names before its own line declared `forward` there. The compiler
ranks its objects by the same listing, so that `kqdis` then `kqa` give the same table back.

## 5.15 Written names

A type of a module has a name with its module's dots written `_` (`net_TcpStream`); the name the
source writes (`net.TcpStream`) is given by a line of its own in the same `.type` section:

```kqa
.export main
.type
    net_TcpStream : class { public fd : int32 }
    net_TcpStream written "net.TcpStream"
    geo_Point : struct { x : int32, y : int32 }
    geo_Point written "geo.Point"
.text
    .fn main()
    .local
        s : net_TcpStream
        p : geo_Point
    .text
        newobj s, net_TcpStream
        mov [p.x], 1
        mov (int32) r9, 0
        halt r9
    .end
```

- The line names a struct, a class, an interface, an enum or a variant the section defines,
  before or after its definition; an alias, a primitive, a `forward` declaration alone and an
  external type have none ([KQA-E232](appendix-d-error-codes.md#kqa-e232--written-name-of-no-type-of-its-own)).
- A type has one written name ([KQA-E233](appendix-d-error-codes.md#kqa-e233--type-written-twice)),
  of 1 to 1024 bytes and no control character ([KQA-E234](appendix-d-error-codes.md#kqa-e234--bad-written-name)).
- `written` is a word of the line only: a type, a field or a local may still be named `written`.
- The object carries the names in its block `tnam`, the linker in the RTTI's
  ([`rtti.md`](../../format/rtti.md) §9 bis). They are for display only: the VM's messages, a
  trace, `koloq-dbg`, `koloq-prof`. Nothing joins or looks a type up by them.
- `kqdis` writes the line right after the type's definition, so that `kqdis` then `kqa` give the
  same object back. The compiler writes one for each type of a module it defines.
