# 12. Variants

A variant is a tagged union: a value that may hold one of several listed types at a time.
The type is written `variant<T1, T2, ...>`.

## 12.1 Declaration

A variant is assigned a value of any of its member types.

```koloq
var var1 : variant<int16, float32, bool> = 1
var var2 : variant<int16, float32, bool> = 3.14
var var3 : variant<int16, float32, bool> = true
```

## 12.2 Runtime Type Tests with `is`

The currently held type is tested at runtime with `is`.

```koloq
var is_int16 : bool = var1 is int16 // true
var is_float32 : bool = var2 is float32 // true
var is_bool : bool = var3 is bool // true
```

## 12.3 Using Variants in Expressions

A variant takes part in no operation by itself: which type it holds is known when the
program runs. A cast reads the value it holds as one of its member types; the operation
is then made on that value. After `if v is T`, or in a `match` branch of `T`, a `val`, a
parameter or a local the block does not assign is read as a `T` without a cast
([§21.5](21-type-operators.md#215-narrowing-after-is), [§25.11](25-match.md#2511-matching-types)).

```koloq
var var4 : int16 = 13 * cast<int16>(var1)
var var5 : float32 = 3 * cast<float32>(var2)
var var6 : bool = not cast<bool>(var3)

var my_variant : variant<int64, float32, bool> = 5
var other : variant<int64, float32, bool> = cast<int64>(my_variant) + 10
```

A list, a tuple or braces given to a variant go into the one member that takes them;
when two members could take the literal, it is an error: give it the type of its member
first. A struct or a tuple may be a member, put in by value, tested with `is` and read
back with `cast`:

```koloq
import io

struct Point { x : int32, y : int32 }

fn show_members() {
    var va : variant<string, array<int32>> = [1, 2] // the array<int32> member
    var vs : variant<int32, struct Point> = { x: 1, y: 2 } // the struct member
    if vs is struct Point {
        io.println("{cast<struct Point>(vs).x}")
    }
}

show_members() // prints 1
```

Written without the cast, the operation is refused -- in a module as in a function:

```koloq no-check
var wrong : int16 = 13 * var1 // error: Invalid types for arithmetic operation
var same : bool = var1 == 1 // error: Invalid types for comparison operation
```

`cast<T>(v)` when `v` does not hold a `T` raises `TypeCastException`: test with `is`
first (§12.5).

Two variants of the same type compare with `==` and `!=`: they are equal when they hold
the same member type and the same value.

```koloq
var v1 : variant<int16, string> = cast<int16>(3)
var v2 : variant<int16, string> = cast<int16>(3)
var v3 : variant<int16, string> = "3"
var eq1 = v1 == v2 // true
var eq2 = v1 == v3 // false: an int16 and a string
```

`x in a` looks for `x` in an array of variants the same way: `x` is a variant of that type,
or a value of one of its member types, never converted, and an element is found when it
holds that member and an equal value.

```koloq
var held : array<variant<int16, string>> = [v1, v3]
var found = "3" in held // true: v3 holds the string "3"
var missing = cast<int16>(4) in held // false
```

A variant is given to another variant of its type as it is, and a variable declared
without a type from a variant is that variant; a variable of one of its member types is
given the value it holds with a cast:

```koloq
var number : int16 = cast<int16>(var1) // the value var1 holds, read as an int16
var copy = var1 // a variant<int16, float32, bool>
```

A `val` of a module keeps the value it is declared with: the type it holds is known
when the program is compiled, and it is read as a value of that type
(`val limit : variant<int16, bool> = 2`, then `3 * limit`).

## 12.4 Variants and Typedefs

```koloq no-check
typedef mytype variant<int16, float32, bool>

var var7 : mytype = 1
var var8 : mytype = 3.14
var var9 : mytype = true

var is_mytype_int16 : bool = var7 is int16 // true: the type var7 holds
var is_mytype : bool = var7 is mytype // false: a variant never holds itself
var from_mytype : bool = var7 isfrom mytype // true: the type var7 is declared with
```

## 12.5 `is` vs `isfrom` with Variants

- `is` tests the member type the variant **currently holds**, when the program runs. It
  is never the variant type itself: `v is mytype` is false.
- `isfrom` tests the type the variant is **declared with**, and each type that one is
  made from: the answer is known when the program is compiled. Against any other type,
  it tests the type held, as `is` does.

```koloq no-check
typedef mvtype variant<bool, string, int64>
typedef mvalias mvtype

var myv : mvalias = true

var isBool : bool = myv is bool // true: holds a bool
var isFloat : bool = myv is float32 // false: not a float32
var isVariant : bool = myv is mvtype // false: holds a bool, not the variant
var isFromAlias : bool = myv isfrom mvalias // true: declared an mvalias
var isFromVariant : bool = myv isfrom mvtype // true: mvalias is made from mvtype
```

See [Type Operators](21-type-operators.md) for the full semantics of `is` and `isfrom`.

## 12.6 Showing a Variant

A variant written in a formatted string shows the member it holds as that member shows
alone: a struct by its name and its fields, an enum by its member's name, an array by its
elements.

```koloq
import io

enum Light { RED, GREEN }

fn show_held() {
    var held : variant<int32, struct Point, enum Light> = { x: 1, y: 2 }
    io.println("{held}") // Point { x: 1, y: 2 }
    held = Light.GREEN
    io.println("{held}") // GREEN
}

show_held()
```

## 12.7 Sum Types: Cases Written in Line

A typedef of a variant may write its members in line, as structs: each one is a **case** of
the type, named by the typedef. This is how a value that is one of several shapes is
written -- a shape, a message, a node of a tree.

```koloq
typedef Shape variant<struct Circle { r : float64 }, struct Rect { w : float64, h : float64 }, struct Empty { }>
```

A case is written `Shape.Circle` wherever a type is: a declaration, a pattern, `is`. Its
name stays the typedef's own: another typedef may have a case `Empty` too. A value of a
case is written with its name before the braces; bare braces go into the one case whose
fields they name. A `match` takes the cases as patterns, and reads the subject as the case
of its branch; it gives every case a branch, or the compiler names the ones it forgets
(`KQC-E359`, [§25.9](25-match.md#259-a-complete-match)). Two values are equal when they hold the same case
with equal fields:

```koloq
fn area(s : Shape) -> float64 {
    return match (s) {
        Shape.Circle: 3.0 * s.r * s.r
        Shape.Rect: s.w * s.h
        Shape.Empty: 0.0
    }
}

fn shapes() -> string {
    val disk : Shape = Shape.Circle { r: 2.0 }
    val board : Shape = { w: 1.0, h: 3.0 } // only Rect has these fields
    val none : Shape = Shape.Empty { }
    var unit : Shape.Circle = { r: 1.0 }
    val twin : Shape = Shape.Circle { r: 2.0 }
    return "{area(disk)} {area(board)} {area(none)} {unit.r} | {disk} | {disk == twin}"
}

shapes() // "12.0 3.0 0.0 1.0 | Circle { r: 2.0 } | true"
```

A case may hold its typedef through an array or a map, to make a tree; holding it in place, a value
would never end (`KQC-E227`):

```koloq
typedef Expr variant<struct Num { v : int32 }, struct Add { args : array<Expr> }>

fn eval(e : Expr) -> int32 {
    match (e) {
        Expr.Num: return e.v
        Expr.Add: {
            var total : int32 = 0
            for var x in e.args {
                total = total + eval(x)
            }
            return total
        }
    }
}

fn tree() -> string {
    val sum : Expr = Expr.Add { args: [Expr.Num { v: 1 }, Expr.Num { v: 2 }] }
    return "{eval(sum)} {sum}"
}

tree() // "3 Add { args: [Num { v: 1 }, Num { v: 2 }] }"
```

A sum type is no class: its methods come from an extension, which may also give it its text
([Extensions](36-extensions.md)):

```koloq
extension<s : S is Shape> {
    fn is_round() -> bool {
        return s is Shape.Circle
    }
}

fn round() -> bool {
    val disk : Shape = Shape.Circle { r: 2.0 }
    return disk.is_round()
}

round() // true
```

Two cases of one name in a typedef are an error (`KQC-E362`), and a struct written in the
variant has a name: it is a case. A typedef of a variant of structs declared apart
(`typedef Node variant<struct Text, struct Hold>`) has no cases: `Node.Text` is refused
(`KQC-E290`), and its members are written by their type, `struct Text`. A typedef may take type parameters, `typedef Result<T> variant<struct Ok {
value : T }, struct Err { message : string }>`
([§17.4 bis](17-typedef-typealias.md#174-bis-generic-typedefs-and-aliases)).
