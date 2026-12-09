# 28. Generic Functions

Generic functions are parameterized over one or more type parameters. They are declared
by placing type parameters in angle brackets after the function name, and instantiated by
supplying concrete type arguments at the call site, or by the types of the arguments when
the call writes none (28.1).

## 28.1 A Single Type Parameter

```koloq
fn add<T>(a : T, b : T) -> T {
    return a + b
}

var x = add<int16>(1, 2)            // T = int16
var y = add<string>("hello", "world")  // T = string
```

A call that writes no types takes them from its arguments: a number written binds an
`int32`, a float a `float64`, as for a variable declared without its type
([section 18.3](18-generics.md#183-generic-classes) for a generic class).

```koloq
fn add<T>(a : T, b : T) -> T {
    return a + b
}

var n = add(1, 2)                 // T = int32
var s = add("hello", "world")     // T = string
```

## 28.2 Multiple Type Parameters

```koloq
fn func2<T, U>(a : T, b : U) -> T {
    return a
}

var z = func2<int16, int16>(1, 2)
var w = func2<int16, string>(1, "hello")
```

## 28.3 Using Type Parameters in the Body

A type parameter `T` can be used to type local variables inside the function body.

```koloq
fn func3<T>(a : T, b : T) -> T {
    var value : T = a + b
    return value
}
```

## 28.4 Generic and Non-Generic Overloads

A generic function can coexist with non-generic overloads of the same name. The compiler
selects the best match based on the arguments and explicit type arguments. A generic with
as many type parameters as a non-generic overload has parameters is refused, the second
declared (`KQC-E265`).

```koloq
fn func3(a : int16, b : float32) -> int16 {
    return a
}

fn func3<T>(a : T, b : T) -> T {
    var value : T = a + b
    return value
}

var var1 = func3<int64>(1, 2)       // selects the generic overload
```

## 28.5 Generic Functions Across Modules

A generic function exported from a module is instantiated through the module's qualified
name (two files, shown together):

```koloq no-check
// module test_module
export fn GenericFunc<T>(param : T) -> T {
    return param + 1
}

// importer
var my_var : int32 = test_module.GenericFunc<int32>(1)
```

## 28.6 A Type Parameter That Is Not Exclusive

An object of an exclusive class -- an open file, a socket -- is never copied
([Classes](31-classes.md), spec 8.15). A generic that copies its value, or writes it as
bytes, says so on its type parameter with `<T is not exclusive>`: a type that holds no
exclusive class, at any depth.

```koloq
import io

class Note {
    val text : string
    fn init(text : string) { self.text = text }
}

fn twice<T is not exclusive>(x : T) -> array<T> {
    return [clone x, clone x]
}

fn hashed<T isfrom root.Hashable, T is not exclusive>(x : T) -> uint64 {
    return x.hash()
}

val notes : array<Note> = twice<Note>(Note("call back"))
io.println("{notes.len()} notes")         // prints 2 notes
val h : uint64 = hashed<string>("a")
io.println("hashed: {h > 0}")            // prints hashed: true
```

A type that holds an exclusive class is refused at the call (`KQC-E260`), and a generic
class so constrained where the type is given (`KQC-E306`); the message says the way to the
exclusive class:

```koloq no-check
exclusive class Handle {
    val n : int32
    fn init(n : int32) { self.n = n }
}

class Holder {
    var h : Handle
    fn init(h : Handle) { self.h = h }
}

_ = twice<Holder>(Holder(Handle(1)))
// error[KQC-E260]: Type Holder does not satisfy constraint is not exclusive ('Holder' holds it in its field 'h': 'Handle' is exclusive)
```

The constraint is carried on: a generic that gives its own `T` to one that is not
exclusive declares it too, or is refused where it is declared (`KQC-E338`), before any
call makes an instance of it:

```koloq no-check
fn copies<T>(x : T) -> array<T> {
    return twice<T>(x)
    // error[KQC-E338]: 'T' of 'copies' is given to 'twice', whose type parameter is not exclusive: declare it so on 'copies' -- `<T is not exclusive>`
}
```

## 28.7 Relationship to Generic Types

Generic functions work hand-in-hand with generic structs, classes, and extensions. See
[Generics](18-generics.md) for the broader picture, and
[Extensions](36-extensions.md) for generic, constrained extension methods (used heavily
by the standard library).
