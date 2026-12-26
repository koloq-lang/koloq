# 93. `lang.rtti`

`lang.rtti` is **passive** run-time type information: identify a value's type, read its
name/kind/size/fields/methods, walk the class hierarchy, compare types, and capture the
current call stack. It only *reads* metadata the compiler already produced. For
**active** reflection (reading/writing fields or invoking methods by name), see
[`lang.reflect`](92-lang.reflect.md), built on top of this module.

```koloq
import lang.rtti
```

Unlike most standard modules, `lang.rtti` is never implicitly imported — always
`import` it explicitly.

## 93.1 Getting a `TypeInfo`

```koloq no-check
lang.rtti.type_of<T>(value: T) -> TypeInfo    // the DYNAMIC type — e.g. Dog for a
                                                 // Dog() stored in an Animal-typed variable
lang.rtti.type_info<T>() -> TypeInfo          // the type T itself, without a value
lang.rtti.type_by_name(name: string) -> TypeInfo
lang.rtti.size_of<T>() -> uint64
lang.rtti.align_of<T>() -> uint64
```

For an actor reference, `type_of` gives the class of the actor it names while that actor lives,
and the root class `Actor` once it has stopped, or for `nil`.

`type_info<T>()` describes a type named by a type argument. In a generic it gives the type the
parameter stands for, an actor interface included, where there is no value to ask, or only a nil
reference, which `type_of` calls `Actor`:

```koloq
import io

actor interface Greeter {
    fn greet() -> string
}

fn contract_name<I is actor interface>() -> string {
    var t : lang.rtti.TypeInfo = lang.rtti.type_info<I>()
    return t.name()
}

io.println(contract_name<Greeter>())
io.println(lang.rtti.type_info<int32>().name())    // INT32
```

The name is the one the type is registered under: the dots of its module are written `_`
(`net_TcpStream` for `net.TcpStream`), and under `koloq-repl` a type declared in the session is
prefixed by `repl_<n>_`. `type_by_name` finds a class, a struct, an enum and an interface by
that name; it finds no primitive type. Arrays, maps and function types have names of the
compiler's own, which are not meant to be read or looked up.

## 93.2 `TypeInfo`

```koloq no-check
fn name() -> string / kind() -> enum TypeKind / size() -> uint64 / type_id() -> uint64
fn parent() -> TypeInfo / has_parent() -> bool
fn is_derived_from(other: TypeInfo) -> bool
fn equals(other: TypeInfo) -> bool
fn fields() -> array<FieldInfo> / methods() -> array<MethodInfo>
fn signals() -> array<MethodInfo>   // the signals the type declares, in the order of their rank
fn element_type() -> TypeInfo    // for array, pointer and future kinds (RttiException otherwise)
fn is_actor() -> bool / is_future() -> bool
```

`kind()` is one of `TypeKind`: `PRIMITIVE`, `STRUCT`, `TUPLE`, `ENUM`, `VARIANT`,
`CLASS`, `ARRAY`, `POINTER`, `FUNCTION`, `ACTOR` (an `actor class`), `FUTURE`,
`INTERFACE` (an `interface`), `ACTOR_INTERFACE` (an `actor interface`) and `FLAGS_ENUM`
(an enum marked `#flags`, chapter 16). `ITERATOR` is
reserved and never returned: an iterator reports the type the compiler generates for it.

`methods()` lists the methods the source declares. The ones the compiler makes itself,
named `__...__` (such as `__init_fields__`, which runs the initialisers of the
attributes), are not listed.

```koloq
import io

class Animal {
    var name : string = "Rex"
    fn init() { return }
}
class Dog extends Animal {
    var age : int32 = 3
    fn init() { super.init() }
}

var pet : Animal = Dog()
var t : lang.rtti.TypeInfo = lang.rtti.type_of<Animal>(pet)
io.println("{t.name()} size={t.size()}")
```

In a compiled program `t.name()` is `Dog`; under `koloq-repl` a type declared in the session
is named `repl_<n>_Dog`, so `type_by_name("Animal")` below finds `Animal` only in a
compiled program:

```koloq no-check
if t.is_derived_from(lang.rtti.type_by_name("Animal")) {
    io.println("is an Animal")
}
```

## 93.3 Fields and Methods

```koloq no-check
export enum Visibility { PUBLIC = 0, PROTECTED = 1, PRIVATE = 2 }

// FieldInfo
fn name() -> string / offset() -> int64 / visibility() -> enum Visibility
lang.rtti.field_type(f: FieldInfo) -> TypeInfo

// MethodInfo
fn name() -> string / is_static() -> bool / is_virtual() -> bool / visibility() -> enum Visibility
fn is_signal() -> bool                     // a signal declared by `signal`
fn handled_signals() -> array<MethodInfo>  // the signals a method marked `handles` receives
lang.rtti.signature(m: MethodInfo) -> TypeInfo
```

```koloq
for var f in t.fields() {
    io.println("{f.name()}: {lang.rtti.field_type(f).name()} ({f.visibility()})")
}
```

### Signals and their receivers

A signal ([40.8](40-messaging-sequencing.md#408-signals-emit-subscribe-and-handles)) is an
entry among the methods of its actor class or actor interface: `is_signal()` tells it, and
`TypeInfo.signals()` lists them in their order. `handled_signals()` gives, for a method
marked `handles`, the signals it receives, read in the receivers table of the program and
of its libraries, each in the type that declares it:

```koloq
actor class Feed extends Actor {
    signal posted(text : string)
    signal closed()
}

actor class Reader extends Actor {
    fn read(text : string) handles Feed.posted var {
    }
}

val feed : Feed = spawn<Feed>()
val reader : Reader = spawn<Reader>()
var ft : lang.rtti.TypeInfo = lang.rtti.type_of<Feed>(feed)
var rt : lang.rtti.TypeInfo = lang.rtti.type_of<Reader>(reader)
for var s in ft.signals() {
    io.println(s.name())                    // posted, then closed
}
for var m in rt.methods() {
    io.println("{m.name()}: {m.handled_signals().len()}")    // read: 1
}
```

## 93.4 Call Stack

```koloq no-check
lang.rtti.stack_trace() -> array<struct root.stack_trace_entry, 0>
```

The same `stack_trace_entry` struct (`fn_offset`, `call_offset`, `fp`, `fn_name`) an
`Exception`'s own `stack_trace` field carries — see [`root`](48-root.md#481-the-exception-hierarchy).

Every unresolvable lookup throws `RttiException` (extends `Exception`, see
[`root`](48-root.md)).


---

## Example Demonstrator

A complete, runnable demonstrator program covering reflection and RTTI is available in [`doc/lang/demo/vm_reflect_rtti/`](../demo/vm_reflect_rtti/):
- [`main.kq`](../demo/vm_reflect_rtti/src/main.kq)
- [`README.md`](../demo/vm_reflect_rtti/README.md)

---

This closes Part XX. Continue to Part XXI, [`template`](94-template.md).
