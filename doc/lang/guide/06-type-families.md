# 6. Type Families

Koloq groups primitive types into **type families**. Families are abstract
categories that let you test whether a type or value belongs to a broad class of types
using the `is` operator. This is especially useful in generic code and extensions.

## 6.1 Available Families

| Family | Members |
|--------|---------|
| `int` | all integer types (`int8..int64`, `uint8..uint64`) |
| `signed` | signed integers (`int8..int64`) |
| `unsigned` | unsigned integers (`uint8..uint64`) |
| `float` | floating-point types (`float32`, `float64`) |
| `numeric` | all integer and floating-point types |

## 6.2 Testing Family Membership

Family membership is tested with `is`. The left operand may be a **type** or a **value**.

```koloq
var is_int : bool = int8 is int           // true
var is_signed : bool = int8 is signed     // true
var is_uint32 : bool = uint32 is int      // true
var is_float32 : bool = float32 is float  // true
var is_numeric : bool = int8 is numeric   // true
```

With a value, the value's static type is used:

```koloq
var z : float32 = 0
var is_z_numeric : bool = z is numeric    // true
var is_z_float : bool = z is float        // true
```

## 6.3 Family Test Matrix

The following examples illustrate which families each primitive belongs to:

```koloq
// signed
int8 is signed       // true
uint8 is signed      // false
float32 is signed    // false   (float is neither signed nor unsigned)

// unsigned
uint16 is unsigned   // true
int16 is unsigned    // false

// numeric (every numeric primitive)
int64 is numeric     // true
uint64 is numeric    // true
float64 is numeric   // true
```

> Note: `float32`/`float64` are members of `numeric` and `float`, but are **not** members
> of `signed` or `unsigned` — those families apply to integers only.

## 6.4 Using Families in Generics and Extensions

Families combine naturally with generic constraints and extensions. For example, an
extension can target every floating-point type by constraining the receiver:

```koloq
extension<myself: T is float> {
    fn twice() -> float64 {
        return cast<float64>(myself) * 2.0
    }
}
```

See [Type Operators](21-type-operators.md) for the difference between `is` and `isfrom`,
and [Extensions](36-extensions.md) for constraint syntax.
