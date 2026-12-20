---
name: koloq-syntax
description: Koloq and the everyday standard library in one page - declarations and types, strings and formatting, arrays, maps, tuples, control flow and match, functions, generics and lambdas, structs, enums, classes and inheritance, exceptions, modules, and the common modules (io, io.file, fs, path, time, os, encoding.json). Every example compiles and runs on the toolchain 1.0.0-rc.1. Use when writing or reviewing Koloq code; check the guide chapter it names for anything not shown here.
---

# Koloq in one page

Every snippet below was compiled and run. For anything not shown, read the guide chapter
named in the heading (`<kqprefix>/doc/lang/guide/NN-*.html`) and the function's page in
`<kqprefix>/doc/stdlib/`; do not fill the gap by analogy with another language. Actors are in
`koloq-actors`, the mistakes to avoid in `koloq-pitfalls`.

## Files (02, 45)

```koloq
program main                  // an executable: one `fn main()`, or `fn main() -> int32` (the exit status)
import io
import myapp                  // the package's own library module
import encoding.json          // a submodule: always used by its full name, encoding.json.parse(...)

fn main() -> int32 {
    io.println("hi")
    return 0
}
```

```koloq
module myapp                  // a library: no `main`; only `export`ed names are visible outside

export const VERSION : string = "1.0"
export fn add(a : int32, b : int32) -> int32 { return a + b }
```

The package library is the module named like the package (`src/lib.kq`, `module myapp`).
Names from another module are always qualified: `myapp.add(1, 2)`, `struct myapp.Point`,
`myapp.Color.GREEN`. A shorter name is an import alias: `import encoding.json as js`, then
`js.parse(...)`.

## Declarations and types (04, 05, 08)

```koloq
var count : int32 = 0          // mutable
val name = "Ada"               // immutable, type inferred (string)
const LIMIT : int32 = 3        // compile-time constant: scalars only (arrays: use val)
var ratio : float64 = 0.5
var ok : bool = true and not false     // also && ||; negation is only `not`
var c : char = 'x'
count += 1
count++
var n : int32 = cast<int32>("42") + 1  // conversions are explicit: cast<T>(v)
var s : string = cast<string>(n)
```

Integers: `int8` to `int64`, `uint8` to `uint64` (they wrap in their width); floats
`float32`, `float64`. An integer literal is `int32` when it fits. Conditions are `bool`
only. The ternary: `var label = count > 100 ? "big" : "small"`.

## Strings (07, 22, stdlib stdext)

```koloq
var greeting = "Hello, {name}! {count + 1} {ratio:.2f} {255:x}"   // Hello, Ada! 3 0.50 ff
var json_text = "{{\"n\": {count}}}"                               // {"n": 2}: braces doubled
var raw = r"C:\temp\{name}"                                        // raw: no escapes, no interpolation
name.upper()  name.len()  name[0:2]  "  x ".trim()  "a,b,c".split(",")
name.starts_with("A")  name.contains("d")  name.replace("A", "E")  name.find("d")
```

Also `lower`, `ends_with`, `substring`, `pad_left`, `pad_right`, `repeat`, `char_at`,
`chars`, `count`, `is_empty`, `ltrim`, `rtrim`, `reverse`, `bytes`. Strings are immutable:
build a new one, or use `text.StringBuilder` in a loop. Format specifiers (`:d :x :08d
:.2f :>10s :,d`...): appendix D.

## Arrays, maps, tuples (09, 10, 11)

```koloq
var xs : array<int32> = [3, 1, 2]          // dynamic; array<int32, 3> is fixed-size
xs.append(4)
xs.len()  xs[0]  xs[xs.len() - 1]  xs[1:3]  xs.contains(2)  xs.index_of(2)

var words : array<string> = ["ccc", "a", "bb"]
words.sort()                                // the order of `<`: ["a", "bb", "ccc"]
words.sort_by(by_length)                    // another order: a comparator, see Functions

var ages : map<string, int32> = {"ada": 36, "alan": 41}
ages["grace"] = 85
ages["ada"]                                 // throws KeyNotFoundException if missing
ages.contains("bob")  ages.get_or("bob", 0)  ages.keys()  ages.values()
_ = ages.remove("ada")                      // returns whether it was there: use or discard it

var pair : tuple<string, int32> = ("x", 1)
pair[0]  pair[1]
```

Array methods: `append push pop insert remove remove_value extend clear truncate resize
first last slice join reverse filter for_each any all contains index_of is_empty sort`.
Lazy transformations (map, zip, take...) are in the `iter` module (chapter 56). Variants
(`variant<int32, string>`, chapter 12) take part in no operation until `cast<T>` reads them,
but `==` and `!=` between two variants of the same type.

## Control flow (23, 24, 25, 26)

```koloq
if count > 100 {
    io.println("big")
} else if count > 10 {
    io.println("medium")
} else {
    io.println("small")
}

for var i in 0..LIMIT {          // 0, 1, 2: the end is excluded
    if i == 1 { continue }
}
for var k in ages.keys() { }     // over an array
for val (k, v) in ages { }       // a map: its entries
var j : int32 = 0
while j < 3 { j += 1 }

match (j) {
    0: io.println("zero")
    1, 2: io.println("few")
    3..10: io.println("some")    // a range, end excluded
    _: io.println("many")
}
```

`match` works on integers, chars, strings and enums; a duplicate pattern is an error. It also
matches the members of a variant and the classes of an object, tuples and structs, takes guards
(`1..10 if strict:`) and gives a value (below; chapter 25).

## Functions, generics, lambdas (18, 27 to 30)

```koloq
fn add(a : int32, b : int32 = 10) -> int32 { return a + b }
add(1)          // 11
add(1, b=2)     // 3: named argument

fn first<T>(xs : array<T>) -> T { return xs[0] }
first<string>(words)

fn grow(var xs : array<int32>) {      // parameters are immutable unless `var`
    xs.append(99)                     // the caller's array changes
}

fn by_length(a : string, b : string) -> enum Ordering {
    if a.len() < b.len() { return Ordering.LESS }
    if a.len() > b.len() { return Ordering.GREATER }
    return Ordering.EQUAL
}

var k2 : int32 = 3
var times = | x : int32 | -> int32 { x * k2 }    // captures k2 by value
times(5)                                         // 15
```

A returned value must be used or discarded: `_ = f(x)`. A lambda of one expression gives its
value (`|| { 5 }` has no parameter, `| x : int32 | { x * 2 }` is a `fn(int32) -> int32`); a body
of statements returns with `return` and declares its result type (`-> int32`, guide 29).

## Structs and enums (15, 16)

```koloq
export struct Point {
    x : int32,
    y : int32
}
export enum Color { RED, GREEN, BLUE }

var p : struct myapp.Point = { x: 1, y: 2 }
var q = p                       // a copy: q.x = 10 leaves p.x at 1
var col : enum myapp.Color = myapp.Color.GREEN
cast<int32>(col)                // 1
```

Inside the declaring module: `struct Point`, `enum Color`, `Color.GREEN`.

## Classes (31 to 36)

```koloq
export class Shape {
    val name : string
    var moves : int32 = 0

    fn init(name : string) {            // every class has an init
        self.name = name
    }

    virtual fn area() -> float64 {      // `virtual`: overridable, dispatched on the object
        return 0.0
    }

    fn move() var {                     // changes self: the method is `var`
        moves += 1
    }
}

export class Circle extends Shape {
    var r : float64

    fn init(r : float64) {
        super.init("circle")            // a subclass calls its base's init
        self.r = r
    }

    override fn area() -> float64 {
        return 3.14159 * r * r
    }
}

var circle = myapp.Circle(2.0)          // no `new`
var sh : myapp.Shape = circle           // a class instance is a shared reference
sh.area()                               // 12.566...: Circle's, through `virtual`
```

Without `virtual`/`override`, a redefined method is chosen by the **static** type: through
a `Shape` reference it would run `Shape.area`. Overloaded `init`s, `static` members,
`private`/`protected`, operators (34) and extensions of existing types (36) are in the
guide. Multiple inheritance exists (`extends A, B`), with limits (guide 33.3).

## Interfaces (138)

```koloq
interface Named {
    fn label() -> string                // signatures only: no body, no field
}
```

```koloq
class Tag implements Named {            // `extends` first, then `implements`
    fn init() {
    }
    fn label() -> string {              // each method of the interface, public
        return "tag"
    }
}

extension<n : N isfrom Named> {         // for every class that holds `Named`
    fn shout() -> string {
        return n.label().upper()
    }
}

var named : Named = Tag()               // a value typed by the interface
named.shout()                           // "TAG"
named isfrom Named                      // true; `is Named` is an error (KQC-E321)
```

The method that holds an interface's method is virtual: a subclass redefines it with
`override`. A class never redefines an extension on its interface (`KQC-E325`).
`actor interface` is the contract of an actor class (39.8).

## Frozen values (139)

```koloq
fn load() -> map<string, int64> {
    return {"a": 1, "b": 2}
}

val table : frozen map<string, int64> = freeze load()   // copied once, read-only
var n : int64 = table["b"]                              // read in place: 2
var mine : map<string, int64> = clone table             // a copy that may change
mine["c"] = 3
```

A `frozen T` is never changed (`KQC-E345`), goes only where `frozen` is written
(`KQC-E346`), and crosses between actors as itself, without `mov` or `clone`. An actor or a
function value is never frozen (`KQC-E347`).

## Exceptions (37)

```koloq
export class ShapeException extends Exception {
    fn init(message : string) {
        super.init()
        self.message = message
    }
}

export fn check(s : Shape) -> bool {
    if s.area() == 0.0 {
        throw ShapeException("{s.name}: no area")
    }
    return true
}

try {
    _ = myapp.check(myapp.Shape("dot"))
} catch (e: myapp.ShapeException) {
    io.println("caught: {e.message}")
} finally {
    io.println("finally")
}
```

Standard exceptions are in `root` (implicit): `Exception`, `OutOfBoundException`,
`KeyNotFoundException`, `DivisionByZeroException`, `NullPointerException`,
`TypeCastException`, `MovedValueException`, `ActorException`. Modules add their own
(`io.IOException`, `encoding.json.JsonException`...). `try` also takes an `else` block
(no exception), `rethrow`, and `throw e from cause`.

## Sum types, `nil`, `try` as a value, `using` (12, 20, 25, 37)

```koloq
typedef Reply variant<struct Done { code : int32 }, struct Failed { why : string }>

fn summary(r : Reply) -> string {
    return match (r) {                  // a match as a value: one branch per case
        Reply.Done: "done {r.code}"     // in its branch, r is that case
        Reply.Failed: "failed: {r.why}"
    }
}

fn kind_of(v : variant<int32, string>) -> string {
    match (v) {
        int32: return "int {v + 1}"     // a member of the variant is a pattern
        string: return "text of {v.len()}"
    }
}

class Customer {
    val city : string
    fn init(city : string) {
        self.city = city
    }
}

fn city_of(c : Customer) -> string {
    return c?.city ?? "unknown"         // c may be nil: ?. reads it, ?? gives a default
}

fn port_of(text : string) -> int32 {
    return try cast<int32>(text) catch (e : TypeCastException) 8080
}

class Door implements Closeable {       // using closes it however the block is left
    val name : string
    fn init(name : string) {
        self.name = name
    }
    fn close() {
        io.println("closed {self.name}")
    }
}

fn walk() -> string {
    using (d = Door("front")) {
        return "through {d.name}"       // prints "closed front" on the way out
    }
}

summary(Reply.Done { code: 0 })         // "done 0"
kind_of(41)                             // "int 42"
city_of(nil)                            // "unknown"
port_of("nine")                         // 8080
walk()                                  // "through front"
```

A class that implements `Iterable<T>` (`fn iter() -> iterator<T>`) is walked by `for`
(24.7); `Comparable<T>`, `Equatable<T>`, `Hashable` and `Printable` are the interfaces of
`<`, `==`, `hash()` and `"{x}"` (138.12).

## Everyday modules

```koloq
import io
import io.file
import fs
import path
import os
import time
import encoding.json

val f : string = "notes.txt"                         // paths are strings
val d : string = "out/data"
io.println("text")                                   // io.print, io.eprintln, io.read_line()
io.file.write_file(f, "line 1\nline 2\n")
var text : string = io.file.read_file(f)
fs.exists(f)  fs.mkdir_all(d)  fs.list_dir(d)  fs.remove(f)  fs.cwd()
var dir : path.Path = path.Path.create(fs.cwd()).join("data")
dir.to_string()  dir.name()  dir.parent()
os.args()                    // [program path, arg1, ...]
os.get_env_or("HOME", "")
time.sleep(time.Duration.from_millis(10))

var doc = encoding.json.parse("{{\"name\": \"Ada\", \"age\": 36, \"tags\": [\"math\"]}}")
doc.get("name").as_string()  doc.get("age").as_int()  doc.has("x")  doc.get("tags").len()
var out = encoding.json.json_object()
out.set("ok", encoding.json.json_bool(true))
encoding.json.stringify(out)                         // {"ok":true}
```

The rest, by need (one chapter each, `doc/stdlib/guide/`): `cli` (arguments), `text`,
`regex`, `collections`, `iter`, `sort`, `datetime`, `net.http` (client and server),
`net.websocket`, `db`, `process`, `log`, `config`, `encoding.csv/toml/yaml/xml`, `crypto`, `crypto.jwt` (tokens), `net.oauth` (OAuth 2.1: an API that accepts tokens, a client that obtains them),
`hash`, `uuid`, `random`, `math`, `appdata` (where a program keeps its files), `display`
(HTML, Markdown and images in a notebook, plain text elsewhere), `lang.vm` (the program's own
heaps, collections, actors and mailboxes, for a health check), `metrics` (counters, gauges,
histograms in the Prometheus text format; `metrics.health`: `/livez`, `/readyz`), `test`.
