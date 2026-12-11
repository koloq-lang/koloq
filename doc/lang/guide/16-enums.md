# 16. Enums

An enum defines a type with a fixed set of named constants. Enum values are integers
under the hood and can be cast to integer types.

## 16.1 Declaring a Simple Enum

```koloq
enum Color {
    RED,
    GREEN,
    BLUE
}
```

A variable of an enum type is annotated with `enum Color`, and members are accessed with
`Color.MEMBER`:

```koloq
var color : enum Color = Color.RED
var another_color : enum Color = Color.GREEN
```

## 16.2 Comparison and Type Tests

```koloq
var same_color = color == another_color
var color_type = color is enum Color
```

Enums compare by their numbers, `<` and `>` included. A `match` on an enum without `_` must
give every member a branch ([section 25.7](25-match.md#257-matching-enums)).

## 16.3 Casting to Integers

```koloq
var color_int : int8 = cast<int8>(color)
```

The other way, `cast<enum Color>(n)` gives the member whose value is `n`. An integer no
member has raises `TypeCastException` (a constant one is refused when compiling): an enum
holds its members only.

Combining members bit by bit (`|`, `&`, `^`, `~`) gives an `int32`, not a value of the
enum (an enum marked `#flags` gives a value of itself, 16.9):

```koloq
enum Flags { A = 1, B = 2, C = 4 }

var mask : int32 = Flags.A | Flags.C
var has_a : bool = (mask & cast<int32>(Flags.A)) != 0
```

## 16.4 Enums via `typedef`

An enum can be declared as an anonymous enum through `typedef`:

```koloq
typedef Roman enum {
    I, V, X, L, C, D, M
}

var roman_v : Roman = Roman.V
var roman_v_int : int8 = cast<int8>(roman_v)
var is_roman = roman_v is Roman
```

## 16.5 Explicit Values

Enum members may be assigned explicit integer values. Members without an explicit value
continue from the previous one.

```koloq
typedef MyValues enum {
    A = 1,
    B = 5,
    C,        // 6
    D = 10
}

var my_values : MyValues = MyValues.A
var my_values_int : int8 = cast<int8>(my_values)
```

A value is a constant integer expression: integer literals, constants (`const`), and
what they combine into. A variable, a call, a float or a text is refused; so is a
value two members would share. A value cannot name another member of its enum
(`B = BASE`): the compiler says `An enum value cannot name another value of its enum`.

```koloq no-check
const BASE : int32 = 10

enum Level {
    LOW = BASE,            // 10
    MID,                   // 11
    HIGH = 2 * BASE + 3    // 23
}

// enum Wrong { A = 1.5 }       // error: Invalid enum value
// enum Twice { A = 1, B = 1 }  // error: Enum value 1 already defined
// enum Wide { A = 3000000000 } // error: an enum is stored on 32 bits
```

## 16.6 Named Enum via `typedef`

You can combine a typedef alias and a named enum type at once. Both names refer to the
same type.

```koloq
typedef myenum enum Enum {
    first = 1,
    second = 2
}

var myenum_var : myenum = myenum.first
var enum_var : enum Enum = Enum.first

var enum_type = enum_var is enum Enum
var myenum_type = myenum_var is myenum
```

## 16.7 Enums in Modules

Enums can be exported and used through their module's qualified name:

```koloq no-check
// in module test_module
export enum Days { Monday, Tuesday, Wednesday, Thursday, Friday, Saturday, Sunday }
export var a_monday : enum Days = Days.Monday

// in an importer
var a_weekday : enum test_module.Days = test_module.Days.Wednesday
```

## 16.8 Extensions on Enums

Enums can receive methods via extensions. See [Extensions](36-extensions.md).

```koloq
extension<myself: T is enum Color> {
    fn make_white() -> T {
        return myself
    }
}
```

## 16.9 Flags: `#flags`

An enum marked `#flags` holds a set of bits: each member is one bit, and a value is any
combination of them. A member given no value takes the power of two after the highest bit of
the member before it, the first 1 (the 32nd, bit 31, is held as a negative `int32`, and no
member given no value comes after it: `KQC-E224`); a member may still be given a value, such
as one that names several bits:

```koloq
#flags
enum Access { READ, WRITE, EXEC, ALL = 7 }

io.println("{cast<int32>(Access.READ)} {cast<int32>(Access.WRITE)} {cast<int32>(Access.EXEC)}") // prints 1 2 4
```

`|`, `&`, `^` and `~` on its values give a value of the enum, which shows the name of the
member that has it, else the names of its bits joined by `|`:

```koloq
var granted : enum Access = Access.READ | Access.WRITE
io.println("{granted}")                       // prints READ|WRITE
io.println("{granted | Access.EXEC}")         // prints ALL
io.println("{(granted & Access.WRITE) == Access.WRITE}") // prints true
granted &= ~Access.WRITE
io.println("{granted}")                       // prints READ
```

`cast<enum Access>(n)` takes any combination of the bits of its members, 0 included (which
shows `0` when no member is 0); an integer with another bit raises `TypeCastException`. A
`match` on such a value compares exact values: it needs no branch for each member, and is
complete with `_` only:

```koloq
fn described(a : enum Access) -> string {
    match (a) {
        Access.READ: return "read only"
        Access.ALL: return "everything"
        _: return "{a}"
    }
}

io.println(described(cast<enum Access>(5))) // prints READ|EXEC
```

`#flags` takes no key, and marks an enum only (`KQC-E100` otherwise). An enum without it
is unchanged: `|` of two of its members is an `int32` (16.3).
