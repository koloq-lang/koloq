# 52. `bigint`

`bigint` provides arbitrary-precision signed integers as an immutable `BigInt` class —
every operation returns a new value rather than mutating the receiver.

```koloq
import bigint
```

## 52.1 Constructing a `BigInt`

| Function | Description |
|---|---|
| `bigint.from_int(i: int64) -> BigInt` | From a native integer |
| `bigint.from_string(s: string) -> BigInt` | From a base-10 decimal string, optional leading `-` |
| `bigint.from_radix(s: string, radix: int32) -> BigInt` | From a string in an arbitrary radix (2–36) |

The two parsers throw `bigint.BigIntException` for an empty or malformed string, and
`from_radix` for a radix outside `[2, 36]`.

```koloq
var a : bigint.BigInt = bigint.from_int(123456789)
var b : bigint.BigInt = bigint.from_string("-9999999999999999999999999999")
var c : bigint.BigInt = bigint.from_radix("ff", 16)   // 255
```

A `BigInt` is `Printable`: `"{x}"` and `cast<string>(x)` write its decimal digits, as
`to_string()` does, and a generic `<T isfrom Printable>` takes it
([138.12](138-interfaces.md#13812-the-interfaces-of-the-kernel)).

## 52.2 Arithmetic

| Method | Description |
|---|---|
| `add(rhs)` / `sub(rhs)` / `mul(rhs)` | Basic arithmetic |
| `div(rhs)` / `rem(rhs)` | Truncated division / remainder (sign follows the dividend, like native `int` division) |
| `div_euclid(rhs)` / `mod_euclid(rhs)` | Euclidean division / remainder (remainder is always `>= 0`) |
| `pow(exponent: uint64)` | Exponentiation by squaring |
| `mod_pow(exponent, modulus)` | Modular exponentiation — never materializes the full unreduced power |
| `gcd(rhs)` | Greatest common divisor |
| `-a` / `negate()`, `abs()` | Negation / absolute value |
| `sign()` | `-1`, `0`, or `1` |

`div`/`rem`/`mod_pow` all throw `DivisionByZeroException` (from
[`root`](48-root.md)) on a zero divisor or modulus. `mod_pow` throws
`BigIntException` for a negative exponent.

```koloq
var base   : bigint.BigInt = bigint.from_int(12345)
var exp    : bigint.BigInt = bigint.from_int(67)
var modulus: bigint.BigInt = bigint.from_int(999999937)
var result : bigint.BigInt = base.mod_pow(exp, modulus)
io.println(result.to_string())
```

## 52.3 Comparison, Bitwise, and Shifts

| Method | Description |
|---|---|
| `a < b`, `a == b` (and `<=`, `>`, `>=`, `!=`, derived from them) | The order and the equality of the values: a `BigInt` is `Comparable` and `Equatable`, so the forms of [`sort`](57-sort.md) without a comparator take it |
| `compare(rhs) -> enum Ordering` | Three-way comparison, see [`root`](48-root.md) |
| `equals(rhs) -> bool` | Value equality |
| `a & b` / `bit_and(rhs)`, `a \| b` / `bit_or(rhs)`, `a ^ b` / `xor(rhs)` | Bitwise ops on the two's-complement representation |
| `~a` | The complement in two's complement: `-a - 1` |
| `a << n` / `shl(n: uint64)`, `a >> n` / `shr(n: uint64)` | Shift left / right; `>>` rounds toward minus infinity (`-13 >> 1` is `-7`) |

The operators and the methods give the same values: `+`, `-`, `*`, `/` and `%` are the
operators of 52.2's methods, and the bitwise ones are those of this table.

```koloq
val big : bigint.BigInt = bigint.from_int(1) << 70
val mask : bigint.BigInt = bigint.from_int(0xFF)
io.println("{big} {(big - bigint.from_int(1)) & mask} {~bigint.from_int(-12)} {-big >> 69}")
// 1180591620717411303424 255 11 -2
```

## 52.4 Converting

| Method | Description |
|---|---|
| `to_string() -> string` | Base-10 representation |
| `to_radix(radix: int32) -> string` | Representation in radix 2–36; throws `BigIntException` outside that range |
| `fits_int64() -> bool` | Whether the value fits in a native `int64` |
| `to_int64() -> int64` | Narrows to `int64`; throws `BigIntException` on overflow — check `fits_int64()` first |

```koloq
var big : bigint.BigInt = bigint.from_int(2).pow(cast<uint64>(64))
io.println("fits={big.fits_int64()}")   // false
if big.fits_int64() {
    io.println("{big.to_int64()}")
} else {
    io.println(big.to_string())
}
```

## 52.5 Performance

`div`/`rem`/`mod_euclid` — and so `mod_pow`, which calls `mod_euclid` roughly twice per
exponent bit — go through a general **bit-by-bit long division**, O(bits) per division.
`to_radix` (and so `to_string`, and any `io.println` of a `BigInt`) has a faster
O(limbs)-per-digit path and is not affected. For most programs this is unnoticeable; for
an RSA-sized `mod_pow` (thousands-of-bits modulus) rather than a small one, expect the
division cost to dominate.


---

## Example Demonstrator

A complete, runnable demonstrator program is available in [`doc/lang/demo/bigint/`](../demo/bigint/):
- [`main.kq`](../demo/bigint/src/main.kq)
- [`README.md`](../demo/bigint/README.md)

---

Continue to [`decimal`](53-decimal.md).
