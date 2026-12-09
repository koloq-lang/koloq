# 29. Lambdas & Function Values

A lambda is an anonymous function literal. Its syntax uses vertical bars to delimit the
parameter list, followed by an optional return type and a brace-delimited body:

```
| param1 : Type1, param2 : Type2 | -> ReturnType { expression }
```

The body is an expression whose value is returned, or a block of statements
([29.9](#299-lambdas-with-statements)). Without a return type, the lambda takes the one its
place gives ([29.8 bis](#298-bis-types-given-by-the-place)); with no place, a body that is
a call returns nothing -- what `for_each` takes -- and another expression gives its own
type. A call that returns a value, as a body with no place, must be used or discarded. A
lambda with statements gives a value only with `-> R`, by `return` (29.9).

```koloq
import io

var xs : array<int32> = [1, 2, 3]
xs.for_each(| x : int32 | { io.println("{x}") })   // returns nothing
```

This one is refused, as `twice(x)` alone would be (`KQC-E263`):

```koloq no-check
fn twice(x : int32) -> int32 { return x * 2 }
var g = | x : int32 | { twice(x) }                  // error: write `-> int32`, or `_ = twice(x)`
```

## 29.1 Basic Lambdas

```koloq
var double = | x : int8 | -> int8 { x * 2 }
var r = double(10) + 1                    // 21

var avg = | a : int8, b : int8 | -> int8 { (a + b) / 2 }
var m = avg(4, 6)                         // 5
```

A lambda without parameter is written `|| -> int32 { 5 }` or `| | -> int32 { 5 }`.

The value of the body must go into the declared return type, and a call through a
function value takes exactly as many arguments as its type has parameters.

A named function is a value too. A variable given one without a declared type takes
its function type -- when the name has a single definition; an overloaded name needs
the type to be declared:

```koloq
fn neg(a : int32) -> int32 { return -a }

var n = neg                                // fn(int32) -> int32
var m = n(4)                               // -4
```

```koloq no-check
fn add(a : int32, b : int32) -> int32 { return a + b }
fn add(a : float64, b : float64) -> float64 { return a + b }

var op : fn(int32, int32) -> int32 = add   // selects add(int32, int32)
```

## 29.2 Lambdas as Arguments (Callbacks)

A function that takes a function-typed parameter can be called with a lambda.

```koloq
fn apply(a: int8, b: int8, op: fn(int8, int8) -> int8) -> int8 {
    return op(a, b)
}

var sum = apply(3, 5, | x:int8, y:int8 | -> int8 { x + y })
var prod = apply(3, 5, | x:int8, y:int8 | -> int8 { x * y })
```

## 29.3 Arrays of Lambdas

Lambdas can be stored in arrays and invoked by index.

```koloq
var ops = [
    | x:int8 | -> int8 { x + 1 },
    | x:int8 | -> int8 { x * 2 },
    | x:int8 | -> int8 { x * x }
]

var v0 = ops[0](10)     // 11
var v1 = ops[1](10)     // 20
var v2 = ops[2](10)     // 100
```

## 29.4 Lambdas Inside Functions

A lambda can be declared as a local binding and called like any function value.

```koloq
fn apply_twice(a:int8) -> int8 {
    var inc = | x:int8 | -> int8 { x + 1 }
    var tmp = inc(a)
    return inc(tmp)
}

var res = apply_twice(5)   // 7
```

## 29.5 Lambdas Returning `bool`

The return type can be any type, including `bool`.

```koloq
var is_even = | x:int8 | -> bool { (x % 2) == 0 }
var b1 = is_even(4)    // true
var b2 = is_even(5)    // false
```

## 29.6 Lambdas as Class Fields

A class can hold lambda-typed fields and call them as if they were methods of the
instance.

```koloq
class Other {
    var times3 = | x : int8 | -> int8 { x * 3 }
    var add = | a : int8, b : int8 | -> int8 { a + b }
    var isPositive = | n : int8 | -> bool { n > 0 }

    fn init() {}

    fn test_field_lambdas() {
        var x : int8 = times3(5)
        var y : int8 = add(3, 7)
        var positive : bool = isPositive(-5)
    }
}
```

## 29.7 Relationship to Function Types

Lambdas have function types (`fn(...) -> T`) and interoperate with named functions,
function-typed variables, parameters, and struct fields. See [Functions
§27.6](27-functions.md).

## 29.8 Closures — Capturing the Enclosing Scope

A lambda **captures**, *by value*, any variable it reads from an enclosing
function or block scope (its own parameters and module-level names are not
captures — they are already in scope).

```koloq
fn make_adder(n : int32) -> fn(int32) -> int32 {
    return | x : int32 | -> int32 { x + n }   // captures `n`
}

var add5 = make_adder(5)
var r = add5(10)                              // 15
```

The captured values are copied into a small environment record on the heap when
the lambda literal is evaluated, so the closure keeps working after the
function that created it has returned (an *escaping* closure), and two closures
built from the same lambda hold independent copies.

```koloq
fn counter_from(start : int32) -> array<fn(int32) -> int32, 0> {
    var out : array<fn(int32) -> int32, 0> = []
    out.append(| d : int32 | -> int32 { start + d })
    out.append(| d : int32 | -> int32 { start * d })
    return out
}
```

Because capture is **by value**, a lambda cannot *reassign* an outer variable
(`KQC-E365`): it would change its own copy only. It captures a snapshot; for a
class instance, array or string the snapshot is the reference, so calls the
lambda makes on that object are still seen by everyone holding it.

For the same reason, **a lambda does not call itself through a variable**: in
`fact = | n : int32 | -> int32 { … fact(n - 1) }`, the `fact` it captures is the value the
variable held *before* the assignment (`nil`, or another lambda), not the lambda being
assigned. The compiler refuses it (`KQC-E354`); a function, or a local function
([§27.8](27-functions.md)), recurses:

```koloq
fn fact(n : int32) -> int32 {
    if n <= 1 {
        return 1
    }
    return n * fact(n - 1)
}
var f = fact
var r = f(5)                               // 120
```

**Given to an actor** -- in a message, a reply or `spawn` -- a closure is copied with what
it captured, as an argument is ([42.4](42-data-passing-move.md#424-the-actor-boundary)):
the actor gets its own copy of each captured object, and neither side sees the other's
changes. A captured object of an exclusive class (an open file, a socket) is never copied:
it is **given**, as `mov` gives it, and the sender's original is emptied.

Closures can nest — an inner lambda captures through the outer one, which
re-captures whatever the inner one needs — so currying works directly:

```koloq
fn curry_add(a : int32) -> fn(int32) -> fn(int32) -> int32 {
    return | b : int32 | -> fn(int32) -> int32 {
        | c : int32 | -> int32 { a + b + c }
    }
}
```

The [`func`](111-func.md) module packages the common cases —
`func.partial`, `func.compose`, `func.curry`.

## 29.8 bis Types Given by the Place

Where a lambda goes to a place of a function type -- a parameter, a declaration with its
type, a `return` --, its parameters and its result may be left out: the place gives them.

```koloq
fn apply_twice(f : fn(int32) -> int32, x : int32) -> int32 {
    return f(f(x))
}

fn make_adder(n : int32) -> fn(int32) -> int32 {
    return | x | { x + n }
}

val xs : array<int32> = [1, 2, 3, 4]
val big = xs.filter(| x | { x > 2 })                  // [3, 4]
val texts = xs.transform(| x | { "<{x}>" })           // U is string, from the body
val total = xs.reduce(0, | acc, x | { acc + x })      // 10
val nine = apply_twice(| x | { x * 3 }, 1)             // 9
val six = make_adder(5)(1)                            // 6
val square = | x : int32 | { x * x }                  // its result, int32, from its body
```

- A parameter written with its type keeps it; the lambda then goes into its place as any
  function value, with as many parameters ([KQC-E240](appendix-i-error-codes.md)).
- Without a place, a parameter needs its type: `val f = | x | { x + 1 }` is refused
  ([KQC-E375](appendix-i-error-codes.md)).
- A long lambda takes its place's result too; with no place giving one, it writes `-> R`
  (`xs.transform(| x | -> string { ... })`).
- When the function called has overloads taking lambdas of different types, the lambda's
  types are written ([KQC-E260](appendix-i-error-codes.md)).

## 29.9 Lambdas With Statements

A body that is more than one expression is a block of statements, as the body of a
function: `return` gives the value, and a lambda with a result type ends every path with
`return` or `throw` (`KQC-E242`). Its variables are its own.

```koloq
fn statements() -> string {
    val clamp = | x : int32, lo : int32, hi : int32 | -> int32 {
        if x < lo {
            return lo
        }
        if x > hi {
            return hi
        }
        return x
    }
    val xs : array<int32> = [1, 2]
    xs.for_each(| x : int32 | {
        val y = x * 10
        io.println("{y}")             // prints 10, then 20
    })
    return "{clamp(5, 0, 3)} {clamp(-1, 0, 3)} {clamp(2, 0, 3)}"
}

statements() // "3 0 2"
```

