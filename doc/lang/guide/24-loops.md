# 24. Loops

Koloq provides two loop constructs: `while` and `for ... in`.

## 24.1 `while`

A `while` loop repeats its body while its condition is true. As for `if`, the parentheses
around the condition are optional (`while value > 0 { … }`), and a single-statement body
needs no braces. (`for … in` and `match` keep their own forms: see below and
[chapter 25](25-match.md).)

```koloq
fn function_while(var value : int32) {
    while ( value > 0 ) {
        if ( value > 100 )
            break

        if ( value == 10 )
            continue

        value--
    }
}
```

`break` exits the loop; `continue` skips to the next iteration. See [Flow
Control](26-flow-control.md).

## 24.2 `for ... in`

The `for` loop iterates over a **range**, an **array**, a **string**, a **map** (its entries,
§24.7), an **iterator**, or an `Iterable` object (§24.7). The loop
variable may be an existing binding or declared inline with `var`.

### Over a range

Ranges use the `a..b` form (lower bound included, upper bound excluded), or `a..=b`, which
includes its upper bound: `1..=3` gives 1, 2 and 3, `1..3` gives 1 and 2. Bounds can be
literals, constants, or variables; they are evaluated once. A variable declared with `for
var` is an `int32`, or an `int64` or `uint64` when a bound is too wide for one.

```koloq
fn function_for_range(value : int32) -> int32 {
    const max1 : int8 = 10
    var max2 : int8
    var i : int32 = 0

    for i in 0..10 { i++ }
    for i in 0..max1 { i++ }
    for i in 0..max2 { i++ }

    return i
}
```

### Over an array

```koloq
fn function_for_array(value : int32) -> int32 {
    var i : int32 = 0
    var my_arr : array<int8> = [1,2,3,4,5]

    for i in [1,2,3,4,5] { i++ }
    for i in my_arr { i++ }

    return i
}
```

### Over an iterator

```koloq
fn function_for_iterator(value : int32) -> int32 {
    var i : int32 = 0
    var my_iter : iterator<int8>

    for i in my_iter { i++ }

    return i
}
```

See [Iterators](14-iterators.md) for producing iterators with `yield`.

An existing variable used as the loop variable must be of a type each value converts to
implicitly, and each value is converted: an `int64` or a `float64` can run over an
`array<int32>`, an `int8` cannot. Over a range it is an integer that takes both bounds.

A string gives its characters; a map gives its entries, `tuple<K, V>` (§24.7). During
a loop over an array, what is appended is not visited; if an element is removed, the loop
raises `OutOfBoundException` when it reaches the place that no longer exists.

## 24.3 Declaring the Loop Variable Inline

Prefix the loop variable with `var` to declare it within the loop scope.

```koloq
fn function_for_var(value : int32) {
    for var i in 0..10 {
        i++
    }
}
```

## 24.4 Loop Bodies

A loop body is normally a brace-delimited block. As with conditionals, a single-statement
body needs no braces, in `while` as in `for` (`while n > 0 n--`).

```koloq
var param = true
while (param) {
    break
}
```

## 24.5 Leaving an Outer Loop

A loop can be labelled -- a name and `:` just before `for` or `while`. `break name` leaves
that loop, from any depth inside it, and `continue name` goes on with its next pass.

```koloq
var found : string = ""
outer: for var i in 1..=5 {
    for var j in 1..=5 {
        if i * j == 12 {
            found = "{i} x {j}"
            break outer
        }
    }
}
// found is "3 x 4"
```

A name that no loop around the `break` has, or a loop labelled like a loop around it, is
refused (`KQC-E355`). In the body of a `match`, `name: for` reads as a branch: put a labelled
loop after the branch's colon (`1: outer: for …`) or in a block.

## 24.6 Destructuring Each Element

`for val` and `for var` take a target, as a declaration does ([§10.8](10-tuples.md)): each
element, a tuple or a struct, gives its parts to the names.

```koloq
struct Pet { name : string, age : int32 }

fn pets() -> string {
    var out : string = ""
    val pairs : array<tuple<string, int32>> = [("a", 1), ("b", 2)]
    for val (key, n) in pairs {
        out = out + "{key}={n} "
    }
    val all : array<struct Pet> = [{ name: "Rex", age: 3 }, { name: "Tom", age: 5 }]
    for var { name, age } in all {
        age = age + 1
        out = out + "{name}:{age} "
    }
    return out
}

pets() // "a=1 b=2 Rex:4 Tom:6 "
```

## 24.7 Walking an Object: `Iterable`

A class that holds `root.Iterable<T>` is walked by `for`: `iter()` is called once, before the
first pass, and the loop walks the iterator it gives -- a generator, here. A map is walked by
its entries ([§11.8](11-maps.md)).

```koloq
class Grid implements Iterable<tuple<int32, int32>> {
    val w : int32
    val h : int32
    fn init(w : int32, h : int32) {
        self.w = w
        self.h = h
    }
    fn iter() -> iterator<tuple<int32, int32>> {
        for var y in 0..self.h {
            for var x in 0..self.w {
                yield (x, y)
            }
        }
    }
}

fn cells() -> string {
    var out : string = ""
    for val (x, y) in Grid(2, 2) {
        out = out + "{x},{y} "
    }
    return out
}

cells() // "0,0 1,0 0,1 1,1 "
```

An array, a string, a range, a map and an iterator are walked without `Iterable`; a class that
does not declare it is refused, even with an `iter()`.

In the standard library, the containers of [`collections`](55-collections.md) but
`PriorityQueue` hold it, and so do `encoding.json.JsonValue`, `encoding.toml.TomlValue` and
`encoding.yaml.YamlValue`, which walk the elements of an array. `iter()` is not `var`: a class
whose walk consumes a source, as `io.lines.LineReader` does, gives its iterator by a method of
its own (`for var line in reader.lines()`).

