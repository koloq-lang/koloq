# 92. `lang.reflect`

`lang.reflect` is **active reflection**: read/write fields by name, invoke methods and
functions by name, and instantiate types dynamically — on values described by
[`lang.rtti`](93-lang.rtti.md) metadata. Its main use is a `.kqd` module loaded at
runtime via [`lang.dynlib`](89-lang.dynlib.md), whose symbols the static program's own
RTTI doesn't otherwise know about.

```koloq
import lang.reflect
```

> **Two kinds of names.** Fields and methods (`get_field`, `set_field`, `has_field`,
> `invoke`, `invoke_void`, `has_method`) take the name as written in the source
> (`"greet"`). Free functions and globals (`call`, `call_void`, `has_function`,
> `get_global`, `set_global`) take the **decorated** symbol a module exports (e.g.
> `greeter_add_s7ba648f548`), and `create_by_name` the type's qualified name (e.g.
> `greeter_Greeter`). Discover the real names via `Module.exports()` (see
> [`lang.dynlib`](89-lang.dynlib.md#892-inspecting)), or read them in the listing `kqdis`
> writes of the library. The decorated name ends with the key of the function's signature
> ([KQO format, §12.1](../../format/kqo.md#121-the-names-of-functions-and-types-and-the-signature-key)): it changes when a parameter's or the result's type changes,
> and a class there is named with its module (the key of `area(s : Shape)` in module `geo`
> is made of `geo_Shape`, not `Shape`). A program that writes such a
> name in its text writes it again after such a change; one that looks it up through
> `exports()` does not.

## 92.1 `Any` — a Boxed, Dynamically-Typed Value

```koloq no-check
lang.reflect.box<T>(value: T) -> Any

fn type() -> lang.rtti.TypeInfo
fn unbox<T>() -> T           // throws ReflectException if T doesn't match the boxed type
fn is_a<T>() -> bool
fn to_string() -> string
```

```koloq
var a : lang.reflect.Any = lang.reflect.box<int32>(42)
if a.is_a<int32>() {
    io.println("{a.unbox<int32>()}")
}
```

An `Any` names its value by a handle the VM keeps, never by an address: only `box` and the
functions of this module make one that names a value. An `Any` made by hand names none -- a
field read or a call on it raises `ReflectException` --, and a value is read only as its own
type. The value lives as long as an `Any` holds it, a collection or a compaction included; a
`clone` of an `Any` holds a copy of its value. An `Any` names a value of the actor that made it:
sent to another actor, it holds a copy there. Its fields are private. A refused access raises `ReflectException`, whose
message names what was not found or refused and the type: `plugin_Greeter has no public field
'secret'`.

## 92.2 Fields

```koloq no-check
lang.reflect.get_field(obj: Any, name: string) -> Any
lang.reflect.set_field(obj: Any, name: string, value: Any) var
lang.reflect.has_field(obj: Any, name: string) -> bool
```

## 92.3 Methods and Dynamic Construction

```koloq no-check
lang.reflect.invoke(obj: Any, name: string, args: array<Any>) -> Any
lang.reflect.invoke_void(obj: Any, name: string, args: array<Any>)
lang.reflect.has_method(obj: Any, name: string) -> bool

lang.reflect.create(type: lang.rtti.TypeInfo, args: array<Any>) -> Any
lang.reflect.create_by_name(type_name: string, args: array<Any>) -> Any
```

> **The method must exist in the running code.** When a program is linked, a method
> that nothing in the program calls is left out. Invoking it by reflection then throws
> `ReflectException`, even though the class declares it. Methods of a class exported by
> a loaded `.kqd` module are always available.

### Spawning an actor

```koloq no-check
lang.reflect.spawn_type(type: lang.rtti.TypeInfo) -> Actor
lang.reflect.spawn_by_name(type_name: string) -> Actor
module.spawn_by_name(class_name: string) -> Actor   // module: a lang.dynlib.Module
```

An actor class known only at run time -- a plugin's worker -- is started as `spawn` starts
one: its descriptor applied (`runtime/<class>.actor`, [chapter 44](44-supervision-pools.md)),
then `init`, then `onStart`. The class must be an actor class, not abstract, with an `init`
that takes no argument; otherwise `ReflectException`. A descriptor that refuses the spawn
throws `ActorException`, as `spawn` does. `spawn_by_name` searches every loaded module, the
first loaded first; `module.spawn_by_name` takes the class of that load, when two versions of
one module are loaded together. (`spawn` alone is a keyword, hence `spawn_type`.)

```koloq no-check
import lang.actor
import lang.dynlib
import lang.reflect

var plugin : lang.dynlib.Module = lang.dynlib.load("plugins/workers.kqd")
var w : Actor = plugin.spawn_by_name("workers_Resizer")
io.println(lang.actor.info_of(w).class_name())   // workers_Resizer
```

The reference is an `Actor`: to send it messages, a program that does not know the class
registers it (`lang.actor.register(name, w)`) and takes it back as an `actor interface` both
sides share, `lang.actor.find<I>(name)` ([88.1](88-lang.actor.md)).

## 92.4 Free Functions and Globals

```koloq no-check
lang.reflect.call(name: string, args: array<Any>) -> Any
lang.reflect.call_void(name: string, args: array<Any>)
lang.reflect.has_function(name: string) -> bool

lang.reflect.get_global(name: string) -> Any
lang.reflect.set_global(name: string, value: Any) var
```

> **Only loaded modules are searched.** `call`, `call_void` and `has_function` reach
> functions exported by a loaded `.kqd` module. A free function of the running program
> itself is not reachable, even under its decorated name. When two loads export the name (two
> versions of one module), `call` reaches the first loaded; `module.call(name, args)` and
> `module.call_void(name, args)` reach the one of a given `lang.dynlib.Module`
> ([89.3](89-lang.dynlib.md#893-two-versions-of-one-module)).

```koloq no-check
import lang.dynlib

var plugin : lang.dynlib.Module = lang.dynlib.load("plugins/greeter.kqd")
for var e in plugin.exports() {
    if e.kind() == lang.dynlib.ExportKind.FUNCTION {
        io.println(e.name())   // the real, mangled name to pass to call/invoke
    }
}
var result : lang.reflect.Any = lang.reflect.call("greeter_add_s7ba648f548", [
    lang.reflect.box<int32>(2), lang.reflect.box<int32>(3)
])
io.println("{result.unbox<int32>()}")
```

Every mismatch — an unknown field/method/function/global name, an `unbox<T>` that
doesn't match the boxed type, a constructor argument mismatch — throws
`ReflectException` (extends `Exception`, see [`root`](48-root.md)).


---

## Example Demonstrator

A complete, runnable demonstrator program covering reflection and RTTI is available in [`doc/lang/demo/vm_reflect_rtti/`](../demo/vm_reflect_rtti/):
- [`main.kq`](../demo/vm_reflect_rtti/src/main.kq)
- [`README.md`](../demo/vm_reflect_rtti/README.md)

---

Continue to [`lang.rtti`](93-lang.rtti.md).
