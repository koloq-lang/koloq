# 20. Logical & Comparison Operators

This chapter covers boolean logic, comparisons, and the conditional (ternary)
expression.

## 20.1 Logical Operators

Koloq provides keyword and symbolic forms for logical AND/OR, plus `not` for logical
negation.

| Keyword | Symbol | Meaning |
|---------|--------|---------|
| `and` | `&&` | Logical AND |
| `or` | `\|\|` | Logical OR |
| `not` | — | Logical NOT |

```koloq
const e1 : bool = true and false      // false
const e2 : bool = true or false       // true
const l1 : bool = true && false       // false
const l2 : bool = true || false       // true
const u2 : bool = not true            // false
```

> **There is no `!` operator.** Coming from C/Java/JS/Rust, `!x` is a natural first guess
> for logical negation — Koloq has no such symbol, only the `not` keyword. Writing
> `!x` does not fail with a clear "no `!` operator" message; it fails with a generic
> parser error (`Expected identifier` or `Invalid expression`, depending on context) that
> does not point at `not` at all. This is deliberate — not every keyword needs a symbolic
> alias (`and`/`or` happen to have one in `&&`/`||`; `not` simply doesn't) — not a bug.

In expression contexts:

```koloq
fn bool_arithmetic() {
    var b1 : bool = true
    var b2 : bool = false
    var b3 = b1 and b2
    var b4 = b1 or b2
    var b5 = not b1
}
```

## 20.2 Comparison Operators

| Operator | Meaning |
|----------|---------|
| `==` | Equal |
| `!=` | Not equal |
| `<` | Less than |
| `>` | Greater than |
| `<=` | Less than or equal |
| `>=` | Greater than or equal |

```koloq
const e3 : bool = 3 == (1 + 2)      // true
const e4 : bool = 2 < 3             // true
const e5 : bool = 4 > 7            // false
const e6 : bool = 2 != 3           // true
const e7 : bool = 2 <= 3           // true
const e8 : bool = 2 >= 3           // false
```

Equality (`==`, `!=`) is also defined for arrays, tuples, structs of the same type,
variants of the same type, and enums (see their respective chapters). Ordering operators apply to numeric and comparable types.

### Membership: `in`

`x in c` asks whether `c` holds `x`. What it looks at depends on `c`:

| `c` | `x in c` is true when |
|---|---|
| an array | an element equals `x` |
| a string | it holds the character `x` |
| a `map` | it has the **key** `x` |
| a range `a..b` / `a..=b` | `a <= x` and `x < b` / `x <= b`, the range never made |

```koloq
var ages : map<string, int32> = { "ada": 36 }
var n : int32 = 7
var known : bool = "ada" in ages      // true
var digit : bool = n in 0..=9         // true
var small : bool = n in 0..7          // false: 7 is excluded
var outside : bool = not (n in 1..5)  // true: there is no `not in`
```

## 20.3 The Conditional (Ternary) Expression

The ternary form is written `condition ? value : alternative`. When `condition` is true,
the expression evaluates to `value`; otherwise it evaluates to `alternative`. The
condition is a `bool`, as for `if` and `while`: `n ? a : b` with an integer `n` is refused
(``The condition of `?:` must be a bool``); write `n != 0 ? a : b`.

```koloq
var x : int32 = 1
var result : int32 = x == 1 ? 0 : 1     // x==1 is true -> 0
```

More examples:

```koloq
fn unary(x: int32) {
    var result  : int32 = x == 1 ? 0 : 1
    var result2 : bool  = result < 100 ? true : false
    var result3 : int32 = x > 0 ? x : -x
}
```

> Read the ternary as: *"if the condition before the `?` holds, take the value between
> `?` and `:`, otherwise take the value after the `:`."*

## 20.4 `?.` and `??`: References That May Be `nil`

A reference to an object may be `nil` ([Classes](31-classes.md)). `r?.m` reads the member
`m` of `r` only when `r` is not `nil`; otherwise the whole rest of the chain is skipped, its
arguments are not evaluated, and the chain is `nil`. `a ?? b` is `a`, or `b` -- evaluated
only then -- when `a` is `nil`.

```koloq
class Address {
    var city : string
    fn init(city : string) {
        self.city = city
    }
}

class Customer {
    var name : string
    var address : Address
    var orders : int32
    fn init(name : string, address : Address) {
        self.name = name
        self.address = address
        self.orders = 0
    }
}

fn city_of(c : Customer) -> string {
    return c?.address?.city ?? "unknown"
}

val ada : Customer = Customer("Ada", Address("Lyon"))
val bob : Customer = Customer("Bob", nil)
val nobody : Customer = nil
val cities = "{city_of(ada)} {city_of(bob)} {city_of(nobody)}"   // "Lyon unknown unknown"
val orders : int32 = nobody?.orders ?? -1                         // -1
val someone : Customer = nobody ?? ada                            // ada
```

- `?.` takes a receiver that may be `nil`: an object of a class or an interface, or a
  pointer (below). On a
  number, a string, a struct or an actor reference it is refused (`KQC-E368`).
- A chain whose last member is never `nil` -- `nobody?.orders`, an `int32` -- has no value
  when its receiver is `nil`: follow it with `??` (`KQC-E369`). A call written alone,
  `log?.close()`, is made only when `log` is not `nil`; a value it returns is discarded
  with `_ =`, as after `.`.
- `?.` tests the receiver it follows, not what comes after: in `c?.address.city`, an
  address that is `nil` raises `NullPointerException`; `c?.address?.city` tests both.
- A chain with `?.` cannot be assigned (`KQC-E370`), and the left operand of `??` must be
  able to be `nil` (`KQC-E371`).
- `??` binds looser than `or` and tighter than `? :`, from the right: `a ?? b ?? c` is
  `a ?? (b ?? c)`.

A pointer ([Pointers](13-pointers.md)) may be `nil` too. `p?.x` reads through it, as `p.x`
does, when it is not `nil`. With `??`, what the right operand is decides what you get: an
address (`nil`, `&b`, another pointer) keeps the pointer, any other value gives what the
pointer points to.

```koloq
struct Point {
    x : int32,
    y : int32
}

fn x_of(p : pointer<struct Point>) -> int32 {
    return p?.x ?? 0
}

var a : struct Point = { x: 4, y: 5 }
var b : struct Point = { x: 7, y: 8 }
val pa : pointer<struct Point> = &a
val nowhere : pointer<struct Point> = nil
val xs = "{x_of(pa)} {x_of(nowhere)}"                      // "4 0"
val chosen : pointer<struct Point> = nowhere ?? &b          // the address of b
var n : int32 = -9
val pn : pointer<int32> = &n
val none : pointer<int32> = nil
val values = "{pn ?? 0} {none ?? 0} {pn?.abs() ?? -1}"      // "-9 0 9"
```

A native address (`lang.ffi.NativeAddress`) is never gone through: test it with `== nil`;
`?.` on it is refused (`KQC-E368`).

## 20.5 Operator Precedence (Logical & Comparison)

Comparison operators bind tighter than logical operators, `not` applies to a whole
comparison, and `and` binds tighter than `or`: `x or y and z` is `x or (y and z)`. `??`
comes after `or`, and the ternary has the lowest precedence among these. Use parentheses to make intent explicit. See [Appendix
C](appendix-c-operator-precedence.md).
