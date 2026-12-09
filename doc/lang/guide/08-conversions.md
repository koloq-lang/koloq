# 8. Conversions

Koloq is statically typed and requires explicit conversions between most types. The
`cast<T>(expr)` operator performs an explicit conversion to type `T`.

## 8.1 The `cast<T>` Operator

```koloq
enum Color {
    RED,
    GREEN
}

var color : enum Color = Color.GREEN
const ch2 : char = cast<char>(65)            // 'A'
const s4 : string = cast<string>(124)        // "124"
var color_int : int8 = cast<int8>(color)     // enum -> int: 1
```

`cast` can target primitives, user types, typedefs, and class types (for upcasting). An
actor reference can also be cast to the class of the actor it may be — a downcast
checked when the program runs, which throws `TypeCastException` for an actor of another
class (§88.1).

A `nil` reference cast to a reference type — a class, an interface, an actor class, an
actor interface — stays `nil`: only a reference that is not `nil` and not of the type
throws `TypeCastException`.

## 8.2 Numeric Conversions

Casting between numeric types performs the appropriate widening, narrowing, or
float/integer conversion. A narrowing conversion **saturates** to the bounds of the
target type: `cast<int8>(300)` is `127`, `cast<uint8>(-5)` is `0`, and so does a negative
value going to a wider unsigned type. A float converted to
an integer is rounded toward zero, then saturated; a NaN gives `0`.
A cast between a float and an integer always converts the value, whatever the
widths (`cast<float64>(u)` with `u : uint64 = 5` is `5.0`); the IEEE-754 bits
of a float are `math.float64_bits` / `math.float32_bits` (§51.5). Between a
signed and an unsigned integer of the same width, a cast keeps the bits (two's
complement): with `x : int8 = -1`, `cast<uint8>(x)` is `255`.

```koloq
fn round(value: float32) -> int32 {
    return cast<int32>(value)     // truncates toward zero
}
```

Two integers of different signs need no cast in an operation: it is computed in the
smallest signed type that holds both (§19.1, *Integers of different signs*) — except
with a `uint64`, which no signed type holds.

Assigning or passing a value of one sign to a type of the other takes a cast when the
type may not hold it: a signed value into an unsigned type (a negative value), an
unsigned value into a signed type that is not wider. A widening that always holds the
value needs none, and a constant whose value fits goes in as it is:

```koloq
var big : uint64 = 18446744073709551615
var m : int64 = cast<int64>(big)    // -1: the bits are kept
var u : uint32 = 5
var w : int64 = u                   // OK: int64 holds every uint32
var small : uint8 = 200             // OK: a constant that fits
```

Without the cast, these are refused (`Expression type does not match declared var type`):

```koloq no-check
var n : int64 = big                 // error: a cast is needed
var s : int32 = -1
var back : uint32 = s               // error: a cast is needed
```

Other mixed-type arithmetic generally requires an explicit cast to align operand types:

```koloq
const cb : int8 = 1
const cd : float32 = cast<float32>(cb) + 1     // 2.0
```

## 8.3 Type Inference and Literal Typing

When you omit the type annotation, the type is inferred from the initializer. A plain
integer literal is an `int32` when it fits one, else an `int64`; the declared type
guides typing when present. A variable inferred from a value computed has the type of that
value: `a + 1` of an `int8` is an `int8`, and an operation on small integers of different
signs has the type §19.1 gives. An array inferred from a list of them has `int32`
elements (§9.9).

```koloq
var arr2 = [ 1, 2, 3, 4, 5 ]       // inferred array<int32, ...>
const cj = cast<int8>(cb) + 5897   // int32
const cg = cb + 5                  // int32: a constant narrower than 32 bits
```

Dividing two integers stays an integer, whatever is inferred (§19):

```koloq
const ci = cb / 2     // int32 = 0
```

## 8.4 Casting With Typedefs

Casts respect `typedef` aliases. A value can be cast to a typedef name and back.

```koloq
typedef MyInt int8
typedef integer int8

var cast_pur : integer = cast<integer>(cast<MyInt>(12))
```

## 8.5 Casting in Inheritance Hierarchies

A subclass instance can be cast to one of its base classes (upcast), selecting the base's
view of overloaded members. See [Inheritance](33-inheritance.md).

```koloq
class C {
    fn init() { return }
    fn func_c() -> bool { return false }
}

class D extends C {
    fn init() { super<C>.init() }
    fn func_c() -> bool { return true }
}

var d = D()
var c_cast = cast<C>(d)
var c_bool = c_cast.func_c()    // false: C's view
```

## 8.6 String Conversions

`cast<string>(x)` converts numeric, char, and other supported values to their string
representation. Conversely, `cast<int8>(some_string)` reads the number the string
writes, and `cast<char>(some_string)` extracts the string's first character. An integer that is no code
point, cast to a `char`, raises `TypeCastException`. A string
that writes no number, or a number the type cannot hold (`cast<int8>("300")`), raises
`TypeCastException`; so does an empty string cast to a `char`.

```koloq
const s6 : string = "Hello " + cast<string>(1 + 2) + " World"  // "Hello 3 World"
const word : string = cast<string>("Hello"[0])                 // "H"
fn funcString() -> string { return "42" }
var vIntString : int8 = cast<int8>(funcString())               // 42
const first : char = cast<char>("Hello")                       // 'H'
```

## 8.7 Variants and `cast`

When extracting a concrete value from a `variant`, use `cast<T>` to read it as a specific
member type (after testing with `is` when needed):

```koloq
var my_variant : variant<int64, float32, bool> = 5
var other : variant<int64, float32, bool> = cast<int64>(my_variant) + 10
```

See [Variants](12-variants.md) for runtime type tests with `is`.
