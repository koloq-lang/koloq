# 19. Arithmetic & Bitwise Operators

This chapter covers arithmetic, division variants, shifts, and bitwise operators.

## 19.1 Arithmetic Operators

| Operator | Meaning |
|----------|---------|
| `+` | Addition (also string/array concatenation) |
| `-` | Subtraction / unary negation |
| `*` | Multiplication (also string repetition) |
| `/` | Division — between two integers, an integer division **truncated toward zero** (as in C) |
| `/:` | Floor division — rounded **toward negative infinity** (as Python's `//`) |
| `%` | Remainder of `/` — takes the **dividend's** sign (as in C) |

```koloq
const a : int8 = 1 + 2 * 3        // 7 (precedence: * before +)
const b : int8 = (1 + 2) * 3      // 9
```

### Division vs Floor Division

Koloq has two divisions. They only differ when the operands have opposite signs, or
when they are floats:

| expression | `/` | `/:` | `%` |
|---|---|---|---|
| `7` and `2` | `3` | `3` | `1` |
| `-7` and `2` | `-3` | `-4` | `-1` |
| `7` and `-2` | `-3` | `-4` | `1` |
| `7.5` and `2.0` | `3.75` | `3.0` | `1.5` |

- **`/` between two integers is an integer division**, truncated toward zero exactly as
  in C, Java, Go or Rust. Literals included: `7 / 2` is `3`. The result has the integer
  type of the operands (the wider one). A literal takes the type its context requires,
  though: in `const t : float32 = 10 / 4 + 3` the literals are `float32` values and `t`
  is `5.5`.
- **`/` with a float on either side divides as floats**: `7.5 / 2` is `3.75`. An integer
  operand is converted first. The result is `float64` if one operand is `float64`, else
  `float32`.
- **`/:` is the floor division**: the quotient rounded toward negative infinity, as
  Python's `//`. On integers it gives an integer (`-7 /: 2` is `-4`). On floats it
  gives the floored quotient, still a float (`7.5 /: 2.0` is `3.0`).
- **`%` is the remainder of `/`**: `a == (a / b) * b + a % b`, so it takes the sign of
  the dividend (`-7 % 2` is `-1`), as in C. On floats it is the remainder of the truncated
  division, as C's `fmod` (`-5.5 % 2.0` is `-1.5`). There is no floor-remainder operator; when
  a value can be negative and the remainder must not be (a weekday, a month index,
  a position in a ring), compute it from `/:`: `a - (a /: b) * b` — the standard
  library's `datetime` does exactly that.
- **Division by zero** — integer or float, with any of the three operators — throws
  `DivisionByZeroException`.

```koloq
const c : float64 = 10.0 / 4 + 3   // 5.5
const t : float32 = 10 / 4 + 3     // 5.5 -- the literals take the declared float32 type
const fd1 : int8 = 7 /: 2          // 3
const fd2 : int8 = (7 + 3) /: 2    // 5
const fd3 : int8 = -7 /: 2         // -4
const q : int8 = -7 / 2            // -3
const m1 : int8 = 10 % 3           // 1
const m2 : int8 = -7 % 2           // -1
```

`float32` arithmetic is IEEE single precision at every operation, on both VMs: a
`float32` result is rounded to single precision as soon as it is computed, not only
when it is stored.

### Combined arithmetic

```koloq
fn arithmetic() {
    var val1 : int8  = 5
    var val2 : int16 = val1 * 5
    var val3 : int32 = val2 /: 8
    var val4 : int64 = ( ( val3 + val2 ) * 2 ) % 4
}
```

### Integers of different signs

An arithmetic or bitwise operation between a signed and an unsigned integer is
computed in the smallest **signed** type that holds every value of both: twice the
width of the unsigned operand, or the width of the signed one when it is larger.

| Operands | Result |
|---|---|
| `int8` with `uint8` | `int16` |
| `int16` or `int32` with `uint8` | the signed type (`int16`, `int32`) |
| `int8`, `int16` or `int32` with `uint16` | `int32` |
| any signed type up to `int64` with `uint32` | `int64` |
| any signed type with `uint64` | **compile-time error** |

```koloq
var i : int8 = -3
var u : uint8 = 200
var s = i + u        // int16 arithmetic: 197
var q = u / i        // -66: the division is signed
var m = u | i        // -3
var big : uint64 = 5
```

```koloq no-check
var bad = big + i    // error: no signed type holds a uint64 -- cast one operand
```

Nothing is reinterpreted on the way: a negative value is never read as a large
unsigned one. No signed type holds a `uint64`, so that combination must say what it
means with a `cast` (`cast<int64>(big) + i`, or `big + cast<uint64>(i)`).

Three cases are not affected by the rule:

- an integer **literal** takes the type of the other operand when its value fits it
  (`u + 1` is a `uint8` operation);
- a **shift** has the type of the value shifted, whatever the sign of the count
  (`big << count` with an `int32` count is a `uint64`);
- a **comparison** compares the values and gives a `bool` for every pair of integer
  types: `u > i` is true, and so is `i < big`.

A list of numbers follows the same rule (§9.9): `[u, i]` is an `array<int32>`
holding `200` and `-3`.

## 19.2 Unary Operators

| Operator | Meaning |
|----------|---------|
| `+` | Unary plus |
| `-` | Unary negation |
| `~` | Bitwise NOT |
| `not` | Logical NOT (see [Logical Operators](20-logical-comparison-operators.md)) |

```koloq
const u1 : int8 = ~0b1010      // bitwise not -> -11
const u3 : int8 = +20
const u4 : int8 = -20
const u5 : int8 = - - 1        // unary chains -> 1
```

## 19.3 Shift Operators

| Operator | Meaning |
|----------|---------|
| `<<` | Left shift |
| `>>` | Right shift |

```koloq
const sh1 : int8 = 1 << 3       // 8
const sh2 : int8 = 16 >> 2      // 4
```

## 19.4 Bitwise Operators

| Operator | Meaning |
|----------|---------|
| `&` | Bitwise AND |
| `\|` | Bitwise OR |
| `^` | Bitwise XOR |
| `~` | Bitwise NOT (unary) |

```koloq
const b1 : int8 = 0b1100 & 0b1010   // 0b1000 = 8
const b2 : int8 = 0b1100 | 0b1010   // 0b1110 = 14
const b3 : int8 = 0b1100 ^ 0b1010   // 0b0110 = 6
```

## 19.5 String and Array Arithmetic

`+` and `*` are overloaded for strings and arrays:

```koloq
var welcome : string = "Hello" * 3       // repetition
var welcome2 : string = 4 * "Hello"      // repetition (commutative)
var joined : string = "Hello" + " World"

var combined = [1, 2, 3] + [4, 5]         // array concatenation
```

## 19.6 Compound Assignment and Increment/Decrement

```koloq
var value_a : int8 = 0
var value_b : int8 = 1

value_a++              // increment
value_a--              // decrement
value_a += value_b + 1 // compound add
value_a -= value_b - 1 // compound subtract
```

Every binary arithmetic and bitwise operator has its compound form: `x op= e` is
`x = x op (e)`, for `+ - * / % & | ^ << >>`. It works wherever the operator does -- on a
number, an element, a string (`s *= 2` repeats it), or an object whose class declares the
operator.

```koloq
var flags : uint8 = 0b0001
flags |= 0b0100        // 0b0101
flags <<= 1            // 0b1010
flags &= 0b1000        // 0b1000
var scores : array<int32> = [10, 20]
scores[1] *= 3         // 60
```

The place is read and written: a call in it (`t[next()] *= 2`) would run twice, and is
refused -- give its value a name first. Like `+=`, a compound assignment is a statement, not
an expression.

## 19.7 Precedence

Standard mathematical precedence applies: unary operators bind tightest, then `*` `/`
`/:` `%`, then `+` `-`, then shifts, then bitwise, then comparisons, then logical
operators. Parentheses override precedence. See
[Appendix C](appendix-c-operator-precedence.md) for the full table.
