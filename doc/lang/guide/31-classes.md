# 31. Classes

A class is a reference type that groups data (attributes) and behavior (methods). Unlike
structs, classes support constructors, methods, inheritance, access modifiers, operator
overloading, and virtual dispatch.

## 31.1 Declaring a Class

```koloq
class A {
    var visible : bool = true
    static var count : int8 = 0

    fn init() {
        return
    }

    fn f() -> int8 {
        return 0
    }
}
```

## 31.2 Constructors: `init`

The constructor is the `init` method. A class declares at least one (`Class must have a
constructor`), and may declare several, overloaded; an abstract class may declare none
([33.9](33-inheritance.md#339-abstract-classes)).

```koloq
class B {
    fn init() {
        return
    }

    fn init(x : int8) {
        return
    }
}
```

Instances are created by calling the class like a function:

```koloq
var b1 : B = B() // calls init()
var b2 : B = B(1) // calls init(int8)
```

## 31.3 Attributes

Attributes are declared with `var` or `val` (and optionally `static`). They may have
default initializers.

```koloq
class Counter {
    val name: string       // immutable instance attribute
    var count: int32       // mutable instance attribute

    fn init(n: string) var {
        self.name = n
        self.count = 0
    }
}
```

`val` attributes are given their value by a constructor and cannot be reassigned
afterward: not through an instance (`c.name = "x"`), not by a method, and nothing
reached through one can be changed either (`c.pos.x = 1` when `pos` is a `val`). A
constructor may assign them anywhere in its body.

The initializers run on the new object, in the order the attributes are declared, before
the constructor's body. An initializer may read the attributes declared **before** it,
named alone or through `self`; one declared after it still holds its zero value. What the
constructor assigns comes afterwards:

```koloq
class Sizes {
    var a : int32 = 3
    var b : int32 = a * 10            // reads `a`, declared before: 30
    val c : int32 = self.a + self.b   // 33

    fn init() {
        self.a = 5                    // after the initializers: b and c keep 30 and 33
    }
}

var z : Sizes = Sizes()
io.println("{z.a} {z.b} {z.c}")       // 5 30 33
```

## 31.4 Methods

Methods are declared with `fn`. They access instance state through `self`.

```koloq
class Counter {
    var count : int32

    fn init() var {
        self.count = 0
    }

    fn get() -> int32 {
        return self.count
    }

    fn increment() var {        // mutating method (see chapter 35)
        self.count = self.count + 1
    }
}
```

## 31.5 `self`

`self` refers to the current instance. It is used to access attributes and call other
methods, and to disambiguate from local variables that shadow members.

```koloq
class Person {
    var name : string
    var age : int8

    fn init(name : string, age : int8) var {
        self.name = name
        self.age = age
    }
}
```

## 31.6 Static Members

`static` attributes and methods belong to the class itself rather than to instances.

```koloq
class Registry {
    static var count : int8 = 0

    fn init() {}

    static fn create() -> Registry {
        return Registry()
    }
}

var counter : int8 = Registry.count // access static attribute
var a3 : Registry = Registry.create() // call static method
```

A static attribute is always named by its class, `Registry.count`, to read it as to write
it. Reaching it through an instance -- `a3.count`, `self.count` in a method, or the result
of a call such as `Registry.create().count` -- is a compile-time error ("Cannot access
static member 'count' via instance. Use 'Registry.count' instead"). Inside a method of the
class, the bare name `count` also refers to the class's attribute. A static method, which
reads no instance, may still be called through one (`a3.create()`).

Static attributes with `val` define class-level constants -- `Config.DEFAULT_NAME = "x"`
is a compile-time error:

```koloq
class Config {
    static val DEFAULT_NAME: string = "default"
    static var instance_count: int32 = 0

    fn init() var {
        Config.instance_count = Config.instance_count + 1
    }
}
```

## 31.7 Accessing Members

Instance attributes and methods are accessed through an instance with the dot operator.

```koloq
var a1 : A = A()
var result : int8 = a1.f() // method call
var is_visible : bool = a1.visible // attribute access
```

## 31.8 Nested Types

A class can declare nested `struct`, `enum`, `typedef`, and members with access
modifiers. Nested types are reached with `ClassName.TypeName` (subject to access rules).

```koloq
class BaseClass {
    struct struct_a { a : int32, b : int32 }
    enum enum_a { A, B, C }
    typedef astruct struct { a : int32, b : int32 }

    fn init() {}
}

var v : struct BaseClass.struct_a
```

## 31.9 A Class in Several Files: `partial class`

A large class can be written in pieces, in several files of the same program or module.
Each piece is declared `partial class` with the class's name; together they are one class.
The methods of every piece use `self`, the attributes and the `private` members of the
others, as if they were written in one place.

```koloq no-check
// shapes/core.kq
module shapes

partial class Shape {
    var name : string = ""

    fn init(name : string) var {
        self.name = name
    }
}

// shapes/more.kq
module shapes

/# A named shape; its area is 0 until a subclass gives one. #/
export partial class Shape {
    virtual fn area() -> int32 {
        return 0
    }

    fn label() -> string {
        return self.name + " {self.area()}"
    }
}
```

The rules:
- **One piece carries the header**: `export` and `extends` are written on one piece
  only; the others write `partial class Name`. A generic class repeats its type parameters
  on every piece, by the same names: `partial class Box<T>`.
- **An actor class says so on every piece**: `partial actor class Name`. A class and an
  actor class are different things, so a `partial class` piece never joins a
  `partial actor class` one.
- **Every piece is `partial`**: a class written without it has no other piece.
- **The order is fixed**: the members are taken from the files in name order, then from
  the top of each file. The class is compiled exactly as if it were written in one piece
  in that order.
- A generic class that a module **exports** stays in one piece: its library carries it as
  it is written.

`partial` is a keyword only in front of `class` (or `actor class`): elsewhere it is an
ordinary name.

## 31.10 Attributes Left Out of a Copy: `transient`

An attribute declared `transient` is not copied. `clone`, a message to an actor and
`deserialize` leave it out of the copy, then give it again by its initializer. Use it for
what only makes sense in the object that made it: a cache, a handle into a native table,
something built from the other attributes.

```koloq
import io

class Greeter {
    val name : string
    transient val greeting : string = "hello, " + self.name

    fn init(name : string) {
        self.name = name
    }
}

fn main() {
    var g : Greeter = Greeter("Ada")
    var copy : Greeter = clone g
    io.println(copy.greeting)        // hello, Ada: given again on the copy
}
```

The initializer of a `transient` attribute runs **after** the constructor's body, so it
can read every other attribute. For the same reason the constructor neither assigns nor
reads it (`KQC-E327`). A `static` attribute is never `transient`.

## 31.11 Objects Never Copied: `exclusive class`

Some objects stand for something the process holds once: an open file, a socket, a child
process. Two copies of one would close it twice, or write to it from two places. Such a
class is declared `exclusive`: its objects are never copied.

```koloq
import io

exclusive class Handle {
    val fd : int32

    fn init(fd : int32) {
        self.fd = fd
    }
}

actor class Keeper {
    fn keep(h : Handle) {
        io.println("the keeper holds {h.fd}")
    }
}

fn main() {
    var h : Handle = Handle(7)
    var keeper = spawn<Keeper>()
    keeper.keep(mov h)              // given, never copied
}
```

What changes for an exclusive class:
- **`clone` is refused**: by the compiler when it sees the class (`KQC-E328`), by
  `CloneException` when it does not (an object seen through an interface, a base class,
  `lang.reflect.Any`, a captured value). The message names the class, then why it is
  exclusive: `` `Shelf` is an exclusive class: it is not cloned (it holds `Handle` in
  `Shelf.h`) ``.
- **`mov` gives the object and empties the original**: its fields are set to zero, so a
  reference kept elsewhere reads a closed object, never a shared one. A local copy taken
  before the `mov` is given with it, and reading it afterwards is refused (`KQC-E250`).
  A copy stored in a field, an element or a global would still name the object: the
  `mov` is then refused (`KQC-E329`) -- give that place another value first. The
  compiler follows the text, not the path a run takes: a copy stored in one branch of
  an `if`, or made in a loop, counts.
- **`serialize` refuses it**, when the program runs.
- It does not cross an **actor interface** (`KQC-E324`), whose messages may leave the
  process.

A class that extends an exclusive class is exclusive, and so is a class with an
attribute that holds one (directly, in an array, a map, a struct, a tuple), unless that
attribute is `transient`. A generic class is exclusive for the type arguments that make
it so: `Box<Handle>`, not `Box<int32>`. An actor class, a struct and an interface are
never declared `exclusive`.

```koloq
import io

exclusive class Lock {
    val fd : int32

    fn init(fd : int32) {
        self.fd = fd
    }
}

interface Labeled {
    fn label() -> string
}

class Shelf implements Labeled {
    val h : Lock                   // the shelf is exclusive too

    fn init(h : Lock) {
        self.h = h
    }

    fn label() -> string {
        return "shelf {self.h.fd}"
    }
}

fn main() {
    var seen : Labeled = Shelf(Lock(3))
    try {
        var copy : Labeled = clone seen
        io.println(copy.label())
    } catch (e : CloneException) {
        io.println(e.message)
    }
}
```

**Who holds an exclusive object.** `mov` gives an object, and everything exclusive it
reaches, to the receiver: an exclusive object reached from two owners leaves with the first
`mov`, and the other owner is left with an emptied object. A class holds the exclusive
object of another only when it owns it: a `net.tls.TlsSocket` keeps no `TlsContext`, and
the server that accepted it stays the context's only owner.

In the standard library, the classes that hold a native resource are exclusive: a file
(`io.file.File`), a socket, a TLS session or context, a child process and its pipes, a
hasher, a decompressor, a file lock, a watcher, a loaded module or native library. A
`regex.Regex` and an `net.http.Client` are not: what they hold natively is `transient`,
made again for each copy.

`exclusive` is a keyword only in front of `class` (or `partial class`), and `transient`
only in front of `var` or `val` in a class body: elsewhere they are ordinary names. The
rules are in the specification, 8.14, 8.15, 10.2 and 10.3.

## 31.12 No Object: `nil`, and Comparing Objects

A variable of a class or an interface type holds a reference to an object, or `nil`, the
reference to none: it is what a variable never assigned holds, and it is written, returned
and given like any reference. `a == nil` and `a != nil` test it; `a?.m` and `a ?? b` read through one that may be `nil` ([20.4](20-logical-comparison-operators.md#204--and--references-that-may-be-nil)); `cast` and `clone` of `nil`
give `nil`, and `is` and `isfrom` are `false` for it. A method called through `nil` raises
`NullPointerException`.

```koloq
class Node {
    var label : string

    fn init(label : string) {
        self.label = label
    }
}

fn find(name : string) -> Node {
    if name == "root" {
        return Node("root")
    }
    return nil
}

var n : Node = find("leaf")
io.println("{n == nil}")                    // true
var m : Node = clone n
io.println("{m == nil} {n isfrom Node}")    // true false
```

Two objects are compared by an `operator ==` their class declares (chapter 34), never by
identity: without one, `a == b` is refused (`KQC-E210`), for a class as for an interface, so
that the same object never passes for equal content. Two actor references, which carry no
content, compare by the actor they name ([39.9](39-actor-classes.md#399-actor-references-nil-and-)).

See [Access Modifiers](32-access-modifiers.md) for visibility, and
[Inheritance](33-inheritance.md) for `extends`, `super`, virtual/override, and multiple
inheritance; [Interfaces](138-interfaces.md) for `implements`; and
[37.12](37-exceptions.md#3712-closing-a-resource-with-using) for a class that holds
`Closeable`, closed by `using`.
