# 35. Mutating Methods

In keeping with **immutability by default**, a class method may **not** modify the
instance's state (`self`) unless it is explicitly marked as mutating with the `var`
suffix after its parameter list.

## 35.1 Non-Mutating Methods (Default)

A plain method can read instance state but cannot assign to attributes.

```koloq
class Counter {
    var count: int32 = 0

    fn init() { return }

    fn get() -> int32 {
        return self.count       // reading is OK
    }
}
```

Assigning an attribute -- `self.count = 0`, or `count = 0` -- in a plain method is a
compile-time error ("Cannot modify 'self' in non-var method"), and so is calling a
mutating method on `self`, as a statement or for its value ("Cannot call mutating
method 'next' from non-var method ..."). What the instance holds counts too:
`self.items.append(x)` and `self.cache.clear()` are refused as `self.cache[k] = v` is.
Static attributes are not part of the instance: a plain method may assign `Counter.made`.

```koloq no-check
class Journal {
    var lines : array<string>

    fn init() { self.lines = [] }

    fn write(line : string) {       // KQC-E264: declare it `fn write(line : string) var`
        self.lines.append(line)
    }
}
```

## 35.2 Mutating Methods with the `var` Suffix

A method that assigns to instance attributes must declare the `var` suffix.

```koloq
class Counter {
    var count: int32 = 0

    fn init() { return }

    fn increment() var {
        self.count = self.count + 1
    }
}
```

The `var` keyword appears after the parameter list (and before the body or return type).

## 35.3 Mutating Constructors

A constructor assigns the attributes of the object it is building: it needs no `var`
suffix, and may carry one, as here:

```koloq
class NamedCounter {
    val name: string
    var count: int32

    fn init(n: string) var {
        self.name = n
        self.count = 0
    }
}
```

## 35.4 Mutating Methods with Return Types

The `var` suffix can be combined with a return type. It appears before the `->`, as in
the standard library's declaration of the array method `pop`:

```koloq no-check
extension<kq_array : A isfrom array<T,0>> {
    fn pop() var -> T {
        var temp : T
        stdext.__array_pop<T>(kq_array, &temp)
        return temp
    }
}
```

## 35.5 Mutating Methods in Extensions

Extensions follow the same rule. Methods that mutate the receiver must be marked `var`.
This is how dynamic-array methods like `append`, `remove`, `insert`, and `clear` are
declared in the standard library:

```koloq no-check
extension<kq_array : A isfrom array<T,0>> {
    fn append(value: T) var {
        stdext.__array_append<T>(kq_array, &value)
    }

    fn clear() var {
        stdext.__array_clear<T>(kq_array)
    }
}
```

A `var` extension method may also **reassign** its receiver. The new value is carried
back to the caller and stored into the receiver when that receiver is a variable, a
field, or an element indexed by a literal or by a variable:

```koloq
extension<xs : A isfrom array<T,0>> {
    fn grow(other: array<T>) var {
        xs = xs + other
    }
}

struct bag {
    items : array<int32, 0>
}

fn demo() {
    var a : array<int32, 0> = [1, 2]
    var box : struct bag = { items: [] }
    var grid : array<array<int32, 0>, 0> = [[1], [2]]
    var i = 1
    a.grow([3, 4])            // a is now [1, 2, 3, 4]
    box.items.grow([5])       // written back to the field
    grid[i].grow([6])         // written back to the element
}
```

When the receiver is not such a place (the result of a call, or an element indexed by an
expression with side effects), only the changes made in place — through `append`,
`insert` and the like — are visible after the call.

## 35.6 Mutating Methods and Immutable Receivers

A mutating method changes the instance it is called on, so that instance must be a
place that may be changed: a variable declared `var`, or a parameter declared `var`.

```koloq
fn main() {
    var c : Counter = Counter()
    c.increment()               // OK
}

fn bump(var c : Counter) {      // `var`: the function changes the instance
    c.increment()
}
```

The same call on a `val` is refused:

```koloq no-check
val d : Counter = Counter()
d.increment()                   // error: Cannot call mutating method 'increment'
                                //        on immutable variable 'd'
```

A handler of an [actor](39-actor-classes.md) is not concerned. Calling it sends a
message: the actor changes its own state, and nothing the caller holds changes. An
actor reference kept in a `val`, received as a plain parameter or held by an attribute
is used freely. Only a handler of the actor ITSELF, called directly (`self.bump()`,
`bump()`), follows the rule of every method: a `var` one is called from a `var` one.

```koloq
actor class Ticker extends Actor {
    var total : int32 = 0

    fn increment(n : int32) var {
        total = total + n
    }
}

val ticker = spawn<Ticker>()
ticker.increment(5)             // OK: a message, not a change to `ticker`
```

## 35.7 Interfaces and Redefinitions Say `var` First

A call through an interface, or through a reference of a base class, reaches the method
of the object's class. The caller checks `var` against what the interface or the base
declares: a method that changes its object therefore implements or redefines only a method
declared `var` there. An interface whose implementations change their object -- a stream
that reads, a widget that renders -- declares its method `var`. The inverse is allowed: a
method that changes nothing implements a `var` one.

```koloq
import io

interface Source {
    fn take() var -> int32
}

class Constant implements Source {
    fn init() {
    }

    fn take() -> int32 {        // changes nothing: allowed for a `var` method
        return 7
    }
}

var s : Source = Constant()
io.println("{s.take()}")         // prints 7
```

The other way round is refused with `KQC-E341`:

```koloq no-check
interface Counter {
    fn next() -> int32
}

class Steps implements Counter {
    private var n : int32 = 0

    fn init() {
    }

    fn next() var -> int32 {    // error[KQC-E341]: 'Steps.next' is declared `var` and
        self.n += 1             // implements 'Counter.next', which is not
        return self.n
    }
}
```

The same holds for `override` of a virtual method that is not `var`. The methods of an
[actor](39-actor-classes.md) are messages and are not concerned.

## 35.8 Relationship to Argument Mutability

The same `var` keyword governs argument mutability for free functions (see [Argument
Mutability](30-argument-mutability.md)). For arguments it precedes the parameter name;
for methods it follows the parameter list to indicate `self` may be mutated.
