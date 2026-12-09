# 53. `decimal`

`decimal` provides fixed/arbitrary-precision decimal numbers for monetary and financial
calculations that must not suffer binary floating-point rounding error (`0.1 + 0.2` is
exact here). A `Decimal` is internally a [`bigint.BigInt`](52-bigint.md) coefficient plus
a non-negative `scale` (digits after the decimal point): the value is
`coefficient x 10^-scale`. `Decimal` is immutable — every operation returns a new value.

```koloq
import decimal
```

## 53.1 Constructing a `Decimal`

| Static method or constructor | Description |
|---|---|
| `Decimal.from_int(i: int64) -> Decimal` | Exact, `scale = 0` |
| `Decimal.from_string(s: string) -> Decimal` | Parses `"19.99"`, `"-0.005"`, or scientific notation `"1.5e-3"`; the scale is derived from the digits actually written. Throws `DecimalException` on malformed input |
| `Decimal(coefficient: bigint.BigInt, scale: int32)` | The constructor: the value `coefficient x 10^-scale` |

```koloq
var price : decimal.Decimal = decimal.Decimal.from_string("19.99")
var qty   : decimal.Decimal = decimal.Decimal.from_int(3)
```

A `Decimal` is `Printable`: `"{x}"` and `cast<string>(x)` write its text, as `to_string()`
does, and a generic `<T isfrom Printable>` takes it
([138.12](138-interfaces.md#13812-the-interfaces-of-the-kernel)).

## 53.2 Arithmetic

`+`, `-`, `*`, the unary `-` (the opposite at the same scale: `-price`), and the comparison
operators (`==`, `!=`, `<`, `>`, `<=`, `>=`) are overloaded directly, alongside equivalent
named methods:

| Operator / Method | Description |
|---|---|
| `+` / `add(other)` | Exact; result scale is `max(self.scale, other.scale)` |
| `-` / `sub(other)` | Exact |
| `*` / `mul(other)` | Exact; result scale is `self.scale + other.scale` |
| `div(other, scale, mode)` | **Not** operator-overloaded — division needs an explicit target `scale` and `RoundingMode`, since the exact quotient (e.g. `1/3`) may not terminate |

```koloq
var subtotal : decimal.Decimal = price * qty
var tax      : decimal.Decimal = subtotal * decimal.Decimal.from_string("0.20")
var total    : decimal.Decimal = subtotal + tax

var third : decimal.Decimal = decimal.Decimal.from_int(1).div(
    decimal.Decimal.from_int(3), 4, decimal.RoundingMode.HALF_UP)        // "0.3333"
```

`div` throws `DivisionByZeroException` (from [`root`](48-root.md)) if `other` is
zero, and `DecimalException` if `scale < 0`.

### 53.2.1 `RoundingMode`

Used by `div` and `round`:

| Value | Behavior |
|---|---|
| `HALF_UP` | Round to nearest; ties move away from zero (`2.5 -> 3`) |
| `HALF_EVEN` | Round to nearest; ties move to the nearest even digit — "banker's rounding" (`2.5 -> 2`, `3.5 -> 4`) |
| `DOWN` | Truncate toward zero |
| `UP` | Move away from zero |
| `FLOOR` | Toward `-Infinity` |
| `CEILING` | Toward `+Infinity` |

## 53.3 Comparing, Rounding, and Inspecting

| Method | Description |
|---|---|
| `compare(other) -> enum Ordering` | Three-way, **by numeric value** — `"1.0"` and `"1.00"` compare `EQUAL` regardless of scale |
| `equals_exact(other) -> bool` | `true` only if same value **and** same scale — `"1.0"` and `"1.00"` are *not* exact-equal; useful for round-trip/serialization tests |
| `round(scale, mode) -> Decimal` | Rounds to `scale` decimals; throws `DecimalException` if `scale < 0` |
| `scale() -> int32` | The stored number of decimals |
| `abs() -> Decimal` | Absolute value |

```koloq
var a : decimal.Decimal = decimal.Decimal.from_string("1.0")
var b : decimal.Decimal = decimal.Decimal.from_string("1.00")
io.println("{a == b}")               // true  (== compares by value)
io.println("{a.equals_exact(b)}")    // false (different scale)
```

## 53.4 Converting

| Method | Description |
|---|---|
| `to_string() -> string` | Exact decimal text, e.g. `"-0.005"` |
| `to_float() -> float64` | **Lossy** approximation. Never use for monetary values — only for display or interop with float-based APIs |


---

## Example Demonstrator

A complete, runnable demonstrator program is available in [`doc/lang/demo/decimal/`](../demo/decimal/):
- [`main.kq`](../demo/decimal/src/main.kq)
- [`README.md`](../demo/decimal/README.md)

---

Continue to [`random`](54-random.md).
