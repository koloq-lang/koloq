# 17. Typedef & Typealias

Koloq provides two ways to name types: `typedef` and `typealias`. Both introduce a
new name for an existing type, but they differ in identity semantics.

## 17.1 `typedef` — A Distinct Named Type

A `typedef` introduces a **new named type** that is based on an underlying type. Typedefs
form a hierarchy: a typedef `isfrom` its underlying type, but it is a distinct type for
`is` purposes.

```koloq
typedef MyInt int8
typedef integer int8
typedef SuperInt MyInt        // typedef of a typedef
```

Usage in declarations:

```koloq
const ca : MyInt = 12
const cb : integer = 1
const cc : SuperInt = 1
const ce : MyInt = ca + cast<MyInt>(cb)    // 13
```

A typedef of a number keeps the operators of that number, unary ones included: `-ca`
and `~ca` are of type `MyInt`. It is no function: `MyInt(3)` is an error; a value is
given to it, or converted with `cast<MyInt>(...)`. A value converts implicitly between a
typedef and the type it is made from; two typedefs neither made from the other (`MyInt`,
`integer`) need a `cast`. An operation between a `MyInt` and an `int8` has the type of its
left operand.

### Identity with `is`

`is` distinguishes typedef identities:

```koloq
const is_ca_int : bool = ca is integer      // false (different typedef)
const is_ca_MyInt : bool = ca is MyInt      // true
const is_ca_float : bool = ca is float32    // false
```

### Hierarchy with `isfrom`

`isfrom` follows the typedef chain down to the underlying type:

```koloq
typedef TypeA int16
typedef TypeB TypeA
typedef TypeC TypeB

var b1 = TypeA isfrom int16    // true
var b2 = TypeC isfrom int16    // true (through the chain)
var b3 = TypeC isfrom TypeB    // true
var b4 = TypeA isfrom TypeC    // false (wrong direction)
```

See [Type Operators](21-type-operators.md) for full `is`/`isfrom` semantics.

## 17.2 `typedef` for Composite and User Types

`typedef` can name any type: arrays, tuples, maps, pointers, function types, structs, enums
and variants -- a variant whose structs are written in line is a sum type
([section 12.7](12-variants.md#127-sum-types-cases-written-in-line)).

```koloq
typedef my_array array<int8, 5>
typedef MyTuple tuple<int8, int8>
typedef mymaptype map<MyInt, string>
typedef ptrp pointer<int32>
```

```koloq
typedef Point struct {
    x : int16,
    y : int16
}

typedef Roman enum { I, V, X }
```

Inferred typedef preservation: when a value of a typedef type is used without an explicit
target type, the typedef identity is preserved by inference.

```koloq
const cf = ca       // cf is MyInt
const cg = cb + 5   // cg is integer
```

## 17.3 `typealias` — A Transparent Alias

A `typealias` introduces a **transparent** alias: the alias and the original type are
considered the **same** type by `is`.

```koloq
typealias my_super_int int8

var var1 : my_super_int = 1
var var2 : bool = my_super_int is int8     // true (same type)
var var3 : int8 = 5 + var1                 // freely interoperates with int8
```

## 17.4 Choosing Between `typedef` and `typealias`

| | `typedef` | `typealias` |
|---|-----------|-------------|
| Creates a distinct type | yes | no |
| `alias is underlying` | false | true |
| `alias isfrom underlying` | true | true (same type) |
| Use case | domain types, type hierarchies | a pure synonym |

## 17.4 bis Generic Typedefs and Aliases

A typedef or an alias may take type parameters, as a generic struct does: each set of
types written after its name is an instance of it, a type of its own.

```koloq
typedef Result<T> variant<struct Ok { value : T }, struct Err { message : string }>

typealias Pair<T> tuple<T, T>

fn parse_age(text : string) -> Result<int32> {
    if text == "" {
        return Result.Err { message: "empty" }
    }
    return Result.Ok { value: cast<int32>(text) }
}

fn show(r : Result<int32>) -> string {
    match (r) {
        Result.Ok: return "age {r.value}"
        Result.Err: return "error: {r.message}"
    }
}

val shown = "{show(parse_age("42"))} / {show(parse_age(""))}"   // "age 42 / error: empty"
val bounds : Pair<int32> = (1, 9)                               // a tuple<int32, int32>
```

- **The types are always written** where it is named: `Result<int32>`, never `Result`
  alone ([KQC-E372](appendix-i-error-codes.md)). Its parameters may be constrained
  (`typedef Sorted<T isfrom Comparable<T>> array<T>`): an instance whose types do not meet
  them is refused where it is named (`KQC-E306`).
- **Its cases** are named by the instance, `Result<int32>.Ok`; where the instance is known
  -- the type of a declaration, a parameter or a `return` a literal goes into, the subject
  of a `match` or the left of `is` -- `Result.Ok` is enough, as above.
- **It names itself** through an array or a map, with its own parameters only:
  `typedef List<T> variant<struct Cons { head : T, tail : array<List<T>> }, struct Nil { }>`.
  Other types there would make instances without end ([KQC-E373](appendix-i-error-codes.md)).
- **An extension** is written for every instance, `extension<r : R is Result<T>>`, or for
  one, `extension<r : R is Result<int32>>` ([Extensions](36-extensions.md)).
- A module exports it as it exports a typedef; the program makes the instances it names.

## 17.5 Exporting Type Names

Both `typedef` and `typealias` can be exported from modules:

```koloq
module test_module

export typedef MyInt int8
export typealias field string<20>
```
