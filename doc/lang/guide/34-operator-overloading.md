# 34. Operator Overloading

A class can define how operators behave on its instances by declaring `operator` methods.
This lets user types participate in arithmetic, comparison, and other operator
expressions.

## 34.1 Declaring an Operator

An operator method uses the `operator` keyword followed by the operator symbol, a
parameter for the right-hand operand, and a return type.

```koloq
class A {
    fn init() { return }

    operator + (other: A) -> A {
        return A()
    }

    operator * (other: int8) -> A {
        return A()
    }
}
```

## 34.2 Using Overloaded Operators

Once defined, the operators are used with normal infix syntax, and they compose according
to standard precedence.

```koloq
var a1 : A = A()
var a2 : A = A()
var a3 : A = a1 + a2
var a4 : A = a1 * 2
var a5 : A = ( ( a1 * 2 ) + a2 ) * 2
```

## 34.3 Heterogeneous Operands and Return Types

The right-hand operand and the result type can be any type, not just the class itself.
This supports operators that mix types or yield primitives.

```koloq
class B {
    fn init() { return }

    operator + (other: A) -> B {
        return B()
    }

    operator > (other: B) -> bool {
        return true
    }

    operator /: (other: int64) -> int64 {
        return 0
    }

    operator % (other: int64) -> int64 {
        return 0
    }
}

var b1 : B = B()
var b2 : B = b1 + a1        // B + A -> B
var b3 : bool = b1 > b2     // B > B -> bool
var b4 : int64 = b1 /: 2    // B /: int64 -> int64
var b5 : int64 = b1 % 2     // B % int64 -> int64
```

## 34.4 Overloadable Operators

Operators that can be overloaded are the arithmetic operators (`+`, `-`, `*`, `/`, `/:`,
`%`), the comparison operators (`==`, `!=`, `<`, `>`, `<=`, `>=`), the bitwise operators (`&`,
`|`, `^`, `<<`, `>>`), the unary `-` and `~`, the indexers `[]` and `[]=` (section 34.10),
and `string` (section 34.9); no other symbol
(`KQC-E109`). A binary one is declared as `operator <symbol> (other: T) -> R`, a unary one
without a parameter, and the unary minus lives beside the binary one:

```koloq
class Delta {
    val d : int32
    fn init(d : int32) {
        self.d = d
    }
    operator - () -> Delta {
        return Delta(-self.d)
    }
    operator - (other: Delta) -> Delta {
        return Delta(self.d - other.d)
    }
    operator << (n: int32) -> Delta {
        return Delta(self.d << n)
    }
}

var back : Delta = -Delta(4)            // back.d is -4
var gap : Delta = Delta(9) - Delta(2)   // gap.d is 7
var wide : Delta = Delta(3) << 2        // wide.d is 12
```

A compound assignment goes through the operator: `x <<= 1` is `x = x << 1`.

The right operand is checked as an argument of a function call is. A constant must fit
the type of the parameter: with `operator * (other: int8)`, `a * 100` is accepted and
`a * 300` is refused (`Invalid types for arithmetic operation`), since 300 does not fit
an `int8`. A variable goes to the parameter as it would to an argument: never to a
narrower type, and a change of sign that may lose the value takes a `cast` (see
[Conversions](08-conversions.md)).

A class may declare several operators of the same symbol, for different types of the
right operand. One is chosen as an overloaded function is: the operator whose parameter
has the operand's type exactly, else the only one that takes the operand. When several
take it and none exactly, the operation is refused as ambiguous.

```koloq
class Scale {
    var n : int32

    fn init(n : int32) var {
        self.n = n
    }

    operator * (k : int8) -> int32 {
        return self.n * cast<int32>(k)
    }

    operator * (k : int64) -> int64 {
        return cast<int64>(self.n) * k
    }
}

var s : Scale = Scale(2)
var small : int8 = 3
var r1 = s * small      // operator * (k : int8)
var r2 = s * 7          // a constant that fits an int8: operator * (k : int8)
var mid : int16 = 4
var r3 = s * mid        // only operator * (k : int64) takes an int16
```

With `operator * (k : int32)` and `operator * (k : int64)`, `s * mid` is ambiguous: both
take an `int16` and neither exactly (`Ambiguous operator call`,
[KQC-E261](appendix-i-error-codes.md#kqc-e261--ambiguous-call)).


An operator is inherited as a method is. When the class of the left operand declares no
operator that takes the right operand, the classes it extends are searched, in the order
they are written after `extends`:

```koloq
class Base {
    var v : int32 = 0

    fn init(v : int32) {
        self.v = v
    }

    operator * (k : int8) -> int32 {
        return self.v * cast<int32>(k)
    }

    operator == (o : Base) -> bool {
        return self.v == o.v
    }
}

class Derived extends Base {
    fn init(v : int32) {
        super<Base>.init(v)
    }
}

var d = Derived(3)
var p = d * 2             // Base's operator *: 6
```

`!=` need not be declared: without an `operator !=`, `a != b` is the negation of `a == b`.
A class may still declare its own `operator !=`, which is then the one called.

## 34.5 Operators in Generic Classes

A generic class may also declare operators:

```koloq
class Box<T> {
    fn init(t : T) { return }

    operator * (other: int8) -> int8 {
        return 0
    }
}
```

## 34.6 Operators in Modules

Operator methods of an exported class are available to importers, enabling expressions on
imported class instances:

```koloq no-check
var other_class3 : test_module.OtherClass = other_class + other_class2
```

## 34.7 Comparisons Derived from `<` and `==`

A class that declares `==` and not `!=` gets `!=` as its negation. A class that declares `<`
and not `>`, `<=` or `>=` gets them from it: `a > b` is `b < a`, `a <= b` is `not (b < a)`,
`a >= b` is `not (a < b)`. An operator the class declares is always used instead.

```koloq
class Version {
    val major : int32
    fn init(major : int32) {
        self.major = major
    }
    operator < (other : Version) -> bool {
        return self.major < other.major
    }
    operator == (other : Version) -> bool {
        return self.major == other.major
    }
}

var v1 : Version = Version(1)
var v2 : Version = Version(2)
io.println("{v1 != v2} {v2 > v1} {v1 <= v2} {v1 >= v2}")   // true true true false
```

The derivation supposes a **total order**: of two values, one is less, or they are
equivalent. A type with values that compare with nothing (as a float's NaN) declares its
four comparisons. The same holds for a library's class, and through an interface.

## 34.8 Operators on a Struct or an Enum

A struct or an enum declares operators in an extension on it; they are used as a class's
are, with the same derived comparisons:

```koloq
enum Level {
    LOW,
    MID,
    HIGH
}
extension<l : L is enum Level> {
    operator < (other : enum Level) -> bool {
        return cast<int32>(l) < cast<int32>(other)
    }
}

var lv : enum Level = Level.MID
io.println("{lv < Level.HIGH} {lv >= Level.LOW}")   // true true
```

Naming an interface after `implements`, the extension makes the type hold it for a
constraint ([section 138.11](138-interfaces.md#13811-a-struct-an-enum-or-a-base-type-holds-an-interface)).

## 34.9 The Text of an Object: `operator string`

A class gives its objects a text with `operator string () -> string`. A formatted string
and `cast<string>` use it; a format specifier then applies to that text:

```koloq
class Money {
    val cents : int64
    fn init(cents : int64) {
        self.cents = cents
    }
    operator string () -> string {
        return "{self.cents / 100}.{self.cents % 100:02} EUR"
    }
}

val price : Money = Money(1250)
io.println("total: {price}")          // total: 12.50 EUR
io.println("[{price:>12}]")           // [   12.50 EUR]
val text : string = cast<string>(price)
```

It is a method like another: inherited, and redefined with `virtual` and `override`, so
that an object shows the text of its own class through a reference of its base. It takes
no parameter and returns a `string` (`KQC-E356` otherwise). An object whose class declares
none has no text: `"{o}"` is refused (`KQC-E210`), and nothing calls the operator on its
own -- `"a" + o` stays refused.

A struct or an enum receives `operator string` from an extension, as it receives its other
operators (section 34.8); its text then replaces the display by default:

```koloq
enum Grade {
    PASS,
    FAIL
}
extension<g : G is enum Grade> {
    operator string () -> string {
        return g == Grade.PASS ? "passed" : "failed"
    }
}

io.println("{Grade.FAIL}")          // failed
```

A generic function asks for a text with `<T isfrom Printable>`: a class meets it when it
says `implements Printable`, a struct or an enum when its extension does
(`extension<g : G is enum Grade> implements Printable`), and the numbers, `string`, `char`
and `bool` always ([section 138.12](138-interfaces.md#13812-the-interfaces-of-the-kernel)).

## 34.10 Indexers: `operator []` and `operator []=`

A class reads its objects by an index with `operator []`, and writes them with
`operator []=`, a `var` method that takes the indices then the value. Either may take
several indices:

```koloq
class Grid {
    var cells : array<float64>
    val cols : int32
    fn init(rows : int32, cols : int32) {
        self.cols = cols
        self.cells = []
        self.cells.resize(rows * cols, 0.0)
    }
    operator [] (r : int32, c : int32) -> float64 {
        return self.cells[r * self.cols + c]
    }
    operator []= (r : int32, c : int32, v : float64) var {
        self.cells[r * self.cols + c] = v
    }
}

var grid : Grid = Grid(2, 3)
grid[1, 2] = 4.5
grid[1, 2] *= 2.0          // read by [], written by []=, the indices evaluated once
io.println("{grid[1, 2]}")  // 9.0
```

A method of the class reaches its own object the same way: `self[r, c]` reads it by
`operator []`, `self[r, c] = v` writes it by `operator []=`.

A compound assignment and `++` go through both operators. Writing an index of an object
whose class declares no `operator []=` is a compile-time error (`KQC-E231`); an array, a map
and a string take one index, never several.
