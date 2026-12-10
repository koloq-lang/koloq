# 18. Generics

Generics let you write code parameterized over types. Koloq supports generic
**functions**, **structs**, **classes**, **interfaces** and **typedefs**. Type parameters
are written in angle brackets, e.g. `<T>` or `<T, U>`, and may be constrained by a type, a
family or an interface (18.3.1, 18.7). This chapter covers functions, structs and classes;
a generic interface and the constraints by an interface are summed up in 18.7 and
described in [Interfaces](138-interfaces.md); a generic `typedef` or `typealias` is in
[section 17.4 bis](17-typedef-typealias.md#174-bis-generic-typedefs-and-aliases).

## 18.1 Generic Functions

A generic function declares type parameters after its name and uses them in its
parameters and return type.

```koloq
fn add<T>(a : T, b : T) -> T {
    return a + b
}

var x = add<int16>(1, 2)
var y = add<string>("hello", "world")
```

Multiple type parameters:

```koloq
fn func2<T, U>(a : T, b : U) -> T {
    return a
}

var z = func2<int16, int16>(1, 2)
var w = func2<int16, string>(1, "hello")
```

Generic and non-generic overloads can coexist:

```koloq
fn func3(a : int16, b : float32) -> int16 { return a }
fn func3<T>(a : T, b : T) -> T {
    var value : T = a + b
    return value
}

var var1 = func3<int64>(1, 2)
```

## 18.2 Generic Structs

```koloq
struct GenericStruct<T> {
    value : T,
    other : float64
}
```

A generic struct can use its type parameter in nested types:

```koloq
struct GenPerson<T> {
    name : string,
    age : int8,
    field : T
}

fn make_john() {
    var john : struct GenPerson<string> = { name: "John", age: 20, field: "Yes" }
}
```

## 18.3 Generic Classes

A class can declare type parameters, and they may appear in the constructor, methods, and
nested types.

```koloq
class A<T> {
    fn init(t : T) {
        return
    }

    fn foo() -> bool {
        return false
    }

    operator * (other: int8) -> int8 {
        return 0
    }
}

fn make_as() {
    var a_int32 : A<int32> = A<int32>(32)
    var a_str : A<string> = A<string>("test")
}
```

Where an object of a generic class is made without its types, they are inferred: from the
type of the place it goes to, else from the constructor's arguments, a number written
being an `int32` and a float a `float64`, as for a variable declared without its type.

```koloq
class Box<T> {
    var value : T
    fn init(value : T) {
        self.value = value
    }
}

val b = Box(3)                    // a Box<int32>
val w : Box<int64> = Box(3)       // a Box<int64>: the place says so
val ok = b is Box<int32>          // true
```

A type parameter that no argument gives -- `Stack()` for a class whose constructor takes
nothing -- or that two arguments give two different types is refused
([KQC-E260](appendix-i-error-codes.md)): write the types, `Stack<int32>()`. A generic
function binds a number written the same way: `one(3)` binds an `int32`.

A generic class may declare a nested type that uses the parameter:

```koloq
class GenericClass<T> {
    var value : T

    struct struct_a {
        a : T,
        b : T
    }

    fn init() {
        value = 0
    }
}
```

## 18.3.1 Constraints on Type Parameters

A type parameter may require its type to be of a type or of a family (§6): `T is int32`,
`T is int`, `T is numeric`. The constraint is checked wherever the generic is given its
types — a function called, a struct or a class named with them:

```koloq
fn twice<T is int>(v : T) -> T {
    return v + v
}

struct Box<T is numeric> {
    value : T
}

class Counter<T is int> {
    var count : T
    fn init(start : T) var {
        self.count = start
    }
}

fn use_constraints() {
    var n : int16 = twice<int16>(21)          // OK: int16 is an int
    var c : Counter<int8> = Counter<int8>(3)  // OK
}
```

```koloq no-check
var s : Counter<string> = Counter<string>("s")    // error: 'string' does not satisfy the constraint of 'T'
```

A function given a type outside the constraint is not a candidate for the call
(`KQC-E260`, *Type string does not satisfy constraint int*); a struct or a class is
refused with `KQC-E306`, where its instance is named.

A parameter may also be constrained by an interface its type holds, `<T isfrom
Ordered<T>>`, and by several, its name written again (`<T isfrom A, T isfrom B>`): see
[section 138.10](138-interfaces.md#13810-constraining-a-type-parameter-by-an-interface).
`<T is not exclusive>` asks a type whose values may be copied: see
[section 28.6](28-generic-functions.md#286-a-type-parameter-that-is-not-exclusive).

## 18.4 Generic Inheritance

Generics interact with inheritance in several ways:

```koloq
class BaseClass {
    fn init() {}
}

// Generic class extending a normal class
class B<T> extends BaseClass {
    fn init(t : T) { super.init() }
    fn foo() -> bool { return true }
}

// Normal class extending a generic class with a concrete argument
class D extends A<int32> {
    fn init() { super.init(0) }
}

// Generic class extending a generic class
class E<T, U> extends A<U> {
    fn init(t : T, u : U) { super.init(u) }
}

var class_e : E<int32, string> = E<int32, string>(1, "test")
```

## 18.5 Generic Functions in Modules

Generic functions and classes can be exported and instantiated through their module's
qualified name:

```koloq no-check
// in module test_module
export fn GenericFunc<T>(param : T) -> T { return param + 1 }
export class GenericClass<T> { /* ... */ }

// in an importer
var my_var : int32 = test_module.GenericFunc<int32>(1)
var a_class : test_module.GenericClass<float64> = test_module.GenericClass<float64>()
```

## 18.6 Generics and Extensions

Extensions can be written generically and constrained with `is`/`isfrom`. This is how the
standard library adds methods to all arrays, maps, etc. See [Extensions](36-extensions.md).

```koloq
extension<myself : S is struct GenPerson<T>> {
    fn f(t : T) -> T {
        return t
    }
}
```

The standard library gives every array its `len` this way (in `stdext`):

```koloq no-check
export extension<kq_array : A isfrom array<T>> {
    fn len() -> int32 {
        return stdext.__array_len<T>(kq_array)
    }
}
```

## 18.7 Generic Interfaces and Constraints

An interface takes type parameters as a class does, and a generic class may implement
the interface's instance for its own parameter. A function constrained by an interface,
`<T isfrom I>`, accepts every type that holds it, and its body uses only what `I`
declares:

```koloq
interface Source<T> {
    fn next_item() var -> T
}

class Repeat<T> implements Source<T> {
    val item : T
    fn init(item : T) {
        self.item = item
    }
    fn next_item() var -> T {
        return self.item
    }
}

fn largest<T isfrom Comparable<T>>(items : array<T>) -> T {
    var best : T = items[0]
    for var item in items {
        if item > best {
            best = item
        }
    }
    return best
}

var src : Source<string> = Repeat("ok")
io.println(src.next_item())                                       // ok
io.println("{largest([3, 9, 4])} {largest(["fig", "pear"])}")    // 9 pear
var names : array<string> = ["ada", "bob"]
io.println(cast<string>(names.contains("bob")))                   // true
```

Where each part is described:
- generic interfaces: [section 138.5](138-interfaces.md#1385-generic-interfaces);
- a type parameter constrained by an interface, several constraints, the body checked on
  the template: [section 138.10](138-interfaces.md#13810-constraining-a-type-parameter-by-an-interface);
- the four interfaces of the kernel, `Comparable`, `Equatable`, `Hashable` and
  `Printable`, and what they constrain in the standard library -- `contains`, `index_of`
  and `remove_value` take an `Equatable` element, `sort()` a `Comparable` one, the members
  of a `collections.Set` and the keys of an `OrderedMap` are `Hashable` and `Equatable`:
  [section 138.12](138-interfaces.md#13812-the-interfaces-of-the-kernel); a struct holds
  the last two by its fields ([section 15.9](15-structs.md#159-structs-as-keys));
- a generic `typedef` or `typealias`:
  [section 17.4 bis](17-typedef-typealias.md#174-bis-generic-typedefs-and-aliases).
