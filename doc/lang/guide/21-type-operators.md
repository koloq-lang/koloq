# 21. Type Operators (`is`, `isfrom`, `in`)

Koloq provides three operators that work with types and membership: `is`, `isfrom`,
and `in`.

## 21.1 `is` — Exact / Runtime Type Test

`is` tests whether a value's or type's identity matches the right-hand type. For values
of dynamic types (variants, class instances), `is` is evaluated at **runtime**; for
static type relationships, it is evaluated at **compile time**.

```koloq
typedef MyInt int32
typedef integer int32
const ca : MyInt = 12

// Type-level identity (compile time)
const is_ca_MyInt : bool = ca is MyInt       // true
const is_ca_int : bool = ca is integer       // false (distinct typedef)

// Type families (see chapter 6)
var is_int : bool = int8 is int              // true
```

```koloq
// A variable of a typedef is tested the same way
var f : MyInt = 1
var f_is = f is MyInt                        // true
var f_from = f isfrom int32                  // true (MyInt is made from int32)

// Variants (runtime)
var v : variant<int16, float32, bool> = 1
var is_int16 : bool = v is int16             // true
```

For class instances, `is` tests the **exact** dynamic class:

```koloq
class A { fn init() {} }
class B extends A { fn init() { super.init() } }

var b = B()           // class B extends A
var b_is_a = b is A   // false: a B, not exactly an A
var b_is_b = b is B   // true
```

The class tested is the one the instance was **built from**, whatever the type of the
variable or parameter that refers to it:

```koloq
var a : A = B()       // declared as an A, built as a B
var a_is_a = a is A   // false
var a_is_b = a is B   // true
```

An actor reference is tested the same way, as the class the actor was **spawned as** —
also when it is held as `Actor`, as `lang.actor.lookup` gives it:

```koloq
actor class Peer extends Actor {}

var peer : Actor = spawn<Peer>()
var x = peer is Peer         // true
var y = peer isfrom Actor    // true
```

## 21.2 `isfrom` — Derivation / Hierarchy Test

`isfrom` tests whether a value or type **derives from** (is compatible with) the
right-hand type. For typedef chains and class hierarchies, `isfrom` follows the chain.

### Typedef hierarchy

```koloq
typedef TypeA int16
typedef TypeB TypeA
typedef TypeC TypeB

var b1 = TypeC isfrom int16    // true (chain to underlying)
var b2 = TypeC isfrom TypeB    // true
var b3 = TypeA isfrom TypeC    // false (wrong direction)
```

### Between two class types (compile time)

A test between two type names is answered by the compiler. A test of a reference is made
when the program runs, even when its declared type tells: the reference may be `nil`, and
`nil is AClass` is `false`.

```koloq
class AClass { fn init() {} }
class BClass extends AClass { fn init() { super.init() } }

var BisfromA : bool = BClass isfrom AClass   // true
var BisA : bool = BClass is AClass          // false: exact test
```

### Dynamic `isfrom` (runtime)

When the concrete type is only known at runtime (for example, a parameter typed as a base
class), `isfrom` is evaluated at runtime:

```koloq
fn check(myclass : AClass) {
    var isf : bool = myclass isfrom AClass
    var isf2 : bool = myclass isfrom BClass
    var is1 : bool = myclass is AClass
    var is2 : bool = myclass is BClass
}
```

Called with a `BClass`, `isf`, `isf2` and `is2` are `true` and `is1` is `false`; called
with an `AClass`, `isf` and `is1` are `true`. The tests can be used anywhere a boolean
is expected: an `if` or `while` condition, a ternary, an operand of `and` / `or`.

A reference that is `nil` is of no type: `x is T` and `x isfrom T` are both `false` for
it, whether `x` holds an object, an interface or an actor.

### `is` vs `isfrom` summary

| | `is` | `isfrom` |
|---|------|----------|
| Typedef chain | exact identity only | follows the chain |
| Class hierarchy | exact dynamic class | derives-from |
| Variant | currently-held member type (never the variant itself) | the type it is declared with and those that one is made from; otherwise the type held |
| Pointers | pointee type after auto-deref | type relationship |

## 21.3 `isfrom` with Pointers

```koloq
struct Point { x : int32, y : int32 }
typedef PointStruct struct Point

fn pointers() {
    var p : struct Point = { x: 1, y: 2 }
    var ptr1 : pointer<struct Point> = &p

    var pa = @ptr1 isfrom Point                  // false (address, not a Point)
    var pb = @ptr1 isfrom pointer<struct Point>  // true
    var pc = @ptr1 isfrom pointer<PointStruct>   // true (PointStruct = typedef of Point)
}
```

## 21.4 `in` — Membership Test

`in` tests whether a value is contained in an array/list (for a map it tests a key, for a
range its bounds: see [Membership](20-logical-comparison-operators.md#membership-in)). It works with literals,
variables, and nested arrays. In a string, it looks for a character: a `char` literal,
a `char` constant (`const C : char = 'b'`, then `C in "abc"`) or a `char` variable.

```koloq
var is_in_list = 1 in [ 1, 2, 3 ]
var is_in_list2 = "monday" in [ "monday", "tuesday", "wednesday" ]
var is_in_list6 = (1, 2) in [ (1, 2), (3, 4) ]      // tuples

var list1 = [ 1, 2, 3 ]
var is_in1 = 1 in list1
var is_not_in1 = 4 in list1                          // false
```

Membership of an entire array within an array of arrays:

```koloq
var simple_list : array<int8, 3> = [ 1, 2, 3 ]
var list_of_list : array<array<int8, 3>, 2> = [ [1,2,3], [4,5,6] ]

var is_in_list7 = simple_list in list_of_list
var is_in_list8 = [ 1, 2, 3 ] in [ [1,2,3], [4,5,6] ]
```

The array may be any array: a local variable, a parameter, the result of a slice. The
search is then made when the program runs. The value looked for has the type of the
elements — any number for an array of numbers:

```koloq
fn has(a : array<int32, 0>, n : int32) -> bool {
    return n in a
}

fn main() {
    var b : array<int32, 3> = [1, 2, 3]
    var found = 2 in b            // true
    var here = has(b[1:], 9)      // false: b[1:] has no fixed size
    // var no = "x" in b          // error: Invalid type for 'in' operation
}
```

## 21.5 Narrowing After `is`

After `if x is T`, or `if x isfrom T`, the name `x` **has the type `T`** in the `then`
block, with no cast. So it does on the right of an `and`. `x` is a parameter, a `val`, or a
local variable the block does not assign.

```koloq
class Pet {
    fn init() {}
}

class Cat extends Pet {
    val lives : int32
    fn init(lives : int32) {
        super.init()
        self.lives = lives
    }
}

fn lives_of(p : Pet) -> int32 {
    if p is Cat and p.lives > 0 {
        return p.lives            // p is a Cat here
    }
    return 0
}

var lives = lives_of(Cat(9))      // 9
```

On a variant of two members, the `else` block sees the other one:

```koloq
fn shown(v : variant<int32, string>) -> string {
    if v is int32 {
        return "number {v + 1}"
    } else {
        return "text of {v.len()}"   // v is a string here
    }
}

var s_num = shown(4)              // "number 5"
var s_text = shown("abc")         // "text of 3"
```

Nothing is narrowed after `or` or `not`, nor past an `if` that leaves early (`if not (p is
Cat) { return }`). A field, an element or a call are not narrowed either: give them to a
`val` first (`val pet = self.pet`). A variable the block assigns is not narrowed in it at all,
and an error on one of its members says so. A `match` on types narrows the same way
([25.11](25-match.md#2511-matching-types)).

## 21.6 A Type Tested Against an Interface

A type tested against an interface is `true` when the type holds it, as a constraint
`<T isfrom I>` asks ([138.10](138-interfaces.md#13810-constraining-a-type-parameter-by-an-interface)): `int32 isfrom Printable` is `true`,
and so is a class that implements `Printable`.

In a generic function, `if T isfrom I` alone lets the `then` block use what `I` declares
on a value of `T`, whatever `T`'s own constraints. That block is compiled only for a `T`
that holds `I`; for any other type, it is left out and the `else` block runs:

```koloq
class Ticket implements Equatable<Ticket> {
    val id : int32
    fn init(id : int32) {
        self.id = id
    }
    operator == (other : Ticket) -> bool {
        return self.id == other.id
    }
}

fn described<T isfrom Equatable<T>>(x : T) -> string {
    if T isfrom Printable {
        return "the value {x}"      // T holds Printable here
    }
    return "a value without text"
}

var d_num = described(42)            // "the value 42"
var d_ticket = described(Ticket(7))  // "a value without text"
```

Outside the `then` block, `T` keeps its own constraints: `"{x}"` after the `if` is still
`KQC-E210`. The test must be the whole condition: combined with `and`, `or` or `not`, it
is an ordinary boolean.
