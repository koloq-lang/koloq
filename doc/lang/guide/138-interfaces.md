# 138. Interfaces

An **interface** is a contract: the methods a class promises to give, written as
signatures. Code that needs only the contract takes a value of the interface's type, and
works with every class that holds it, whatever else that class is or extends. The rules are
in the specification, [chapter 15](../spec/15-interfaces.md).

Use an interface when several classes, unrelated by inheritance, must answer the same
calls: a file, a socket and a buffer that can all be read; shapes that all have an area.
Use a base class when the classes also share fields and code.

## 138.1 Declaring an Interface

An interface holds methods only, each a signature without a body:

```koloq
interface Shape {
    fn area() -> float64
    fn name() -> string
}
```

Methods and operators only (138.9): no field, constant, constructor or nested type, no `static`, no visibility,
no `virtual` or `override`: its methods are public, and virtual by rule (`KQC-E318`
otherwise). An interface is never created: `Shape()` is `KQC-E322`.

## 138.2 Implementing an Interface

A class names the interfaces it holds after `implements`, after the classes it extends:

```koloq
class Square implements Shape {
    var side : float64
    fn init(side : float64) {
        self.side = side
    }
    fn area() -> float64 {
        return self.side * self.side
    }
    fn name() -> string {
        return "square"
    }
}

class Circle implements Shape {
    var radius : float64
    fn init(radius : float64) {
        self.radius = radius
    }
    fn area() -> float64 {
        return 3.0 * self.radius * self.radius
    }
    fn name() -> string {
        return "circle"
    }
}
```

The class gives each method of the interface, with the same name, parameter types and
result, public and not `static`; a method missing is `KQC-E319`, at the class. A method
the class inherits from a class it extends counts.

The method that holds an interface's method is **virtual by rule**: a class that extends
`Square` redefines `area` with `override`, as for any virtual method.

A method that holds an interface's method is `var` only when the interface's is: a call
through the interface checks what the interface declares, so a `var` method in place of one
that is not is `KQC-E341` ([35.7](35-mutating-methods.md)). An interface whose
implementations change their object declares its method `var`, as `io.stream.Reader.read`
does; a method that changes nothing may hold a `var` one.

## 138.3 A Value of an Interface Type

An interface is a type: of a variable, a parameter, a result, an element of an array. A
value of a class converts to each interface the class holds, and a call through the
interface runs the method of the object's class:

```koloq
fn describe(s : Shape) -> string {
    return s.name() + " " + cast<string>(s.area())
}

var shapes : array<Shape> = [Square(2.0), Circle(1.0)]
for var s in shapes {
    io.println(describe(s))                 // square 4.0, then circle 3.0
}
```

`isfrom` tests whether the object's class holds an interface, and `cast` goes back to
the class, checked when the program runs (a `TypeCastException` when the object is not
one):

```koloq
var first : Shape = shapes[0]
if first isfrom Shape {
    var sq : Square = cast<Square>(first)
    io.println(cast<string>(sq.side))       // 2.0
}
```

`first is Shape` is refused (`KQC-E321`): `is` asks whether the object's class *is*
`Shape`, which no object's class is.

## 138.4 Interfaces That Extend Interfaces

An interface may extend other interfaces; a class that holds it gives the methods of all
of them:

```koloq
interface Named {
    fn label() -> string
}

interface Solid extends Named {
    fn volume() -> float64
}
class Cube implements Solid {
    fn init() {
    }
    fn label() -> string {
        return "cube"
    }
    fn volume() -> float64 {
        return 8.0
    }
}

var n : Named = Cube()
io.println(n.label())                       // cube
```

An interface extends interfaces only (`KQC-E320`), and never itself (`KQC-E227`).

## 138.5 Generic Interfaces

An interface may take type parameters. Each instance is a type, and a class holds one
instance of a generic interface:

```koloq
interface Source<T> {
    fn next_item() var -> T
}
class Counter implements Source<int32> {
    var n : int32 = 0
    fn init() {
    }
    fn next_item() var -> int32 {
        self.n = self.n + 1
        return self.n
    }
}

var src : Source<int32> = Counter()
io.println(cast<string>(src.next_item()))  // 1
```

`implements Source<int32>, Source<string>` is refused (`KQC-E320`).

## 138.6 Extensions on an Interface

What is built on the contract, for every class that holds it, is an **extension on the
interface** (see [chapter 36](36-extensions.md)). It is written once; in its body the
receiver is a value of the interface, and only the interface's methods are known:

```koloq
extension<s : S isfrom Shape> {
    fn summary() -> string {
        return s.name() + ": " + cast<string>(s.area())
    }
}

io.println(Square(3.0).summary())           // square: 9.0
var c : Shape = Circle(2.0)
io.println(c.summary())                     // circle: 12.0
```

An extension on an interface is **not redefined** by a class: a class that holds `Shape`
and declares its own `summary()` with the same signature is refused (`KQC-E325`), since
the class's method would run through the class and the extension through the interface.
A method each class must give its own belongs in the interface.

When the class comes from a library that does not see the extension, it cannot be
refused there: a call through the class then runs the class's method, with the warning
`KQC-W004`, and a call through the interface runs the extension. Call through the
interface when the extension is meant.

`extension<s : S is Shape>` (with `is`) applies to a value typed `Shape` only, not to a
class that holds it.

## 138.7 Interfaces Across Libraries

A library exports its interfaces as it exports classes (`export interface Shape`). A
program implements a library's interface, calls a library's class through it, and
extends a library's class that holds one, whether the library is linked (`.kqs`) or
loaded (`.kqd`).

When a program's class names an interface that a library's class already gives the
methods of, and that method is not virtual, the program's class gets a **relay**: a
virtual method that calls the library's. The interface and the program's class call the
relay; a subclass redefines it with `override`. The library is not changed: its own code,
and a value typed by the library's class, still run the library's method.

## 138.8 Actor Interfaces

An `actor interface` is the contract of an actor class: its handlers, whose calls are
messages, and whose parameters and results must be able to leave the program. It is
described with the actor classes, in [section 39.8](39-actor-classes.md#398-actor-interfaces).

## 138.9 Operators in an Interface

An interface may declare operators, as signatures, beside its methods. A class that
implements it declares them (`KQC-E319` otherwise), and they are virtual, as its methods
are:

```koloq
interface Ordered<T> {
    operator < (other : T) -> bool
}
class Weight implements Ordered<Weight> {
    val grams : int32
    fn init(grams : int32) {
        self.grams = grams
    }
    operator < (other : Weight) -> bool {
        return self.grams < other.grams
    }
}

var light : Weight = Weight(300)
var heavy : Weight = Weight(900)
io.println("{light < heavy} {light > heavy} {heavy >= light}")   // true false true
```

`>`, `<=` and `>=` come from `<`, as `!=` comes from `==` ([section 34.7](34-operator-overloading.md#347-comparisons-derived-from--and-)).

## 138.10 Constraining a Type Parameter by an Interface

`<T isfrom I>` accepts every type that holds the interface `I`: a class that implements
it, the interface itself, and a struct, an enum or a base type that holds it by an
extension (138.11). The body uses what `I` declares:

```koloq
fn heaviest<T isfrom Ordered<T>>(items : array<T>) -> T {
    var best : T = items[0]
    for var item in items {
        if item > best {
            best = item
        }
    }
    return best
}

io.println(cast<string>(heaviest([Weight(5), Weight(40), Weight(12)]).grams))   // 40
```

A type that does not hold the interface is refused at the call (`KQC-E260`, *Type Plain
does not satisfy constraint isfrom Ordered<Plain>*); a generic class, where its instance
is named (`KQC-E306`).

**Several constraints** are written by repeating the name: `<T isfrom Hashed, T isfrom
Ordered<T>>`. The entries of one parameter follow each other (`KQC-E114` otherwise), and
combine with `is`: `<T is numeric, T isfrom Printable>`.

**The body is checked once, on the template**, when every type parameter is constrained by
interfaces: a value of `T` has what the constraints declare, and nothing more, whatever
the calls give. Here `+` is refused even if every class given declares it:

```koloq no-check
fn total<T isfrom Ordered<T>>(a : T, b : T) -> T {
    return a + b      // error[KQC-E210]: `T` is a type parameter: ... none of them declares `+`
}
```

**The family `actor interface`** accepts the actor interfaces only (not a class, not an
interface of objects): `fn watch<I is actor interface>(target : I)`. In the body, `target`
is sent the messages of the interface it is given as; `spawn<I>()` is refused (`KQC-E322`).

## 138.11 A Struct, an Enum or a Base Type Holds an Interface

A struct or an enum holds an interface by an extension that says it implements it, and
gives what the interface declares. It then meets a constraint, and the generic function
calls the extension directly:

```koloq
struct Size {
    w : int32,
    h : int32
}
extension<z : Z is struct Size> implements Ordered<struct Size> {
    operator < (other : struct Size) -> bool {
        return z.w * z.h < other.w * other.h
    }
}

var small : struct Size = { w: 2, h: 3 }
var large : struct Size = { w: 4, h: 4 }
io.println(cast<string>(heaviest([small, large]).w))   // 4
```

A base type needs no operator of its own: the language's are given
(`extension<s : S isfrom string> implements Ordered<S> {}`); a method of the interface is
still written. An extension on a family of numbers (`N isfrom int`) makes each integer type
hold the interface.

Such a type holds the interface **for a constraint only**: a value of it is not a value of
the interface. `var o : Ordered<struct Size> = small` is refused (`KQC-E240`), as is a
`struct Size` given for a parameter of type `Ordered<struct Size>` (`KQC-E260`); the message
says why.

## 138.12 The Interfaces of the Kernel

Six interfaces are always there, without an import: `Iterable<T>` (`fn iter() -> iterator<T>`,
what a `for` walks, [24.7](24-loops.md#247-walking-an-object-iterable)), `Closeable`
(`fn close() var`, what `using` closes,
[37.12](37-exceptions.md#3712-closing-a-resource-with-using)), and the four of ordering,
equality, hashing and text: `Comparable<T>` (`operator <`),
`Equatable<T>` (`operator ==`), `Hashable` (`fn hash() -> uint64`) and `Printable`
(`operator string`). The numbers, `string` and `char` hold the four, `bool` the last
three:

```koloq
fn smallest<T isfrom Comparable<T>>(items : array<T>) -> T {
    var best : T = items[0]
    for var item in items {
        if item < best {
            best = item
        }
    }
    return best
}

io.println("{smallest([4, 1, 3])} {smallest(["pear", "fig"])}")   // 1 fig
var price : int64 = 7
var count : int32 = 7
io.println(cast<string>(price.hash() == count.hash()))   // true: equal values, equal hashes
```

A class implements them as any interface; its `>`, `<=` and `>=` come from its `<`
([section 34.7](34-operator-overloading.md#347-comparisons-derived-from--and-)).
A function constrained by `Printable` writes its values with `"{x}"` or `cast<string>(x)`.
A class holds it by declaring it beside its `operator string`
([section 34.9](34-operator-overloading.md#349-the-text-of-an-object-operator-string)):

```koloq
class Label implements Printable {
    val text : string
    fn init(text : string) {
        self.text = text
    }
    operator string () -> string {
        return "[{self.text}]"
    }
}

fn shown<T isfrom Printable>(x : T) -> string {
    return "<{x}>"
}

io.println("{shown(Label("ok"))} {shown(3)} {shown(true)}")   // <[ok]> <3> <true>
```

An enum, a `struct`, a tuple or an array is written in a formatted string without it, but
does not hold it: `shown` refuses them (`KQC-E260`) until an extension gives the type an
`operator string` and says `implements Printable`. So does a class whose `operator string`
is not declared `Printable`.

A generic writes a value of its type parameter only when the parameter's constraints give it
a text: `isfrom Printable`, or `is` a family whose types have one (`<T is numeric>`). A free
`T` has none, whatever the calls give -- in a generic function as in a method of a generic
class -- and `"{x}"` is refused where the generic is written (`KQC-E210`), except in the
`then` block of `if T isfrom Printable` ([21.6](21-type-operators.md#216-a-type-tested-against-an-interface)):

```koloq no-check
fn tag<T>(x : T) -> string {
    return "<{x}>"        // KQC-E210: constrain it `<T isfrom root.Printable>`
}

class Box<T isfrom Printable> {
    var v : T
    fn init(v : T) {
        self.v = v
    }
    fn text() -> string {
        return "[{self.v}]"   // permitted: T is Printable
    }
}
```

`hash()` is for keys within a run of the program, and its value is not guaranteed to stay
the same from one version to the next; for a fingerprint that stays the same, use the
`hash` module (`hash.of_string`).

The standard library builds on them:
- [`sort`](57-sort.md) sorts in the order of `<` without a comparator (`sort.sorted`,
  `sort.min`), and an array sorts itself (`a.sort()`); the `_by` forms take a comparator;
- `contains`, `index_of` and `remove_value` of an array take an `Equatable` element and
  find it by `==`; `sort()` takes a `Comparable` one. A struct whose fields are all
  `Equatable` is one with no extension ([section 15.9](15-structs.md#159-structs-as-keys));
  an array of an enum or of another `struct` that does not declare the operator, or of a
  tuple or a variant, is refused at the call (`KQC-E260`), although `==` compares two of
  them: give it an extension that implements `Equatable` (138.11), or search with a loop,
  or sort with `sort_by`;
- `collections.Set`, `OrderedMap` and `func.Memoizer` key their members by `hash()` and
  `==`; a struct whose fields hold both is a member or a key with no extension (15.9);
- `datetime.Date`, `Time`, `DateTime`, `decimal.Decimal`, `time.Duration`,
  `semver.Version`, `uuid.Uuid` and `bigint.BigInt` implement `Comparable` and
  `Equatable`.

## 138.13 Implementing a Method Explicitly

Two interfaces may ask for one method name with two meanings -- or even two results, which
one method cannot give. A class then implements the method of one interface
**explicitly**: the interface's name, then the method's:

```koloq
interface Priced {
    fn total() -> int64
}

interface Weighed {
    fn total() -> float64
}

class Crate implements Priced, Weighed {
    fn init() {
    }
    fn total() -> int64 {
        return 12                           // the price, the class's own method
    }
    fn Weighed.total() -> float64 {
        return 2.5                          // the weight, through Weighed only
    }
}

var crate : Crate = Crate()
var weighed : Weighed = crate
io.println("{crate.total()} {weighed.total()}")   // 12 2.5
```

The explicit method is reached **through its interface only**: a variable of the
interface's type, or `cast`. `crate.total()` is the class's own method; a class whose only
`total` is explicit refuses `crate.total()` (`KQC-E330`). From inside the class, both
forms work. A class that extends one with an explicit method redefines it in the same
form, with `override`, and calls the parent's through `super`:

```koloq
interface Left {
    fn side() -> string
}

interface Right {
    fn side() -> string
}

class Door implements Left, Right {
    fn init() {
    }
    fn Left.side() -> string {
        return "left"
    }
    fn Right.side() -> string {
        return "right"
    }
    fn both() -> string {
        var l : Left = self
        return l.side() + " " + cast<Right>(self).side()
    }
}

class TallDoor extends Door {
    fn init() {
        super.init()
    }
    override fn Right.side() -> string {
        return "tall " + super.Right.side()
    }
}

io.println(Door().both())               // left right
var r : Right = TallDoor()
io.println(r.side())                    // tall right
```

The interface is written as a type: qualified (`fn shop.CartApi.total()`), or an instance
of a generic one (`fn Ordered<Weight>.rank(other : Weight) -> int32`). The method takes
no `private`, `protected`, `static` or `virtual`: it is public and virtual by rule. It must
be a method of an interface the class implements, with its parameters and result
(`KQC-E331` otherwise). When the class's own method and the explicit one share a body,
put it in a private method both call.

An actor class implements an actor interface explicitly the same way; each message sent
through the interface runs its explicit method. Inside the actor, the reference to reach
it through the interface is `self()`, not `self` -- `self` is the actor's object, and
`var me : Counter = self` is refused (`KQC-E332`). See
[section 39.8](39-actor-classes.md#398-actor-interfaces).
