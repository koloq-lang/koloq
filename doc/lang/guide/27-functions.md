# 27. Functions

Functions are declared with the `fn` keyword. They may take parameters with optional
default values, return a value, be overloaded, and be generic (see [Generic
Functions](28-generic-functions.md)).

## 27.1 Declaring Functions

The general form is:

```
fn name(param1 : Type1, param2 : Type2) -> ReturnType { body }
```

The return type is optional; without `-> Type`, the function returns nothing.

```koloq
// No args, no return
fn simple() {}

// No args, with return
fn say_hello() -> string {
    return "Hello World!"
}

// Args, no return
fn print_sum(a: int16, b: int16) {}

// Args and return
fn add(a: int16, b: int16) -> int16 {
    return a + b
}
```

**Order of evaluation of the arguments.** The arguments of a call are evaluated **from
left to right**, then the call is made: in `sum(read(), bump())`, `read()` runs before
`bump()`. Named arguments are evaluated in the order they are written, not in the order
of the parameters. The same holds for a constructor, `spawn<T>(...)` and a message to an
actor. A struct passed by value is the one it was when its argument was evaluated, even
if an argument after it changes the variable.

A function takes at most 255 parameters; for a method, `self` counts as one
([KQC-E311](appendix-i-error-codes.md#kqc-e311--too-many-parameters)). The number of local
variables is not limited.

## 27.2 Default Parameter Values

Parameters can declare default values, used when an argument is omitted at the call site.
Defaults may be literals, constants, or constant expressions.

```koloq
var v1 : int64 = 0

fn myfunction(a: int8 = 0, b: int8 = 0) {}

fn myf(a1: string = "", a2: bool = true, a3: pointer<int64> = nil) {}

fn myf2(a1: tuple<int8, char> = (5, 'c'),
        a2: array<int8, 3> = [1,2,3],
        a3: pointer<int64> = &v1) {}
```

Defaults can reference constants and computed expressions:

```koloq
const PI : float32 = 3.14
fn area(a : float32 = PI * 2 * 2) {}
fn printName(name : string = "John " + "Doe") {}
```

### Named arguments

An argument can be given by the name of its parameter: `name=value`. It goes to that
parameter whatever its place in the call, and a parameter left out takes its default
value, so a call can skip the parameters before the one it sets.

```koloq
fn options(a : int8, prefix : string = "Hello", suffix : string = "World") -> string {
    return prefix + " " + suffix
}

options(5, suffix="Test")                  // "Hello Test"
options(5, suffix="Bye", prefix="Good")    // "Good Bye"
options(a=7, suffix="Z")                   // "Hello Z"
```

Named arguments work the same for methods and constructors (`Box(h=10)`). The positional
arguments come first; after a named argument, every argument is named. A call is refused
when it names a parameter the function does not have, gives a parameter twice (by
position and by name, or by name twice), places a positional argument after a named one,
or leaves out a parameter that has no default value.

## 27.3 Parameters of Any Type

Parameters can be primitives, composite types, user types, function types, and iterators.

```koloq
struct Person { name : string, age : int8 }
enum Color { RED, GREEN, BLUE }

fn getPerson(name : string, age : int8) -> struct Person {
    var person : struct Person = { name : name, age : age }
    return person
}

fn printInColor(text : string, color : enum Color = Color.RED) {}

fn higher_order(a1 : fn(int8, int8), a2 : iterator<int8>) {}
```

A parameter of type `array<T>`, without a size, takes a dynamic array: a fixed-size
array is refused for it (`KQC-E268`), with or without `var`. See
[Arrays](09-arrays.md), §9.1.

## 27.4 Return Types

A function may return any type, including composite and user types. Results can be
indexed, sliced, or accessed inline at the call site.

```koloq
fn funcTuple() -> tuple<int8, string> { return (1, "Hello") }
var vTuple1 = funcTuple()[1]

fn funcArray() -> array<int8> { return [1, 2, 3, 4, 5] }
var vArray5 = funcArray()[4]

struct myStruct { age : int8 }
fn funcStruct() -> struct myStruct { return { age : 30 } }
var vStructField = funcStruct().age

fn funcString() -> string { return "Hello" }
var vString : string = funcString()[2:5]
```

A function with a return type returns a value on every path: each way through its body
ends in a `return` or a `throw` (`KQC-E242`, *A return statement is missing*). An `if`
ends only with an `else` where both branches end, a `match` only when it is complete -- a
default case (`_`), or every member of its enum or variant ([25.9](25-match.md#259-a-complete-match)) --
where every branch ends, a `while true` only without a `break` of its own, a `try` when its
block and every `catch` end:

```koloq no-check
fn sign(x : int32) -> int32 {
    if x > 0 {
        return 1
    }                       // error: x <= 0 reaches the end
}

fn sign2(x : int32) -> int32 {
    if x > 0 {
        return 1
    }
    return 0                // OK
}
```

## 27.5 Function Overloading

Multiple functions may share a name if their parameter lists differ (by count or types).
The compiler resolves the call by matching arguments.

```koloq
fn round(value: float32) -> int32 { return cast<int32>(value) }
fn round(value: float64) -> int64 { return cast<int64>(value) }

fn baz(x: int8) {}
fn baz(x: int8, y: int8) {}

fn qux(x: int8, y: int8) {}
fn qux(x: float32, y: float32) {}
```

## 27.6 Function Types and Values

Functions are first-class values. A function type is written `fn(ParamTypes) -> Return`.

```koloq
fn simple() -> int8 { return 1 }

var f : fn() -> int8 = simple    // bind a function to a variable
var g : int8 = f()                // call through the variable

var h : fn(int8) -> int8          // uninitialized function variable
```

A function type can be a struct field:

```koloq
struct Point {
    x : int32,
    y : int32,
    callback : fn(int32, int32) -> int32
}

fn add(x : int32, y : int32) -> int32 { return x + y }

fn touch_point() {
    var p : struct Point = { x : 1, y : 2, callback : add }
    _ = p.callback(p.x, p.y)
}
```

Overloaded functions can be bound by selecting the matching signature:

```koloq no-check
fn do() {}
fn do(a : int8) -> int8 { return a }
fn do(a : float32, b : string) -> string { return b }

var callInt : fn(int8) -> int8 = do
var callString : fn(float32, string) -> string = do
```

## 27.7 Native and External Functions

A function declaration may be backed by a native VM function or an external symbol via
annotations, in which case it has no body. See [Annotations](46-annotations.md).

```koloq no-check
#native(function="sin", id=0x0003)
fn sin(x: float64) -> float64

#extern(function="abs", key="__koloq_math_abs")
fn abs(a: float64) -> float64
```

## 27.8 Local Functions

A function may declare another in its body, where a statement is written. A local function
calls itself by its name, and reads, as a lambda does, the variables of the function around
it: a copy of each, taken where it is declared, which it does not assign (`KQC-E365`).

```koloq
fn factorials() -> string {
    val base : int64 = 1
    fn fact(n : int64) -> int64 {
        if n <= 1 {
            return base
        }
        return n * fact(n - 1)
    }
    val f = fact                     // a local function is a value
    return "{fact(10)} {f(5)}"
}

factorials() // "3628800 120"
```

A local function has no type parameter (`KQC-E366`) and no overload; two local functions do
not call each other -- the second is not declared when the first is written. A function of
the module does that.

