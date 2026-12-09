# 51. `math`

`math` provides floating-point constants and functions, the latter as extension methods
on `float64` — `x.sqrt()`, or `math.sqrt(x)` in the qualified form of an extension
([36.11](36-extensions.md#3611-one-method-from-several-places)).

```koloq
import math
```

## 51.1 Constants

| Constant | Value |
|---|---|
| `math.PI` | π |
| `math.TAU` | 2π |
| `math.E` | e |
| `math.SQRT2` | √2 |
| `math.SQRT1_2` | √(1/2) |
| `math.LN2` / `math.LN10` | ln 2 / ln 10 |
| `math.LOG2E` / `math.LOG10E` | log₂ e / log₁₀ e |

```koloq
var radius : float64 = 3.0
var circumference : float64 = 2.0 * math.PI * radius
```

`math.inf()` and `math.nan()` return `+∞` and NaN respectively (there is no
compile-time literal for either).

## 51.2 Methods on `float64`

All of these are methods on any `float64` value:

| Method | Description |
|---|---|
| `abs()` | Absolute value |
| `sqrt()` / `cbrt()` | Square root / cube root |
| `exp()` | eˣ |
| `ln()` / `log10()` / `log2()` | Natural / base-10 / base-2 logarithm |
| `sin()` / `cos()` / `tan()` | Trigonometric functions (radians) |
| `asin()` / `acos()` / `atan()` | Inverse trigonometric functions (radians) |
| `atan2(x)` | Arc tangent of `self / x`, using the sign of both to pick the quadrant |
| `sinh()` / `cosh()` / `tanh()` | Hyperbolic functions |
| `asinh()` / `acosh()` / `atanh()` | Inverse hyperbolic functions |
| `floor()` / `ceil()` / `round()` / `trunc()` | Rounding |
| `pow(exp)` | `self ^ exp` |
| `hypot(y)` | `√(self² + y²)` |
| `fmod(y)` / `remainder(y)` | C-style remainder (sign of `self`) / IEEE 754 remainder (rounds quotient to nearest) |
| `copysign(sign)` | `|self|` with the sign of `sign` |
| `sign()` | `-1.0` / `0.0` / `1.0` (`self` if NaN) |
| `to_radians()` / `to_degrees()` | Angle unit conversion |

Free functions: `math.gcd(a, b)` / `math.lcm(a, b)` (on `int64`, always
non-negative) and `math.lerp(a, b, t)` (`a + t*(b-a)`).

```koloq
import io
import math

fn main() {
    var x : float64 = 2.0
    var radius : float64 = 3.0
    io.println("sqrt={x.sqrt()}")           // 1.4142...
    io.println("pow={x.pow(10.0)}")         // 1024.0
    io.println("angle={(1.0).atan2(1.0)}")  // 0.785... (π/4)

    var area : float64 = math.PI * radius.pow(2.0)
}
```

`.min()`, `.max()`, `.clamp()`, and `.is_nan()` / `.is_inf()` / `.is_finite()` on
integers and floats, and `.abs()` on integers, are provided by
[`stdext`](49-stdext.md#495-numeric-methods); `.abs()` on a float is `math`'s (51.2).

## 51.3 Special functions

| Method | Description |
|---|---|
| `gamma()` | Γ(x); NaN at a pole (0 or a negative integer) |
| `erf()` | Gauss error function, defined everywhere |
| `expm1()` | `eˣ - 1`, accurate for `x` near 0 |
| `log1p()` | `ln(1+x)`, accurate for `x` near 0; `-inf` at `-1`, NaN below |

```koloq
var g : float64 = 5.0
io.println("{g.gamma()}")   // 24.0  (Γ(5) = 4!)

var pole : float64 = 0.0
io.println("{pole.gamma().is_nan()}")   // true: gamma has no value at 0
```

## 51.4 Integer combinatorics

Methods on any `int` value (widened to `int64` internally):

| Method | Description |
|---|---|
| `factorial()` | `n!`; throws `math.MathException` if `n < 0` or on `int64` overflow |
| `perm(k)` | `n!/(n-k)!`; throws `math.MathException` if `n<0`, `k<0`, `k>n`, or on overflow |
| `comb(k)` | `n!/(k!(n-k)!)`; throws `math.MathException` if `n<0`, `k<0`, `k>n`, or on overflow |

```koloq
var n : int64 = 10
io.println("{n.factorial()}")  // 3628800
io.println("{n.comb(3)}")      // 120
```

**Limitation**: `comb`/`perm` use the standard multiplicative formula, which
keeps the *divided* running result within the final answer's bounds at every
step, but whose *intermediate* (pre-division) product can transiently exceed
`int64` for `n` roughly `>= 62`, even when the final result would fit — e.g.
`comb(66, 33)` throws `math.MathException` from this overflow even though its
correct result (`7219428434016265740`) fits in `int64`. Avoid `comb`/`perm` with
`n` above roughly 60 if you need results in that range, or compute them with
[`bigint`](52-bigint.md).

## 51.5 Bit manipulation

Separate methods on `uint8`, `uint16`, `uint32`, and `uint64` (not generic —
see below):

| Method | Description |
|---|---|
| `popcount()` | Number of set bits |
| `leading_zeros()` | Number of leading zero bits (the type's bit width if `self == 0`) |
| `trailing_zeros()` | Number of trailing zero bits (the type's bit width if `self == 0`) |
| `rotate_left(bits)` / `rotate_right(bits)` | Circular bit rotation |

```koloq
var b : uint8 = 1
io.println("{b.rotate_left(1)}")     // 2
io.println("{b.leading_zeros()}")    // 7
```

These are four separate, non-generic extensions (one per concrete width)
rather than a single generic one over all unsigned types. A generic extension
would widen the receiver to `int64` internally, which is fine for a
width-independent operation but wrong for a width-*dependent* one:
`leading_zeros()` on a widened `uint8` would count zeros across 64 bits
instead of 8.

### Floating-point bit patterns

`cast` between a float and an integer converts the *value*
(`cast<uint64>(1.5)` is `1`, §8.2). The raw IEEE-754 bits of a float, and the
float with given bits, come from four functions:

| Function | Description |
|---|---|
| `math.float64_bits(v : float64) -> uint64` | The 64 bits of `v` |
| `math.float64_from_bits(b : uint64) -> float64` | The `float64` whose bits are `b` |
| `math.float32_bits(v : float32) -> uint32` | The 32 bits of `v` |
| `math.float32_from_bits(b : uint32) -> float32` | The `float32` whose bits are `b` |

```koloq
var bits : uint64 = math.float64_bits(1.0)                     // 0x3FF0000000000000
var inf : float64 = math.float64_from_bits(0x7FF0000000000000)   // +inf
io.println("{bits == 0x3FF0000000000000} {inf.is_inf()}")           // true true
```

## 51.6 `MathException`

The integer functions `factorial`/`perm`/`comb` throw `math.MathException` on a
domain error or `int64` overflow, as shown above; its message says what failed
(`factorial(-1): defined only from 0`). The `float64` functions throw nothing: they give
NaN (or an infinity) for an out-of-domain argument, as IEEE 754 does (`sqrt` of `-1.0`,
`gamma` at a pole, `log1p` below `-1` give NaN); test the result with `is_nan()` /
`is_finite()`.


---

## Example Demonstrator

Complete, runnable demonstrator programs are available in [`doc/lang/demo/math/`](../demo/math/01_ballistics_simulation/README.md):
- Ballistics Simulation: [`01_ballistics_simulation/main.kq`](../demo/math/01_ballistics_simulation/src/main.kq) ([README](../demo/math/01_ballistics_simulation/README.md))
- Special Functions Analysis: [`02_special_functions_analysis/main.kq`](../demo/math/02_special_functions_analysis/src/main.kq) ([README](../demo/math/02_special_functions_analysis/README.md))

---

Continue to [`bigint`](52-bigint.md).
