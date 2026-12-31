# 15. Structs

A struct is a composite value type that groups named fields. Unlike classes, structs have
no methods of their own (an extension can add some) and no inheritance — they are plain data
aggregates. A struct written inside a typedef's `variant<...>` is a case of a sum type
([section 12.7](12-variants.md#127-sum-types-cases-written-in-line)).

## 15.1 Declaring a Struct

There are three equivalent ways to declare a struct type.

### Form 1 — Named `struct`

```koloq
struct MyStruct {
    a : int8,
    b : string
}
```

A variable of this type is annotated with `struct MyStruct`:

```koloq
var mystruct : struct MyStruct = { a: 1, b: "test" }
```

### Form 2 — Anonymous struct via `typedef`

```koloq
typedef Size struct {
    w : int16,
    h : int16
}

var size : Size = { w: 640, h: 480 }
```

### Form 3 — Named struct via `typedef`

This combines a typedef alias and a named struct type at once:

```koloq
typedef Point struct PointStruct {
    x : int16,
    y : int16
}

var point1 : Point = { x: 1, y: 2 }
var point2 : Point = { x: 3, y: 4 }

typedef Line struct LineStruct {
    p1 : Point,
    p2 : Point
}

var line : Line = { p1: point1, p2: point2 }
var another_line : struct LineStruct = { p1: point1, p2: point2 }
```

Both `Line` and `struct LineStruct` refer to the same type, as `Point` and
`struct PointStruct` do.

## 15.2 Field Initialization

Struct values are created with brace initializers using `field: value` pairs.

```koloq
struct Person {
    name : string,
    age : int32
}

var person : struct Person = { name: "John", age: 30 }
```

Every field is named, once: a field left out (`The field age is not given a value`) or
named twice (`The field name is given twice`) is an error.

A struct has no constructor: it is never called like a class. `Person("John", 30)` is
an error ([KQC-E275](appendix-i-error-codes.md#kqc-e275--struct-called-like-a-constructor)),
for a named struct as for a `typedef` of one.

A `var` of struct type declared without an initializer is zero-initialized — unless a
field is (or holds) an array or a map, which a zero value does not create: such a
struct needs an initializer (see [Uninitialized Declarations](04-declarations-immutability.md)).

```koloq
var s : struct MyStruct      // all fields zero-initialized
```

## 15.3 Field Access

Fields are accessed with the dot operator, and accesses can be chained for nested
structs.

```koloq
var va = mystruct.a
var x = point1.x                // 1
var y = point1.y + point2.y     // 6
```

Nested access and assignment:

```koloq
struct Segment {
    p1 : Point,
    p2 : Point
}

fn unit_segment() -> struct Segment {
    var seg : struct Segment
    seg.p1.x = 1
    seg.p1.y = 1
    seg.p2.x = 0
    return seg
}
```

### A Struct as a Parameter

A parameter of a struct type is written like a variable of it: `p : struct Person`, or the
`typedef`'s name. A struct is a value: the function gets a copy, and what it changes in it
does not reach the caller. To change a struct, return the new one
([30.2](30-argument-mutability.md#302-mutable-arguments-with-var)). A function that
assigns a field of a `var` struct parameter and never reads the parameter is refused
(`KQC-E378`): what it wrote would be lost with the copy.

```koloq
fn greeting(p : struct Person) -> string {
    return "{p.name} is {p.age}"
}

fn older(p : struct Person, years : int32) -> struct Person {
    var q = p                      // a copy of the caller's struct
    q.age += years
    return q
}

greeting(person)                   // "John is 30"
var later = older(person, 5)
later.age                          // 35
person.age                         // 30: the caller's struct is unchanged
```

## 15.4 Complex and Nested Structs

Structs can contain arrays, other structs, tuples, variants, maps, and function fields.

```koloq
typedef ComplexStruct struct Complex {
    a : int8,
    b : array<int8>,
    c : Point,
    d : Line
}

var complex_struct : ComplexStruct = { a: 1, b: [1, 2, 3], c: point1, d: line }

var val2 = complex_struct.b[0]    // 1
var val3 = complex_struct.c.x     // 1
var val4 = complex_struct.d.p1.y  // 2
```

A struct may also hold a function-typed field:

```koloq
struct SubStruct {
    sub_a : int32,
    sub_b : bool,
    sub_c : map<int8, string>,
    sub_d : fn(int16, bool) -> float32
}
```

## 15.5 Type Tests

```koloq
typedef my_int int8

var mystruct_type = mystruct is struct MyStruct
var is_int = complex_struct.a is int8      // true
var is_myint = complex_struct.a is my_int  // false: a typedef is a distinct type
```

## 15.6 Structs and Generics

Structs can be generic. See [Generics](18-generics.md).

```koloq
struct GenericStruct<T> {
    value : T,
    other : float64
}
```

## 15.7 Nested Type Scoping

A struct type can be declared inside a class or function, shadowing outer declarations.
Qualified access (`ClassName.struct_a`, `global.struct_a`) reaches a specific scope. See
[Declarations & Immutability §4.8](04-declarations-immutability.md) and
[Access Modifiers](32-access-modifiers.md).

## 15.8 Equality

Two structs of the same type compare with `==` and `!=`, field by field, as two tuples
do ([Tuples](10-tuples.md)): a string field by its text, a variant field by the type it
holds and then its value, a nested struct field by its own fields.

```koloq
struct Vec2 {
    x : int32,
    y : int32
}

var a : struct Vec2 = { x: 1, y: 2 }
var b : struct Vec2 = { x: 1, y: 2 }
var c : struct Vec2 = { x: 3, y: 2 }

var same = a == b       // true
var differs = a != c    // true
```

Both sides must be of the same struct type: two structs of different types are not
compared, even with the same fields (`Invalid types for comparison operation`,
[KQC-E210](appendix-i-error-codes.md)). A struct has no order, so `<`, `<=`, `>` and `>=`
are refused, and it takes part in no other operator.

## 15.9 Structs as Keys

A struct whose fields are all `Hashable` and `Equatable` -- numbers, strings, `char`,
`bool`, other such structs, or enums and classes that hold the two -- holds both itself,
with no extension: its `==` is the field-by-field comparison above, and the compiler makes
its `hash()` from the `hash()` of its fields, in the order they are declared. It is then a
member of a `collections.Set` and a key of a `collections.OrderedMap`
([Collections](55-collections.md)), and `test.assert_eq` takes it.

```koloq
import collections

struct Cell {
    row : int32,
    column : int32
}

var visited = collections.Set<struct Cell>()
var start : struct Cell = { row: 1, column: 2 }
var first = visited.add(start)                    // true
var again = visited.add({ row: 1, column: 2 })    // false: the same member
var size = visited.len()                          // 1
var other : struct Cell = { row: 2, column: 1 }
var same_hash = start.hash() == other.hash()      // false: the order of the fields counts
```

A struct with a field that is not `Hashable` -- an array, a map, a tuple -- has no
`hash()`: it is refused where it is asked for, and the message names the field
(`'Bag' does not hold Hashable: its field 'items' (array<int32>) does not`,
[KQC-E306](appendix-i-error-codes.md)). An extension of the struct that gives `==` or
`hash()` is the struct's own, and nothing is made from its fields: one that gives `==`
must give `hash()` too, and say that it implements `Hashable` and `Equatable`
([Extensions](36-extensions.md)). The value of `hash()` is not kept from one version to
the next: it is a key for a collection, not a fingerprint to store.
