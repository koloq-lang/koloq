# Appendix E — Complete Examples

This appendix collects end-to-end examples that combine features from across the guide.
The `new` operator (briefly summarized at the end) is also illustrated here.

## E.1 Hello World

```koloq
program hello

import io

fn main() {
    io.println("Hello, Koloq!")
}
```

## E.2 Variables, Expressions, and Formatting

```koloq
program demo

import io

const PI : float32 = 3.14

fn main() {
    var radius : float32 = 5.0
    var area : float32 = PI * radius * radius

    io.println("radius = {radius:.1f}")
    io.println("area   = {area:.2f}")
}
```

## E.3 Structs and Functions

```koloq
program people

struct Person {
    name : string,
    age : int8
}

fn make(name : string, age : int8) -> struct Person {
    var p : struct Person = { name : name, age : age }
    return p
}

fn main() {
    var john = make("John", 30)
    var label : string = "{john.name} is {john.age}"
}
```

## E.4 Classes, Inheritance, and Virtual Methods

```koloq
program shapes

class Shape {
    fn init() {}
    virtual fn area() -> float64 { return 0.0 }
}

class Circle extends Shape {
    val radius : float64

    fn init(r : float64) var {
        super.init()
        self.radius = r
    }

    override fn area() -> float64 {
        return 3.14159 * self.radius * self.radius
    }
}

fn main() {
    var c : Circle = Circle(2.0)
    var a : float64 = c.area()
}
```

## E.5 Generics and Operator Overloading

```koloq
program vectors

class Vec2<T> {
    var x : T
    var y : T

    fn init(x : T, y : T) var {
        self.x = x
        self.y = y
    }

    operator + (other: Vec2<T>) -> Vec2<T> {
        return Vec2<T>(self.x + other.x, self.y + other.y)
    }
}

fn main() {
    var a : Vec2<int32> = Vec2<int32>(1, 2)
    var b : Vec2<int32> = Vec2<int32>(3, 4)
    var c : Vec2<int32> = a + b
}
```

## E.6 Control Flow, Match, and Loops

```koloq
program classify

fn bucket(n : int32) -> int32 {
    var r : int32 = 0
    match (n) {
        0:        r = 0
        1, 2, 3:  r = 1
        4..10:    r = 2
        _:        r = 3
    }
    return r
}

fn sum_to(var n : int32) -> int32 {
    var total : int32 = 0
    for var i in 0..n {
        total += i
    }
    return total
}

fn main() {
    var x = bucket(5)
    var s = sum_to(10)
}
```

## E.7 Iterators (Generators)

```koloq
program gen

fn numbers() -> iterator<int8> {
    var i : int8 = 0
    while (i < 5) {
        yield i
        i = i + 1
    }
    return
}

fn main() {
    var total : int32 = 0
    for var n in numbers() {
        total += n
    }
}
```

## E.8 Collections and Standard Extensions

```koloq
program collections

fn main() {
    var list : array<int32> = []
    list.append(10)
    list.append(20)
    var n = list.len()
    var has = list.contains(10)

    var m : map<string, int32> = { "a": 1, "b": 2 }
    var ks = m.keys()

    var s : string = "  Koloq  "
    var clean = s.trim().upper()
}
```

## E.9 Exceptions

```koloq
program errors

import io

class LowError extends Exception {
    fn init() { super.init() }
}

class AppError extends Exception {
    fn init() {
        super.init()
    }
}

fn risky(flag : bool) {
    if flag {
        throw LowError()
    }
}

fn logged(flag : bool) {
    try {
        risky(flag)
    } catch (e: LowError) {
        // wrap the low-level error, keeping it as the cause (exception chaining)
        throw AppError() from e
    }
}

fn main() {
    try {
        logged(true)
    } catch (e: AppError) {
        // handle app error; e.cause refers to the original LowError
        io.println("app failed, code={e.error_code}")
    } catch (e: Exception) {
        // handle anything else
    } finally {
        // cleanup
    }
}
```

## E.10 Pointers

```koloq
program ptrs

var x : int8 = 1

fn main() {
    var px : pointer<int8> = &x      // address of x
    var z = px                        // auto-deref: z == 1
    var py : pointer<int8> = @px      // copy of the pointer
    var is_nil : bool = @py == nil    // false
}
```

## E.11 The `new` Operator

`new` constructs a value of any type. It optionally takes constructor-style arguments; when
omitted, the value is default-constructed.

```koloq
program allocation

struct Person {
    name : string,
    age : int8
}

class MyClass {
    var name : string
    var age : int8
    fn init() var { name = ""; age = 0 }
    fn init(name : string, age : int8) var {
        self.name = name
        self.age = age
    }
}

fn main() {
    // primitives
    var my_string = new string("Hello")
    var my_int    = new int64(1)
    var my_float  = new float32        // default-constructed

    // composite types
    var my_array  = new array<int64, 5>([1, 2, 3, 4, 5])
    var my_tuple  = new tuple<int64, int64>((1, 2))
    var my_map    = new map<string, int64>({"one": 1})
    var my_variant = new variant<int64, string>("test")

    // pointers
    var v : int64 = 0
    var my_pointer = new pointer<int64>(&v)

    // struct and enum
    var person = new struct Person({ name: "John", age: 30 })

    // function value
    var my_func = new fn() -> int8

    // class
    var my_class  = new MyClass()
    var my_class2 = new MyClass("John", 30)
}
```

## E.12 A Small Module and Its Consumer

`mathx.kq` (module):

```koloq
module mathx

export const TWO_PI : float64 = 6.28318

export fn square(x : float64) -> float64 {
    return x * x
}

export struct Point {
    x : float64,
    y : float64
}
```

`app.kq` (program):

```koloq no-check
program app

import mathx
import io

fn main() {
    var s = mathx.square(3.0)
    var p : struct mathx.Point = { x: 1.0, y: 2.0 }
    io.println("square(3) = {s:.1f}")
}
```

Build:

```bash
kqc mathx/ --kqs mathx.kqs                 # writes output/mathx.kqs
kqc app.kq -l output --link mathx --kqx app.kqx
```

## E.13 Sum Types and `match`

A sum type names its cases; a `match` on it takes each case, as a statement or as a value, and reads the case's fields in its branch ([chapter 12](12-variants.md#127-sum-types-cases-written-in-line), [chapter 25](25-match.md)). A tuple is destructured into names.

```koloq
program shapes

import io

typedef Shape variant<struct Circle { r : float64 }, struct Rect { w : float64, h : float64 }, struct Empty { }>

fn area(s : Shape) -> float64 {
    match (s) {
        Shape.Circle: return 3.14159 * s.r * s.r
        Shape.Rect: return s.w * s.h
        Shape.Empty: return 0.0
    }
}

fn describe(s : Shape) -> string {
    val kind = match (s) {
        Shape.Circle: "circle"
        Shape.Rect: "rectangle"
        Shape.Empty: "nothing"
    }
    return "{kind} of area {area(s):.2f}"
}

fn main() {
    val shapes : array<Shape> = [Shape.Circle { r: 1.0 }, Shape.Rect { w: 2.0, h: 3.0 }, Shape.Empty { }]
    for var s in shapes {
        io.println(describe(s))
    }
    val (width, height) = (4, 5)
    io.println("{width} x {height}")
}
```

It prints:

```text
circle of area 3.14
rectangle of area 6.00
nothing of area 0.00
4 x 5
```

## E.14 References That May Be `nil`: `?.` and `??`

`?.` reads a member only when its receiver is not `nil`, and `??` gives a value in place of `nil`, on objects and on pointers ([20.4](20-logical-comparison-operators.md#204--and--references-that-may-be-nil)).

```koloq
program contacts

import io

class Address {
    var city : string
    fn init(city : string) {
        self.city = city
    }
}

class Contact {
    var name : string
    var address : Address
    fn init(name : string, address : Address) {
        self.name = name
        self.address = address
    }
}

fn city_of(c : Contact) -> string {
    return c?.address?.city ?? "unknown"
}

fn main() {
    val people : array<Contact> = [Contact("Ada", Address("Lyon")), Contact("Bob", nil)]
    for var p in people {
        io.println("{p.name}: {city_of(p)}")
    }
    val nobody : Contact = nil
    io.println(city_of(nobody))
    var n : int32 = 7
    var pn : pointer<int32> = &n
    var none : pointer<int32> = nil
    io.println("{pn ?? 0} {none ?? 0}")
}
```

It prints:

```text
Ada: Lyon
Bob: unknown
unknown
7 0
```

## E.15 `try` Used as a Value, and `using`

`try` gives a value, each `catch` clause the value for its exception ([37.11 bis](37-exceptions.md#3711-bis-try-used-as-a-value)); `using` closes a `Closeable` resource when its block is left ([37.12](37-exceptions.md#3712-closing-a-resource-with-using)).

```koloq
program settings

import io

class Session implements Closeable {
    val name : string
    fn init(name : string) {
        self.name = name
    }
    fn close() {
        io.println("closed {self.name}")
    }
}

fn port_of(settings : map<string, string>) -> int32 {
    return try cast<int32>(settings["port"])
        catch (e : KeyNotFoundException) 8080
        catch (e : TypeCastException) -1
}

fn main() {
    val good : map<string, string> = { "port": "9000" }
    val bad : map<string, string> = { "port": "x9" }
    val none : map<string, string> = { "host": "example.org" }
    io.println("{port_of(good)} {port_of(bad)} {port_of(none)}")
    using (s = Session("db")) {
        io.println("working with {s.name}")
    }
}
```

It prints:

```text
9000 -1 8080
working with db
closed db
```

## E.16 Lambdas and Local Functions

A lambda given to a parameter of a function type takes its parameter types from it; a lambda with statements declares `-> R` and gives its value by `return`; a local function is a value too ([chapter 29](29-lambdas.md), [29.9](29-lambdas.md#299-lambdas-with-statements)).

```koloq
program lambdas

import io

fn apply(values : array<int32>, f : fn(int32) -> int32) -> array<int32> {
    var out : array<int32> = []
    for var v in values {
        out.push(f(v))
    }
    return out
}

fn main() {
    val doubled = apply([1, 2, 3], | x | { x * 2 })
    val clamped = apply([-5, 4, 50], | x | -> int32 {
        if x < 0 {
            return 0
        }
        return x > 10 ? 10 : x
    })
    io.println("{doubled} {clamped}")
    fn square(n : int32) -> int32 {
        return n * n
    }
    io.println("{apply([3, 4], square)}")
}
```

It prints:

```text
[2, 4, 6] [0, 4, 10]
[9, 16]
```

## E.17 Walking an Object: `Iterable`, and a Map

A class that implements `Iterable<T>` is walked by `for`; a map is walked by its entries ([24.7](24-loops.md#247-walking-an-object-iterable)).

```koloq
program countdown

import io

class Countdown implements Iterable<int32> {
    val start : int32
    fn init(start : int32) {
        self.start = start
    }
    fn iter() -> iterator<int32> {
        var n : int32 = self.start
        while n > 0 {
            yield n
            n = n - 1
        }
    }
}

fn main() {
    var out : string = ""
    for var n in Countdown(3) {
        out = out + "{n} "
    }
    io.println(out + "go")
    val ages : map<string, int32> = { "ada": 36, "bob": 41 }
    for val (name, age) in ages {
        io.println("{name} is {age}")
    }
}
```

It prints:

```text
3 2 1 go
ada is 36
bob is 41
```

## E.18 Structs as Keys: `Equatable` and `Hashable`

A struct whose fields are all `Equatable` and `Hashable` is both, with no extension: `==` compares it field by field, and it is a member of a `collections.Set`, a key of an `OrderedMap`, an element `contains` and `index_of` find ([15.9](15-structs.md#159-structs-as-keys)).

```koloq
program places

import io
import collections

struct Place {
    x : int32,
    y : int32
}

fn main() {
    val a : struct Place = { x: 1, y: 2 }
    val b : struct Place = { x: 1, y: 2 }
    val c : struct Place = { x: 3, y: 4 }
    io.println("{a == b} {a == c}")
    var seen : collections.Set<struct Place> = collections.Set<struct Place>()
    for var p in [a, b, c] {
        _ = seen.add(p)
    }
    io.println("{seen.len()} places")
    var names : collections.OrderedMap<struct Place, string> = collections.OrderedMap<struct Place, string>()
    names.set(a, "home")
    io.println(names.get(b))
    val all : array<struct Place> = [a, c]
    io.println("{all.contains(b)} {all.index_of(c)}")
}
```

It prints:

```text
true false
2 places
home
true 1
```

## E.19 Generic Typedefs and Inferred Types

A typedef takes type parameters, and each instance is a type of its own ([17.4 bis](17-typedef-typealias.md#174-bis-generic-typedefs-and-aliases)); the types of a generic class are inferred from its constructor's arguments, or from the place the object goes into ([18.3](18-generics.md#183-generic-classes)).

```koloq
program results

import io

typedef Result<T> variant<struct Ok { value : T }, struct Err { message : string }>

class Box<T> {
    val value : T
    fn init(value : T) {
        self.value = value
    }
}

fn parse_age(text : string) -> Result<int32> {
    if text == "" {
        return Result.Err { message: "empty" }
    }
    return Result.Ok { value: cast<int32>(text) }
}

fn show(r : Result<int32>) -> string {
    match (r) {
        Result.Ok: return "age {r.value}"
        Result.Err: return "error: {r.message}"
    }
}

fn main() {
    io.println("{show(parse_age("42"))} / {show(parse_age(""))}")
    val b = Box(3)
    val w : Box<int64> = Box(3)
    io.println("{b.value} {w.value}")
}
```

It prints:

```text
age 42 / error: empty
3 3
```

---

## E.20 Standard Library Demonstrators

For complete, standalone, production-grade programs exercising every module across the standard library (I/O, Networking, Crypto, Encodings, Concurrency, Reflection, TUI, etc.), see the dedicated demonstrator catalog in [`doc/lang/demo/`](../demo/):
- **Catalog Overview**: [`doc/lang/demo/README.md`](../demo/README.md)

