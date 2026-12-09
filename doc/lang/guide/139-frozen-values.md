# 139. Frozen values

A **frozen value** is copied once into the frozen region of the process, and read-only from
then on. Every actor of the process reads it in place: no `mov`, no `clone`, no copy per
actor. It suits data built once and read everywhere -- a routing table, a catalog, a
configuration. The rules are in the specification, 10.6 and 11.5 rule 2 bis.

## 139.1 `freeze` and `frozen T`

`freeze e` copies the value of `e` into the frozen region and gives a value of type
`frozen T`:

```koloq
class Route {
    var target : string
    var weight : int64

    fn init(target : string, weight : int64) {
        self.target = target
        self.weight = weight
    }
}

fn build_routes() -> map<string, Route> {
    var m : map<string, Route> = {}
    m["/"] = Route("home", 1)
    m["/about"] = Route("about", 2)
    return m
}

val routes : frozen map<string, Route> = freeze build_routes()

io.println(routes["/about"].target)   // prints about
io.println("{routes.len()}")          // prints 2
```

`frozen T` is a type like any other: of a variable, a parameter, a field, a result, a
`typedef`. A function that only reads declares its parameter `frozen`:

```koloq
fn total_weight(table : frozen map<string, Route>) -> int64 {
    var sum : int64 = 0
    for var route in table.values() {
        sum = sum + route.weight
    }
    return sum
}

io.println("{total_weight(routes)}")  // prints 3
```

On a type whose values hold no reference -- a number, `bool`, `char`, a string, an enum, a
struct or a tuple of these -- `frozen T` is `T` itself: such a value is copied wherever it
goes, so it reads and passes as `T`.

The copy is made from a `clone`: a `transient` field (31.10) is given by its initializer.
`freeze` of a value already frozen gives it back as it is.

## 139.2 Read-only

Nothing changes a frozen value. Through a `frozen T`, a field or an element is not assigned,
a `var` method is not called, and the value is not given to a `var` parameter (`KQC-E345`).
What is read through it -- a field, an element, the variable of a loop over it, what a method
of it returns -- is frozen too:

```koloq no-check
var home = routes["/"]       // a frozen Route
home.weight = 10             // KQC-E345: a frozen value is read-only
```

A variable of type `frozen T` may be given another frozen value. A copy that may change is a
`clone`:

```koloq
var mine : map<string, Route> = clone routes
mine["/new"] = Route("new", 5)
io.println("{mine.len()} {routes.len()}")   // prints 3 2
```

A frozen value goes only where `frozen` is written (`KQC-E346`): give a `clone` to a function
that takes a `T`. And only `freeze` makes one: a value that may change does not go where a
`frozen T` is expected (`KQC-E240`).

## 139.3 Between actors

A frozen value crosses an actor boundary as itself: as an argument, as the result of a
handler, as an argument of `spawn`. Every actor reads the same value, in place:

```koloq
actor class Router extends Actor {
    var table : frozen map<string, Route>

    fn init(table : frozen map<string, Route>) {
        self.table = table
    }

    fn find(path : string) -> string {
        return self.table[path].target
    }
}

var router : Router = spawn<Router>(routes)
var found : string = await router.find("/about")
io.println(found)                     // prints about
```

Ten thousand actors holding the same frozen table hold one table, not ten thousand copies.

An actor may also read a module `val` of a `frozen T` itself, in place -- `routes` above, from
a method of `Router`, without the field. A module `var` of a `frozen T` it does not read: the
program may give it another value (`KQC-E298`).

## 139.4 What does not enter

- **An actor reference, a function value, a `future`, a pointer and an iterator** are no data
  to share: `freeze` of a type that holds one is refused (`KQC-E347`, naming the field), in a
  `transient` field too, since its initializer's value is frozen. Keep them beside the frozen
  data.
- **An object of an exclusive class** is refused, as by `clone` (`KQC-E328`).
- What the declared types do not show (a subclass that holds an actor) is refused when the
  program runs, with `FrozenException`.
- **The region has a size**: `kqvm --frozen-size` (64 MiB by default). A `freeze` past it raises
  `FrozenException`, whose message names the option.

## 139.5 Module `val`s

A module `val` of plain data -- numbers, strings, enums, and arrays, maps, tuples and structs
of those -- is frozen once the module gives it its value, without `freeze` written. Its type
stays as declared, and nothing changes for the program but this: every actor reads it in
place instead of a copy of it. A program file shows it (in `koloq-repl`, a `val` belongs to the
session, not to a module):

```koloq no-check
program sizes

import io

val sizes : map<string, int64> = {"small": 1, "large": 3}

actor class Sizer extends Actor {
    fn init() {
    }
    fn size_of(name : string) -> int64 {
        return sizes[name]
    }
}

fn main() {
    var sizer : Sizer = spawn<Sizer>()
    var size : int64 = await sizer.size_of("large")
    io.println("{size}")              // prints 3
}
```

## 139.6 Lifetime

A frozen value lives as long as something holds it: an actor, a module global, a message on
its way, another frozen value. The collector never moves it; once no one holds it, it is
released -- lazily, after every actor has run a full collection without reaching it -- and its
room in the region is taken by the next values frozen. Republishing a table (`freeze` of a new
version, the old one dropped) therefore does not fill the region.
The region belongs to the process; a frozen value is not written into a file or sent to
another process as itself (`serialize` writes its content, like any value). To an actor of
another node (chapter 141), it goes as its content, and that node freezes it again -- within its
region, and within the share of it that values from other nodes may hold
(`kqvm --frozen-remote-share`, 25 % by default). Without room there, the call raises
`FrozenException`, and nothing of it runs on that node.

Each `freeze` takes whole pages of the region, however small its value: freeze a table built
once rather than many small values. `koloq-prof report --heap` shows the region -- its pages, its
objects by type, and where each `freeze` ran (appendix L.2 ter).

## Summary

| Form | Meaning |
|---|---|
| `freeze e` | the value of `e`, copied once into the frozen region |
| `frozen T` | a frozen value of `T`: read-only, shared by the actors of the process |
| `clone f` | a `T` that may change, copied from the frozen `f` |
| `KQC-E345` | a write through a frozen value |
| `KQC-E346` | a frozen value where one that may change is expected |
| `KQC-E240` | a value that may change where a frozen one is expected |
| `KQC-E347` | `freeze` of a type that holds an actor, a function value, a future, a pointer or an iterator |
| `FrozenException` | the region is full, or the value holds what cannot enter |
